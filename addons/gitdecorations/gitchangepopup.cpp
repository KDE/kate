/*
    SPDX-FileCopyrightText: 2026 Waqar Ahmed <waqar.17a@gmail.com>
    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "gitchangepopup.h"

#include <KIconColors>
#include <KIconLoader>
#include <KLocalizedString>
#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/Repository>
#include <KSyntaxHighlighting/SyntaxHighlighter>
#include <KSyntaxHighlighting/Theme>
#include <KTextEditor/Document>
#include <KTextEditor/Editor>
#include <KTextEditor/View>

#include <QCursor>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollBar>
#include <QStyle>
#include <QTextBlock>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
// Expand tabs, as the editor would show them
QString expandTabs(const QString &text, int tabWidth)
{
    if (!text.contains(u'\t')) {
        return text;
    }

    QString expanded;
    expanded.reserve(text.size());
    for (const QChar c : text) {
        if (c == u'\t') {
            expanded.append(QString(tabWidth - (expanded.size() % tabWidth), u' '));
        } else {
            expanded.append(c);
        }
    }
    return expanded;
}

struct Colors {
    QColor background;
    QColor text;
    QColor border;
    QColor lineNumbers;
    QColor separator;
    QColor removed;
    QColor added;

    explicit Colors(const KSyntaxHighlighting::Theme &theme)
    {
        background = theme.editorColor(KSyntaxHighlighting::Theme::BackgroundColor);
        text = theme.textColor(KSyntaxHighlighting::Theme::Normal);
        border = theme.editorColor(KSyntaxHighlighting::Theme::IconBorder);
        lineNumbers = theme.editorColor(KSyntaxHighlighting::Theme::LineNumbers);
        separator = theme.editorColor(KSyntaxHighlighting::Theme::Separator);

        // Same colors as the diff viewer
        const bool darkMode = background.lightness() < 128;
        removed = darkMode ? QColor(Qt::red).darker(80) : QColor(Qt::darkRed).lighter(120);
        removed.setAlphaF(0.2f);
        added = darkMode ? QColor(Qt::green).darker(110) : QColor(Qt::darkGreen).lighter(120);
        added.setAlphaF(0.2f);
    }
};

/** A row of the popup: one removed or added line, or the gap between two changes */
struct Row {
    int oldLine = -1; // 1-based, -1 if none
    int newLine = -1;
    QChar sign;
    QColor background;
};

/** Read-only text with a gutter for old/new line numbers and the -/+ sign, like the diff viewer */
class ChangeTextEdit : public QPlainTextEdit
{
public:
    ChangeTextEdit(const Colors &colors, QWidget *parent)
        : QPlainTextEdit(parent)
        , m_colors(colors)
        , m_gutter(new Gutter(this))
    {
        setReadOnly(true);
        document()->setDocumentMargin(0);
        setFrameStyle(QFrame::NoFrame);
        setLineWrapMode(QPlainTextEdit::NoWrap);
        connect(this, &QPlainTextEdit::updateRequest, m_gutter, [this](const QRect &rect, int dy) {
            if (dy) {
                m_gutter->scroll(0, dy);
            } else {
                m_gutter->update(0, rect.y(), m_gutter->width(), rect.height());
            }
        });
    }

    QSize minimumSizeHint() const override
    {
        return QSize(0, 0);
    }

    void setRows(QList<Row> rows)
    {
        m_rows = std::move(rows);

        int maxLine = 1;
        for (const auto &row : std::as_const(m_rows)) {
            maxLine = std::max({maxLine, row.oldLine, row.newLine});
        }
        const int digitWidth = fontMetrics().horizontalAdvance(u'9');
        m_numberWidth = digitWidth * static_cast<int>(QString::number(maxLine).size());
        m_padding = digitWidth;
        setViewportMargins(gutterWidth(), 0, 0, 0);
    }

    [[nodiscard]] int gutterWidth() const
    {
        // | old | new | sign |
        return m_padding + m_numberWidth + m_padding + m_numberWidth + m_padding + fontMetrics().horizontalAdvance(u'+') + m_padding;
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QPlainTextEdit::resizeEvent(event);
        const QRect r = contentsRect();
        m_gutter->setGeometry(r.left(), r.top(), gutterWidth(), r.height());
    }

private:
    class Gutter : public QWidget
    {
    public:
        explicit Gutter(ChangeTextEdit *edit)
            : QWidget(edit)
            , m_edit(edit)
        {
        }

    protected:
        void paintEvent(QPaintEvent *event) override
        {
            m_edit->paintGutter(event->rect());
        }

    private:
        ChangeTextEdit *const m_edit;
    };

