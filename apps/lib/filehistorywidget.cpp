/*
    SPDX-FileCopyrightText: 2021 Waqar Ahmed <waqar.17a@gmail.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "filehistorywidget.h"
#include "commitfilesview.h"
#include "diffparams.h"
#include "foldertrust.h"
#include "hostprocess.h"
#include "ktexteditor_utils.h"
#include <bytearraysplitter.h>
#include <gitprocess.h>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDate>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QProcess>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QVarLengthArray>
#include <QWidget>

#include <KColorScheme>
#include <KLocalizedString>
#include <KTextEditor/Application>
#include <KTextEditor/Editor>
#include <KTextEditor/MainWindow>

struct Commit {
    QStringView hash;
    QStringView authorName;
    QStringView email;
    qint64 authorDate;
    qint64 commitDate;
    QStringView parentHash;
    // branches and tags pointing to the commit, e.g. "HEAD -> master, origin/master, tag: v1"
    QStringView refs;
    QStringView msg;
    QStringView fileName;
};

// Number of commits fetched by one git log call, more are fetched on demand via fetchMore()
static constexpr int CommitBatchSize = 500;

struct CompleteRecords {
    // length of the start of the data that contains only complete records
    qsizetype length = 0;
    // number of complete records in it
    int count = 0;
};

/**
 * The complete records at the start of @p data.
 * git log -z ends every record with a '\0', with file names a record consists of
 * two such parts: the commit and the file name.
 */
static CompleteRecords completeRecords(QByteArrayView data, bool hasFiles)
{
    CompleteRecords records;
    int parts = 0;
    for (qsizetype i = data.indexOf('\0'); i != -1; i = data.indexOf('\0', i + 1)) {
        ++parts;
        if (!hasFiles || parts % 2 == 0) {
            records.length = i + 1;
            ++records.count;
        }
    }
    return records;
}

static std::vector<Commit> parseCommits(const QString &raw, bool hasFiles)
{
    std::vector<Commit> commits;

    const auto splitted = QStringTokenizer(raw, u'\0');
    for (auto it = splitted.begin(); it != splitted.end(); ++it) {
        const QStringView commitDetails = *it;
        if (commitDetails.empty()) {
            continue;
        }

        const auto lines = QStringTokenizer(commitDetails, u'\n').toContainer<QVarLengthArray<QStringView, 8>>();
        if (lines.length() < 8) {
            continue;
        }

        QStringView hash = lines.at(0);
        QStringView author = lines.at(1);
        QStringView email = lines.at(2);

        bool ok = false;
        qint64 authorDate = lines.at(3).toLongLong(&ok);
        if (!ok) {
            continue;
        }

        qint64 commitDate = lines.at(4).toLongLong(&ok);
        if (!ok) {
            continue;
        }

        QStringView parent = lines.at(5);
        QStringView refs = lines.at(6);
        QStringView msg = lines.at(7);

        QStringView file;
        if (hasFiles) {
            ++it;
            if (it != splitted.end()) {
                file = (*it).trimmed();
            } else {
                qWarning() << "This should not happen, its a bug" << hash;
                break;
            }
        }

        Commit c{.hash = hash,
                 .authorName = author,
                 .email = email,
                 .authorDate = authorDate,
                 .commitDate = commitDate,
                 .parentHash = parent,
                 .refs = refs,
                 .msg = msg,
                 .fileName = file};
        commits.push_back(c);
    }

    return commits;
}

class CommitListModel : public QAbstractListModel
{
public:
    CommitListModel(QObject *parent = nullptr)
        : QAbstractListModel(parent)
    {
    }

    enum Role {
        CommitRole = Qt::UserRole + 1
    };

    int rowCount(const QModelIndex &) const override
    {
        return (int)m_rows.size();
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid()) {
            return {};
        }
        auto row = index.row();
        switch (role) {
        case Role::CommitRole:
            return QVariant::fromValue(m_rows.at(row));
        case Qt::ToolTipRole: {
            const Commit &commit = m_rows.at(row);
            QString ret = commit.authorName + QStringLiteral("<br>") + commit.email;
            if (!commit.refs.isEmpty()) {
                ret += QStringLiteral("<br>") + commit.refs.toString().toHtmlEscaped();
            }
            return ret;
        }
        }