    void paintGutter(const QRect &rect)
    {
        QPainter p(m_gutter);
        p.fillRect(rect, m_colors.border);

        const int width = m_gutter->width();
        const int oldX = m_padding;
        const int newX = oldX + m_numberWidth + m_padding;
        const int signX = newX + m_numberWidth + m_padding;

        QTextBlock block = firstVisibleBlock();
        int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
        while (block.isValid() && top <= rect.bottom()) {
            const int height = qRound(blockBoundingRect(block).height());
            if (block.isVisible() && top + height >= rect.top()) {
                const Row row = m_rows.value(block.blockNumber());
                if (row.background.isValid()) {
                    p.fillRect(0, top, width, height, row.background);
                }
                p.setPen(m_colors.lineNumbers);
                if (row.oldLine > 0) {
                    p.drawText(QRect(oldX, top, m_numberWidth, height), Qt::AlignRight | Qt::AlignVCenter, QString::number(row.oldLine));
                }
                if (row.newLine > 0) {
                    p.drawText(QRect(newX, top, m_numberWidth, height), Qt::AlignRight | Qt::AlignVCenter, QString::number(row.newLine));
                }
                if (!row.sign.isNull()) {
                    p.setPen(m_colors.text);
                    p.drawText(QRect(signX, top, width - signX, height), Qt::AlignLeft | Qt::AlignVCenter, QString(row.sign));
                }
            }
            block = block.next();
            top += height;
        }

        // Separate the gutter from the text
        p.setPen(m_colors.separator);
        p.drawLine(width - 1, rect.top(), width - 1, rect.bottom());
    }

    const Colors m_colors;
    Gutter *const m_gutter;
    QList<Row> m_rows;
    int m_numberWidth = 0;
    int m_padding = 0;
};

QString summary(const QList<GitAnnotationModel::Change> &changes)
{
    if (changes.size() > 1) {
        return i18ncp("@info", "%1 change", "%1 changes", changes.size());
    }

    const auto &change = changes.constFirst();
    const auto removed = static_cast<int>(change.removedLines.size());
    const auto added = static_cast<int>(change.addedLines.size());
    QString removedText = i18ncp("@info", "1 line removed", "%1 lines removed", removed);
    const QString addedText = i18ncp("@info", "1 line added", "%1 lines added", added);

    if (added == 0) {
        return removedText;
    }

    const QString location = change.startLine == change.endLine ? i18nc("@info", "Line %1", change.startLine + 1)
                                                                : i18nc("@info line range", "Lines %1–%2", change.startLine + 1, change.endLine + 1);
    if (removed == 0) {
        return i18nc("@info location: what changed", "%1: %2", location, addedText);
    }
    return i18nc("@info location: lines removed, lines added", "%1: %2, %3", location, removedText, addedText);
}
}