        return {};
    }

    void addCommits(std::vector<Commit> &&cmts)
    {
        beginInsertRows(QModelIndex(), (int)m_rows.size(), (int)m_rows.size() + (int)cmts.size() - 1);
        m_rows.insert(m_rows.end(), std::make_move_iterator(cmts.begin()), std::make_move_iterator(cmts.end()));
        endInsertRows();
    }

    const Commit &commit(int row)
    {
        return m_rows[row];
    }

    bool canFetchMore(const QModelIndex &parent) const override
    {
        return !parent.isValid() && m_canFetchMore && m_fetchMoreHandler;
    }

    void fetchMore(const QModelIndex &parent) override
    {
        if (canFetchMore(parent)) {
            // the handler fetches asynchronously, it calls setCanFetchMore() when done
            m_canFetchMore = false;
            m_fetchMoreHandler();
        }
    }

    void setCanFetchMore(bool canFetchMore)
    {
        m_canFetchMore = canFetchMore;
    }

    void setFetchMoreHandler(std::function<void()> handler)
    {
        m_fetchMoreHandler = std::move(handler);
    }

    QString &appendData(const QString &newData)
    {
        m_data.push_back(newData);
        return m_data.back();
    }

private:
    std::vector<Commit> m_rows;
    std::vector<QString> m_data;
    std::function<void()> m_fetchMoreHandler;
    bool m_canFetchMore = false;
};

struct Filter {
    int id;
    QString text;
};

class CommitProxyModel : public QSortFilterProxyModel
{
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    bool filterAcceptsRow(int sourceRow, const QModelIndex &) const override
    {
        bool accept = true;
        auto model = static_cast<CommitListModel *>(sourceModel());
        const auto &commit = model->commit(sourceRow);

        if (m_sinceDate.date != -1) {
            accept = commit.authorDate >= m_sinceDate.date;
        }
        if (accept && m_untilDate.date != -1) {
            accept = commit.authorDate <= m_untilDate.date;
        }

        if (accept && !m_authorFilters.empty()) {
            // If we have author, apply that
            accept = std::any_of(m_authorFilters.begin(), m_authorFilters.end(), [&commit](const Filter &f) {
                return commit.authorName.contains(f.text, Qt::CaseInsensitive);
            });
        } else if (accept && !m_inverseAuthorFilters.empty()) {
            // Otherwise try inverse
            accept = std::none_of(m_inverseAuthorFilters.begin(), m_inverseAuthorFilters.end(), [&commit](const Filter &f) {
                return commit.authorName.contains(f.text, Qt::CaseInsensitive);
            });
        }

        if (accept && !m_messageFilters.empty()) {
            accept = std::all_of(m_messageFilters.begin(), m_messageFilters.end(), [&commit](const Filter &f) {
                return commit.msg.contains(f.text, Qt::CaseInsensitive);
            });
        }

        return accept;
    }

    int appendFilter(const QString &data)
    {
        int id = m_filterIdCounter++;

        if (data.startsWith(u"a:")) {
            QStringView author = QStringView(data).mid(2);
            if (hasFilterText(m_authorFilters, author)) {
                // ignore if we have this text already
                return -1;
            }

            m_authorFilters.push_back(Filter{id, author.toString()});
        } else if (data.startsWith(u"!a:")) {
            QStringView author = QStringView(data).mid(3);
            if (hasFilterText(m_inverseAuthorFilters, author)) {
                // ignore if we have this text already
                return -1;
            }
            m_inverseAuthorFilters.push_back(Filter{id, author.toString()});
        } else if (data.startsWith(u"since:") || data.startsWith(u"until:")) {
            QString date = data.mid(6);
            QDate d = QDate::fromString(date, Qt::ISODate);

            const bool isSince = data.startsWith(u"since");
            int timestamp;
            if (isSince) {
                timestamp = d.isValid() ? d.startOfDay().toSecsSinceEpoch() : -1;
            } else {
                timestamp = d.isValid() ? d.endOfDay().toSecsSinceEpoch() : -1;
            }

            // select the right filter
            auto &dateFilter = isSince ? m_sinceDate : m_untilDate;

            dateFilter.date = timestamp;
            // reuse the id if its valid
            dateFilter.id = dateFilter.id >= 0 ? dateFilter.id : id;
            id = dateFilter.id;
            if (!d.isValid()) {
                Utils::showMessage(i18nc("error message", "Invalid date: %1", date), gitIcon(), QStringLiteral("Git History"), MessageType::Error);
                id = -1;
            }
        } else {
            m_messageFilters.push_back(Filter{id, data});
        }

        invalidate();

        return id;
    }