void showGitChangePopup(KTextEditor::View *view, int line, const QList<GitAnnotationModel::Change> &changes)
{
    if (!view || changes.isEmpty()) {
        return;
    }

    const auto theme = view->theme();
    const Colors colors(theme);
    const auto font = view->configValue(QStringLiteral("font")).value<QFont>();
    int tabWidth = view->document()->configValue(QStringLiteral("tab-width")).toInt();
    if (tabWidth <= 0) {
        tabWidth = 4;
    }

    // Child of the view, so that it goes away with it; closes on Escape or a click outside
    auto *popup = new QFrame(view, Qt::Popup);
    popup->setAttribute(Qt::WA_DeleteOnClose);
    popup->setFrameStyle(QFrame::StyledPanel | QFrame::Sunken);
    popup->setProperty("_breeze_force_frame", true);
    popup->setAttribute(Qt::WA_TranslucentBackground);
    popup->setWindowFlags(Qt::FramelessWindowHint | Qt::BypassGraphicsProxyWidget | Qt::Popup);

    QPalette popupPalette = popup->palette();
    popupPalette.setColor(QPalette::WindowText, colors.separator); // the frame
    popupPalette.setColor(QPalette::Window, colors.border);
    popup->setPalette(popupPalette);
    popup->setAutoFillBackground(true);

    auto *layout = new QVBoxLayout(popup);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);

    // Header: what changed, and a close button
    auto *header = new QWidget(popup);
    auto *headerLayout = new QHBoxLayout(header);
    const int spacing = popup->style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing);
    headerLayout->setContentsMargins(spacing, 0, 0, 0);

    auto *title = new QLabel(summary(changes), header);
    QPalette titlePalette = title->palette();
    titlePalette.setColor(QPalette::WindowText, colors.text);
    title->setPalette(titlePalette);
    QFont titleFont = title->font();
    titleFont.setBold(true);
    title->setFont(titleFont);
    headerLayout->addWidget(title, 1);

    auto *closeButton = new QToolButton(header);
    closeButton->setAutoRaise(true);
    closeButton->setIcon(KDE::icon(QStringLiteral("window-close"), KIconColors(view->palette()))); // Don't inherit popup palette
    closeButton->setToolTip(i18nc("@info:tooltip", "Close"));
    QObject::connect(closeButton, &QToolButton::clicked, popup, &QWidget::close);
    headerLayout->addWidget(closeButton);
    layout->addWidget(header);

    // The removed and added lines
    auto *edit = new ChangeTextEdit(colors, popup);
    edit->setFont(font);
    QPalette editPalette = edit->palette();
    editPalette.setColor(QPalette::Base, colors.background);
    editPalette.setColor(QPalette::Text, colors.text);
    edit->setPalette(editPalette);
    layout->addWidget(edit);

    const QFontMetrics fm(font);
    QList<Row> rows;
    int textWidth = 0;
    int maxTextHeight = view->height() / 2;
    qreal textHeight = 2 * edit->document()->documentMargin();
    QTextCursor cursor(edit->document());
    auto addRow = [&](const Row &row, const QString &text) {
        if (!rows.isEmpty()) {
            cursor.insertBlock();
        }
        QTextBlockFormat format;
        if (row.background.isValid()) {
            format.setBackground(row.background);
        }
        cursor.setBlockFormat(format);
        const QString expanded = expandTabs(text, tabWidth);
        cursor.insertText(expanded);
        textWidth = std::max(textWidth, fm.horizontalAdvance(expanded));
        rows.push_back(row);

        qreal blockHeight = edit->document()->documentLayout()->blockBoundingRect(cursor.block()).height();
        if (textHeight + blockHeight <= maxTextHeight || rows.size() <= 3) {
            textHeight += blockHeight;
        }
    };

    for (const auto &change : changes) {
        if (!rows.isEmpty()) {
            addRow(Row{}, QString());
        }
        for (int i = 0; i < change.removedLines.size(); ++i) {
            addRow(Row{.oldLine = change.oldStartLine + i + 1, .newLine = -1, .sign = u'-', .background = colors.removed}, change.removedLines[i]);
        }
        for (int i = 0; i < change.addedLines.size(); ++i) {
            addRow(Row{.oldLine = -1, .newLine = change.startLine + i + 1, .sign = u'+', .background = colors.added}, change.addedLines[i]);
        }
    }
    edit->setRows(rows);

    // Highlight like the document
    const auto definition = KTextEditor::Editor::instance()->repository().definitionForName(view->document()->highlightingMode());
    if (definition.isValid()) {
        auto *highlighter = new KSyntaxHighlighting::SyntaxHighlighter(edit->document());
        highlighter->setTheme(theme);
        highlighter->setDefinition(definition);
    }

    // Place it below the clicked line, from the start of the text to the right edge of the view
    QPoint linePos = view->cursorToCoordinate(KTextEditor::Cursor(line, 0));
    if (linePos.x() < 0 || linePos.y() < 0) {
        linePos = view->mapFromGlobal(QCursor::pos());
    }
    // Leave the gutter and the line numbers visible, start where the gutter of the popup lines up with the text
    auto *scrollBar = view->verticalScrollBar();
    const int scrollBarExtent = scrollBar->isVisible() ? scrollBar->width() : 0;
    const int left = std::max(0, linePos.x() - edit->gutterWidth() - 1);
    const int width = std::max(view->width() - left - scrollBarExtent, std::min(view->width(), 400));

    const int outerMargins = layout->contentsMargins().top() + layout->contentsMargins().bottom() + 2 * popup->frameWidth();
    int popupHeight = header->sizeHint().height() + qCeil(textHeight) + outerMargins;
    if (textWidth + 2 * static_cast<int>(edit->document()->documentMargin()) > width - edit->gutterWidth() - 2) {
        // Room for the horizontal scroll bar
        popupHeight += edit->horizontalScrollBar()->sizeHint().height();
    }

    popup->resize(width, popupHeight + 1); // +1 required to avoid not needed vertical scrollbar

    QPoint pos = view->mapToGlobal(QPoint(left, linePos.y() + fm.height()));
    const int lineTop = view->mapToGlobal(linePos).y();

    // Keep it on the screen: above the line if there's no room below
    const QRect screen = view->screen()->availableGeometry();
    if (pos.y() + popupHeight > screen.bottom()) {
        pos.setY(std::max(screen.top(), lineTop - popupHeight));
    }
    pos.setX(std::clamp(pos.x(), screen.left(), std::max(screen.left(), screen.right() - width)));

    popup->move(pos);
    popup->show();
    edit->setFocus();
}