    void removeFilter(int id)
    {
        auto pred = [id](const Filter &f) {
            return f.id == id;
        };

        if (m_sinceDate.id == id) {
            m_sinceDate.date = -1;
        } else if (m_untilDate.id == id) {
            m_untilDate.date = -1;
        }

        std::erase_if(m_authorFilters, pred);
        std::erase_if(m_messageFilters, pred);
        std::erase_if(m_inverseAuthorFilters, pred);

        invalidate();
    }

    static bool hasFilterText(const std::vector<Filter> &list, QStringView text)
    {
        for (const auto &filter : list) {
            if (filter.text == text) {
                return true;
            }
        }
        return false;
    }

private:
    int m_filterIdCounter = 0;
    std::vector<Filter> m_authorFilters;
    std::vector<Filter> m_inverseAuthorFilters;
    std::vector<Filter> m_messageFilters;

    struct DateFilter {
        qint64 date = -1;
        int id = -1;
    };
    DateFilter m_sinceDate;
    DateFilter m_untilDate;
};

class CommitDelegate : public QStyledItemDelegate
{
private:
    static constexpr int Margin = 5; // Is there a pixel metric for this?
    static constexpr int LineHeight = 2;
    static constexpr int BadgeSpacing = 4;
    KColorScheme m_colorScheme;
    QObject *m_parent;

public:
    CommitDelegate(QObject *parent)
        : QStyledItemDelegate(parent)
        , m_colorScheme(QPalette::Active, KColorScheme::View)
        , m_parent(parent)
    {
        m_parent->installEventFilter(this);
    }

    ~CommitDelegate()
    {
        m_parent->removeEventFilter(this);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == m_parent && event->type() == QEvent::PaletteChange) {
            m_colorScheme = KColorScheme(QPalette::Active, KColorScheme::View);
        }

        return QObject::eventFilter(watched, event);
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &opt, const QModelIndex &index) const override
    {
        auto commit = index.data(CommitListModel::CommitRole).value<Commit>();
        if (commit.hash.isEmpty()) {
            return;
        }

        QStyleOptionViewItem options = opt;
        initStyleOption(&options, index);

        options.text = QString();
        QStyledItemDelegate::paint(painter, options, index);

        QFontMetrics fm = opt.fontMetrics;
        QRect prect = opt.rect;

        // padding
        prect.setX(prect.x() + Margin);
        prect.setY(prect.y() + Margin);
        prect.setWidth(prect.width() - Margin);

        auto primaryColor = options.palette.color(QPalette::ColorRole::Text);
        auto secondaryColor = QColor(Qt::gray);
        const bool selected = options.state.testFlag(QStyle::State_Selected);
        const bool active = options.state.testFlag(QStyle::State_Active);
        if (selected) {
            primaryColor = options.palette.color(active ? QPalette::Active : QPalette::Inactive, QPalette::ColorRole::HighlightedText);
            secondaryColor = primaryColor;
        }

        const QString authorName = QString::fromRawData(commit.authorName.data(), commit.authorName.size());
        const QStringView shortHash = commit.hash.left(7);
        const QString hash = QString::fromRawData(shortHash.data(), shortHash.size());
        const QString msg = QString::fromRawData(commit.msg.data(), commit.msg.size());

        // draw author on left
        QFont f = opt.font;
        f.setBold(true);
        painter->setFont(f);
        painter->setPen(primaryColor);
        painter->drawText(prect, Qt::AlignLeft, authorName);
        painter->setFont(opt.font);

        // draw author date on right
        auto dt = QDateTime::fromSecsSinceEpoch(commit.authorDate);
        QLocale l;
        const bool isToday = dt.date() == QDate::currentDate();
        QString timestamp = isToday ? l.toString(dt.time(), QLocale::ShortFormat) : l.toString(dt.date(), QLocale::ShortFormat);
        painter->drawText(prect, Qt::AlignRight, timestamp);

        // draw commit hash
        auto fg = painter->pen();
        painter->setPen(secondaryColor);
        prect.setY(prect.y() + fm.height() + LineHeight);
        painter->drawText(prect, Qt::AlignLeft, hash);

        // draw branches and tags after the hash, like git log
        if (!commit.refs.isEmpty()) {
            QPoint position = QPoint(prect.x() + fm.horizontalAdvance(hash) + BadgeSpacing, prect.y() + fm.height() / 2);
            drawCommitRefs(painter, options, prect, position, commit.refs);
        }

        painter->setPen(fg);

        // draw msg
        prect.setY(prect.y() + fm.height() + LineHeight);
        QString elidedMsg = opt.fontMetrics.elidedText(msg, Qt::ElideRight, prect.width());
        painter->drawText(prect, Qt::AlignLeft, elidedMsg);

        // draw separator
        painter->setPen(opt.palette.button().color());
        painter->drawLine(opt.rect.bottomLeft(), opt.rect.bottomRight());
        painter->setPen(fg);
    }

    QSize sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &) const override
    {
        auto height = opt.fontMetrics.height();
        return QSize(0, (height * 3) + (Margin * 2) + (LineHeight * 2));
    }

private:
    void drawCommitRefs(QPainter *painter, const QStyleOptionViewItem &opt, const QRect &prect, const QPoint &pos, QStringView commitRefs) const
    {
        constexpr int paddingX = 5;
        constexpr int paddingY = 1;
        constexpr int radius = 6;

        int x = pos.x();

        QFont badgeFont = opt.font;
        badgeFont.setPointSizeF(badgeFont.pointSizeF() * 0.80);
        QFontMetrics badgeFm(badgeFont);

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setFont(badgeFont);

        const QStringTokenizer refs{commitRefs, u','};
        for (const QStringView ref : refs) {
            const QStringView name = ref.trimmed();
            QString badgeText = name.toString();

            const bool hasHeadPrefix = badgeText.startsWith(u"HEAD -> ");
            const bool isHead = hasHeadPrefix || badgeText == u"HEAD";
            if (hasHeadPrefix) {
                badgeText = badgeText.mid(8); // Strip prefix
            }

            QColor bg = m_colorScheme.background(KColorScheme::AlternateBackground).color();
            QColor fg = m_colorScheme.foreground(KColorScheme::NormalText).color();
            if (badgeText.startsWith(u"refs/heads/")) {
                bg = m_colorScheme.background(KColorScheme::PositiveBackground).color();
                fg = m_colorScheme.foreground(KColorScheme::PositiveText).color();
                badgeText = badgeText.mid(11);
            } else if (badgeText.startsWith(u"refs/remotes/")) {
                bg = m_colorScheme.background(KColorScheme::NegativeBackground).color();
                fg = m_colorScheme.foreground(KColorScheme::NegativeText).color();
                badgeText = badgeText.mid(13);
            } else if (badgeText.startsWith(u"refs/tags/")) {
                bg = m_colorScheme.background(KColorScheme::NeutralBackground).color();
                fg = m_colorScheme.foreground(KColorScheme::NeutralText).color();
                badgeText = badgeText.mid(10);
            } else if (badgeText.startsWith(u"refs/stash")) {
                badgeText = badgeText.mid(5);
            }

            if (isHead) {
                bg = m_colorScheme.background(KColorScheme::ActiveBackground).color();
                fg = m_colorScheme.foreground(KColorScheme::ActiveText).color();
            }

            const int badgeWidth = badgeFm.horizontalAdvance(badgeText) + paddingX * 2;
            const int badgeHeight = badgeFm.height() + paddingY * 2;

            // Do not draw the badge if it does not fit completely
            if (x + badgeWidth > prect.right()) {
                break;
            }

            QRect badgeRect(x, pos.y() - badgeHeight / 2, badgeWidth, badgeHeight);
            QRectF drawRect = QRectF(badgeRect).adjusted(0.5, 0.5, -0.5, -0.5);

            painter->setPen(QPen(fg, 1.0));
            painter->setBrush(bg);
            painter->drawRoundedRect(drawRect, radius, radius);

            painter->setPen(fg);
            painter->drawText(badgeRect, Qt::AlignCenter, badgeText);
            x += badgeWidth + BadgeSpacing;
        }

        painter->restore();
    }
};

class FileHistoryWidget : public QWidget
{
    Q_OBJECT
public:
    void itemClicked(const QModelIndex &idx);
    void onContextMenu(QPoint pos);
    void onFilterReturnPressed(CommitProxyModel *proxy);

    void getFileHistory();
    void fetchNextBatch();
    CommitListModel *commitModel() const;
    explicit FileHistoryWidget(const QString &labelText, const QString &gitDir, const QString &file, KTextEditor::MainWindow *mw, QWidget *parent = nullptr);
    ~FileHistoryWidget() override;

    QLabel m_icon;
    QLabel m_label;

    QToolButton m_backBtn;
    QListView m_listView;
    QLineEdit m_filterLineEdit;
    QListWidget m_filtersListWidget;
    QProcess m_git;
    // git log output received but not parsed yet: an incomplete record
    QByteArray m_pendingLogData;
    // commits received from git: in total and in the current batch
    int m_receivedCommits = 0;
    int m_receivedBatchCommits = 0;
    const QString m_file;
    const bool m_isDir;
    const QString m_gitDir;
    const QPointer<QWidget> m_toolView;
    const QPointer<KTextEditor::MainWindow> m_mainWindow;
    QPointer<QWidget> m_lastActiveToolview;

Q_SIGNALS:
    void gitLogDone();
};

FileHistoryWidget::FileHistoryWidget(const QString &labelText, const QString &gitDir, const QString &file, KTextEditor::MainWindow *mw, QWidget *parent)
    : QWidget(parent)
    , m_file(file)
    , m_isDir(QFileInfo(file).isDir())
    , m_gitDir(gitDir)
    , m_toolView(parent)
    , m_mainWindow(mw)
{
    setObjectName(QStringLiteral("FileHistoryWidget"));
    auto model = new CommitListModel(this);
    auto proxy = new CommitProxyModel(this);
    proxy->setSourceModel(model);

    m_listView.setModel(proxy);
    m_listView.setProperty("_breeze_borders_sides", QVariant::fromValue(QFlags{Qt::TopEdge}));
    getFileHistory();

    m_filtersListWidget.setFlow(QListView::LeftToRight);
    m_filtersListWidget.setWrapping(true);
    m_filtersListWidget.setVisible(false);
    m_filtersListWidget.setSpacing(2);
    m_filtersListWidget.setSizeAdjustPolicy(QListView::SizeAdjustPolicy::AdjustToContents);

    auto vLayout = new QVBoxLayout;
    setLayout(vLayout);
    layout()->setContentsMargins({});
    layout()->setSpacing(0);

    m_backBtn.setIcon(QIcon::fromTheme(QStringLiteral("tab-close")));
    m_backBtn.setAutoRaise(true);
    m_backBtn.setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    connect(&m_backBtn, &QAbstractButton::clicked, this, [this] {
        deleteLater();
        m_mainWindow->hideToolView(m_toolView);
        m_toolView->deleteLater();
        if (m_lastActiveToolview) {
            m_mainWindow->showToolView(m_lastActiveToolview.data());
        }
    });
    connect(&m_listView, &QListView::clicked, this, &FileHistoryWidget::itemClicked);
    connect(&m_listView, &QListView::activated, this, &FileHistoryWidget::itemClicked);

    m_listView.setItemDelegate(new CommitDelegate(this));
    m_listView.setContextMenuPolicy(Qt::CustomContextMenu);
    connect(&m_listView, &QListView::customContextMenuRequested, this, &FileHistoryWidget::onContextMenu);

    m_filterLineEdit.setPlaceholderText(i18n("Filter…"));
    m_filterLineEdit.setProperty("_breeze_borders_sides", QVariant::fromValue(Qt::TopEdge));
    auto helpAction = new QAction(this);
    helpAction->setIcon(QIcon::fromTheme(QStringLiteral("info")));
    connect(helpAction, &QAction::triggered, this, [this] {
        const auto pos = mapToGlobal(m_filterLineEdit.rect().bottomRight());
        const QString text =
            i18nc("Help text",
                  "Filter the log."
                  "<ul>"
                  "<li>Use <code>\"a:\"</code> prefix to filter by author name. For e.g., <b>a:john doe</b></li>"
                  "<li>Use <code>\"!a:\"</code> prefix to exclude an author. For e.g., <b>!a:john doe</b></li>"
                  "<li>Use <code>\"since:\"</code> prefix to show commits after the given date. The author date of each commit will be checked. The date "
                  "format is yyyy-MM-dd For e.g., <b>since:2025-04-17</b></li>"
                  "<li>Use <code>\"until:\"</code> prefix to show commits before the given date. The author date of each commit will be checked. The date "
                  "format is yyyy-MM-dd For e.g., <b>until:2025-04-17</b></li>"
                  "<li>To filter messages, just type the search term. If multiple search terms are given then "
                  "messages matching all the search terms will be shown.</li>"
                  "</ul>"
                  "To trigger the filter, press the <b>Enter</b> key.");
        QToolTip::showText(pos, text, this);
    });
    m_filterLineEdit.addAction(helpAction, QLineEdit::TrailingPosition);
    connect(&m_filterLineEdit, &QLineEdit::returnPressed, this, [this, proxy]() {
        onFilterReturnPressed(proxy);
    });

    // Label
    m_label.setText(labelText);
    m_label.setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Minimum);
    m_icon.setPixmap(QIcon::fromTheme(QStringLiteral("view-history")).pixmap(style()->pixelMetric(QStyle::PM_SmallIconSize)));

    // Horiz layout
    auto *hLayout = new QHBoxLayout();
    hLayout->setContentsMargins(style()->pixelMetric(QStyle::PM_LayoutLeftMargin), 0, 0, 0);
    hLayout->addWidget(&m_icon);
    hLayout->addSpacing(style()->pixelMetric(QStyle::PM_LayoutLeftMargin) / 2);
    hLayout->addWidget(&m_label);
    hLayout->addWidget(&m_backBtn);

    vLayout->addLayout(hLayout);
    vLayout->addWidget(&m_filterLineEdit);
    vLayout->addWidget(&m_filtersListWidget);
    vLayout->addWidget(&m_listView, 99);
}

FileHistoryWidget::~FileHistoryWidget()
{
    m_git.kill();
    m_git.waitForFinished();
}

CommitListModel *FileHistoryWidget::commitModel() const
{
    auto proxy = static_cast<CommitProxyModel *>(m_listView.model());
    return static_cast<CommitListModel *>(proxy->sourceModel());
}

void FileHistoryWidget::getFileHistory()
{
    connect(&m_git, &QProcess::readyReadStandardOutput, this, [this] {
        // the output arrives in chunks, a record (or UTF-8 character) can be split
        // between them: only parse complete records, keep the rest for the next chunk
        m_pendingLogData += m_git.readAllStandardOutput();
        const CompleteRecords records = completeRecords(m_pendingLogData, !m_isDir);
        if (records.length == 0) {
            return;
        }
        m_receivedBatchCommits += records.count;
        QString rawLogData = QString::fromUtf8(m_pendingLogData.constData(), records.length);
        m_pendingLogData.remove(0, records.length);

        auto model = commitModel();
        std::vector<Commit> commits = parseCommits(model->appendData(rawLogData), !m_isDir);
        if (!commits.empty()) {
            model->addCommits(std::move(commits));
        }
    });

    connect(&m_git, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus s) {
        const bool ok = exitCode == 0 && s == QProcess::NormalExit;
        if (!ok) {
            Utils::showMessage(i18n("Failed to get file history: %1", QString::fromUtf8(m_git.readAllStandardError())),
                               gitIcon(),
                               QStringLiteral("FileHistory"),
                               MessageType::Error);
        }
        m_receivedCommits += m_receivedBatchCommits;
        // a full batch means there are probably more commits
        commitModel()->setCanFetchMore(ok && m_receivedBatchCommits == CommitBatchSize);
        // let the view fetch the next batch if the end of the list is visible, e.g., because filters hide most commits
        QMetaObject::invokeMethod(&m_listView, "updateGeometries", Qt::QueuedConnection);
        Q_EMIT gitLogDone();
    });

    commitModel()->setFetchMoreHandler([this] {
        fetchNextBatch();
    });

    fetchNextBatch();
}

// git log --format=%H%n%aN%n%aE%n%at%n%ct%n%P%n%D%n%B --author-date-order
void FileHistoryWidget::fetchNextBatch()
{
    if (m_git.state() != QProcess::NotRunning) {
        return;
    }

    auto args = QStringList{
        QStringLiteral("log"),
        QStringLiteral("--follow"), // get history across renames
        QStringLiteral("--max-count=%1").arg(CommitBatchSize),
        QStringLiteral("--skip=%1").arg(m_receivedCommits),
    };

    if (!m_isDir) {
        args << QStringLiteral("--name-only"); // get file name also, it could be different if renamed
    }
    args << QStringLiteral("--format=%H%n%aN%n%aE%n%at%n%ct%n%P%n%D%n%B");
    args << QStringLiteral("--decorate=full"); // Also print refs prefixes
    args << QStringLiteral("-z");
    args << m_file;

    if (!setupGitProcess(m_git, m_gitDir, args)) {
        Utils::showMessage(i18n("Failed to get file history: git executable not found in PATH"), gitIcon(), QStringLiteral("FileHistory"), MessageType::Error);
        return;
    }

    m_pendingLogData.clear();
    m_receivedBatchCommits = 0;
    startHostProcess(m_git, QProcess::ReadOnly);
}

void FileHistoryWidget::onContextMenu(QPoint pos)
{
    QMenu menu(m_listView.viewport());

    menu.addAction(i18nc("@menu:action", "Copy Commit Hash"), this, [this, pos] {
        const auto index = m_listView.indexAt(pos);
        const auto commit = index.data(CommitListModel::CommitRole).value<Commit>();
        if (!commit.hash.isEmpty()) {
            qApp->clipboard()->setText(commit.hash.toString());
        }
    });

    menu.addAction(i18nc("@menu:action", "Show Full Commit"), this, [this, pos] {
        const auto index = m_listView.indexAt(pos);
        const auto commit = index.data(CommitListModel::CommitRole).value<Commit>();
        if (!commit.hash.isEmpty()) {
            const QString hash = commit.hash.toString();
            CommitView::openCommit(hash, m_file, m_mainWindow);
        }
    });

    menu.exec(m_listView.viewport()->mapToGlobal(pos));
}

void FileHistoryWidget::onFilterReturnPressed(CommitProxyModel *proxy)
{
    QString filterText = m_filterLineEdit.text();
    if (filterText.isEmpty()) {
        return;
    }

    int id = proxy->appendFilter(filterText);
    if (id == -1) {
        return;
    }

    if (m_filtersListWidget.isHidden()) {
        m_filtersListWidget.setVisible(true);
    }

    auto widget = new QWidget(this);
    QPalette p = this->palette();
    p.setBrush(QPalette::Base, p.window());

    widget->setPalette(p);
    widget->setAutoFillBackground(true);
    auto layout = new QHBoxLayout(widget);
    layout->setContentsMargins({});
    layout->setSpacing(0);

    auto label = new QLabel;
    label->setContentsMargins(2, 0, 0, 0);
    label->setText(filterText);
    layout->addWidget(label);

    auto closeBtn = new QToolButton;
    closeBtn->setAutoRaise(true);
    closeBtn->setIcon(QIcon::fromTheme(QStringLiteral("tab-close")));
    layout->addWidget(closeBtn);

    // Remove existing item with that id
    for (int i = 0; i < m_filtersListWidget.count(); i++) {
        auto item = m_filtersListWidget.item(i);
        if (item && item->data(Qt::UserRole + 1).toInt() == id) {
            delete item;
            break;
        }
    }

    auto item = new QListWidgetItem(filterText.append(QStringLiteral("XXX")));
    item->setData(Qt::UserRole + 1, id);
    m_filtersListWidget.addItem(item);

    connect(closeBtn, &QToolButton::clicked, this, [this, proxy, item, id] {
        delete item;
        proxy->removeFilter(id);
        if (m_filtersListWidget.count() == 0) {
            m_filtersListWidget.setVisible(false);
        }
    });

    m_filtersListWidget.setItemWidget(item, widget);

    m_filterLineEdit.clear();
}

void FileHistoryWidget::itemClicked(const QModelIndex &idx)
{
    QProcess git;

    const auto commit = idx.data(CommitListModel::CommitRole).value<Commit>();
    const QString file = commit.fileName.isEmpty() ? QString() : commit.fileName.toString();
    QStringList arguments{QStringLiteral("show"), commit.hash.toString()};
    if (!file.isEmpty()) {
        arguments << QStringLiteral("--") << file;
    }

    if (!setupGitProcess(git, m_gitDir, arguments)) {
        return;
    }

    startHostProcess(git, QProcess::ReadOnly);
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        if (git.exitStatus() != QProcess::NormalExit || git.exitCode() != 0) {
            return;
        }
        const QByteArray contents(git.readAllStandardOutput());

        DiffParams d;
        const QString shortCommit = commit.hash.mid(0, 7).toString();
        d.tabTitle = QStringLiteral("%1[%2]").arg(Utils::fileNameFromPath(m_file), shortCommit);
        d.flags.setFlag(DiffParams::ShowCommitInfo);
        d.flags.setFlag(DiffParams::ShowFullContext);
        d.arguments = arguments;
        d.workingDir = m_gitDir;
        Utils::showDiff(contents, d, m_mainWindow);
    }
}

void FileHistory::showFileHistory(const QString &file, KTextEditor::MainWindow *mainWindow)
{
    QFileInfo fi(file);
    if (!fi.exists()) {
        qWarning("Unexpected non-existent file: %ls", qUtf16Printable(file));
        return;
    }

    if (!FolderTrust::ensureTrusted(fi.absolutePath(), /*onlyRepositories=*/true)) {
        return;
    }

    const std::optional<QString> repoBase = getRepoBasePath(fi.absolutePath());
    if (!repoBase.has_value()) {
        Utils::showMessage(i18n("%1 doesn't exist in a git repo.", file), gitIcon(), i18n("Git"), MessageType::Error, mainWindow);
        return;
    }

    if (!mainWindow) {
        mainWindow = KTextEditor::Editor::instance()->application()->activeMainWindow();
    }

    QString name = fi.fileName();
    // If fileName is empty we're on git root
    if (name.isEmpty()) {
        QDir dir(fi.absoluteFilePath());
        name = dir.dirName();
    }

    const QString identifier = QStringLiteral("git_file_history_%1").arg(file);
    auto toolView = Utils::toolviewForName(mainWindow, identifier);
    auto activeToolview = Utils::activeToolviewForSide(mainWindow, KTextEditor::MainWindow::Left);
    if (!toolView) {
        QString labelText = i18nc("@title:tab", "History - %1", name);
        const auto icon = QIcon::fromTheme(QStringLiteral("view-history"));
        toolView = mainWindow->createToolView(nullptr, identifier, KTextEditor::MainWindow::Left, icon, labelText);
        new FileHistoryWidget(labelText, repoBase.value(), file, mainWindow, toolView);
    }
    if (auto w = toolView->findChild<FileHistoryWidget *>()) {
        w->m_lastActiveToolview = activeToolview;
    }

    mainWindow->showToolView(toolView);
}

#include "filehistorywidget.moc"
