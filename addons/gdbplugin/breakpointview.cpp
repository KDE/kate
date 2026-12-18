/*
 *    SPDX-FileCopyrightText: 2025 Waqar Ahmed <waqar.17a@gmail.com>
 *    SPDX-License-Identifier: LGPL-2.0-or-later
 */
#include "breakpointview.h"
#include <KTextEditor/Document>

#include <KConfigGroup>
#include <KLocalizedString>
#include <KTextEditor/Application>
#include <KTextEditor/Editor>
#include <KTextEditor/MainWindow>
#include <KTextEditor/View>

#include <QAbstractTableModel>
#include <QEvent>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QMenu>
#include <QMouseEvent>
#include <QStyledItemDelegate>
#include <QTreeView>
#include <QVBoxLayout>

#include <ktexteditor_utils.h>

#include <memory_resource>
#include <span>

namespace
{
Q_LOGGING_CATEGORY(kateBreakpoint, "kate-breakpoint", QtWarningMsg)

// TODO:
// - red dot remains after run to cursor
// - save/restore exception breakpoint filters

[[nodiscard]] static QString printBreakpoint(const QUrl &sourceId, const dap::SourceBreakpoint &def, const std::optional<dap::Breakpoint> &bp, const int bId)
{
    QString txtId = QStringLiteral("%1.").arg(bId);
    if (!bp) {
        txtId += QStringLiteral(" ");
    } else {
        if (bp->verified) {
            txtId += bp->id ? QString::number(bp->id.value()) : QStringLiteral("?");
        } else {
            txtId += QStringLiteral("!");
        }
    }

    QStringList out = {QStringLiteral("[%1] %2: %3").arg(txtId).arg(Utils::formatUrl(sourceId)).arg(def.line)};
    if (def.column) {
        out << QStringLiteral(", %1").arg(def.column.value());
    }
    if (bp) {
        if (bp->line) {
            out << QStringLiteral("->%1").arg(bp->line.value());
            if (bp->endLine) {
                out << QStringLiteral("-%1").arg(bp->endLine.value());
            }
            if (bp->column) {
                out << QStringLiteral(",%1").arg(bp->column.value());
                if (bp->endColumn) {
                    out << QStringLiteral("-%1").arg(bp->endColumn.value());
                }
            }
        }
    }
    if (def.condition) {
        out << QStringLiteral(" when {%1}").arg(def.condition.value());
    }
    if (def.hitCondition) {
        out << QStringLiteral(" hitcount {%1}").arg(def.hitCondition.value());
    }
    if (bp && bp->message) {
        out << QStringLiteral(" (%1)").arg(bp->message.value());
    }

    return out.join(QString());
}

// what happens to a breakpoint of run to cursor once it is hit
enum class OneShot {
    None,
    // it was added for run to cursor
    Remove,
    // it existed disabled and was only enabled for run to cursor
    Disable,
};

struct FileBreakpoint {
    QUrl url;
    dap::SourceBreakpoint sourceBreakpoint;
    std::optional<dap::Breakpoint> breakpoint;
    Qt::CheckState checkState = Qt::Checked;
    OneShot oneShot = OneShot::None;

    [[nodiscard]] bool isEnabled() const
    {
        return checkState == Qt::Checked;
    }

    [[nodiscard]] int line() const
    {
        if (breakpoint && breakpoint->line) {
            return breakpoint->line.value();
        }
        return sourceBreakpoint.line;
    }

    bool operator==(const FileBreakpoint &r) const
    {
        return url == r.url && breakpoint == r.breakpoint && checkState == r.checkState;
    }

    [[nodiscard]] QJsonObject toJson() const
    {
        QJsonObject ret;
        ret[QLatin1String("url")] = url.toString();
        ret[QLatin1String("breakpoint")] = sourceBreakpoint.toJson();
        ret[QLatin1String("checkState")] = checkState == Qt::Checked;
        return ret;
    }

    bool fromJson(const QJsonObject &object)
    {
        const auto inUrl = QUrl(object[QLatin1String("url")].toString());
        if (inUrl.isValid()) {
            this->url = inUrl;
            this->sourceBreakpoint = dap::SourceBreakpoint(object[QLatin1String("breakpoint")].toObject());
            this->checkState = object[QLatin1String("checkState")].toBool() ? Qt::Checked : Qt::Unchecked;
            return true;
        }
        return false;
    }
};

struct FunctionBreakpoint {
    dap::FunctionBreakpoint funcBreakpoint;
    std::optional<dap::Breakpoint> breakpoint;
    Qt::CheckState checkState = Qt::Checked;
    bool isOneShot = false;

    [[nodiscard]] bool isEnabled() const
    {
        return checkState == Qt::Checked;
    }

    [[nodiscard]] QJsonObject toJson() const
    {
        QJsonObject ret;
        ret[QLatin1String("function")] = funcBreakpoint.toJson();
        ret[QLatin1String("checkState")] = checkState == Qt::Checked;
        return ret;
    }

    bool fromJson(const QJsonObject &object)
    {
        funcBreakpoint = dap::FunctionBreakpoint(object[QLatin1String("function")].toObject());
        this->checkState = object[QLatin1String("checkState")].toBool() ? Qt::Checked : Qt::Unchecked;
        return true;
    }
};

enum TopLevelItem {
    LineBreakpointsItem = 0,
    FunctionBreakpointItem,
    ExceptionBreakpointItem,

    TopLevelItem_Last = ExceptionBreakpointItem,
};

class BreakpointViewDelegate : public QStyledItemDelegate
{
    const int IconPadding = 4;

public:
    struct IconButton {
        QIcon icon;
        std::function<void(const QModelIndex &index)> m_onClick;
        std::array<bool, TopLevelItem_Last + 1> m_enabledForItemKinds;

        [[nodiscard]] bool isEnabled(const QModelIndex &index) const
        {
            if (!index.isValid() || !index.parent().isValid()) {
                return false;
            }
            Q_ASSERT(index.internalId() < m_enabledForItemKinds.size());
            return m_enabledForItemKinds[index.internalId()];
        }
    };

    explicit BreakpointViewDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
    {
    }

    void addOverlayButton(IconButton button)
    {
        m_buttons.push_back(std::move(button));
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);

        if (option.state & QStyle::State_Enabled && (option.state & QStyle::State_MouseOver)) {
            const int w = option.decorationSize.width();
            const int totalWidth = static_cast<int>(m_buttons.size()) * (w + IconPadding);
            int x = option.rect.right() - totalWidth;
            for (const auto &button : m_buttons) {
                if (button.isEnabled(index)) {
                    QRect iconRect(x, option.rect.top(), w, option.rect.height());
                    button.icon.paint(painter, iconRect, Qt::AlignCenter);
                }
                x += w + IconPadding;
            }
        }
    }

    bool editorEvent(QEvent *event, QAbstractItemModel *model, const QStyleOptionViewItem &option, const QModelIndex &index) override
    {
        switch (event->type()) {
        case QEvent::MouseButtonRelease: {
            const int w = option.decorationSize.width();
            const int totalWidth = static_cast<int>(m_buttons.size()) * (w + IconPadding);
            int x = option.rect.right() - totalWidth;
            auto me = static_cast<QMouseEvent *>(event);
            for (const auto &button : m_buttons) {
                if (button.isEnabled(index)) {
                    QRect iconRect(x, option.rect.top(), w, option.rect.height());
                    if (iconRect.contains(me->pos())) {
                        button.m_onClick(index);
                        return true;
                    }
                }
                x += w + IconPadding;
            }

        } break;
        default:
            break;
        }

        return QStyledItemDelegate::editorEvent(event, model, option, index);
    }

private:
    std::vector<IconButton> m_buttons;
};
}

class BreakpointModel : public QAbstractItemModel
{
    Q_OBJECT

    enum Columns {
        Column0,

        Columns_Count
    };

    static constexpr quintptr Root = 0xFFFFFFFF;

    QList<FileBreakpoint> m_lineBreakpoints;
    QList<FunctionBreakpoint> m_funcBreakpoints;
    QList<dap::ExceptionBreakpointsFilter> m_exceptionBreakpoints;

public:
    explicit BreakpointModel(QObject *parent)
        : QAbstractItemModel(parent)
    {
        beginInsertRows({}, 0, TopLevelItem_Last);
        endInsertRows();
    }

    [[nodiscard]] int columnCount(const QModelIndex & = {}) const override
    {
        return Columns_Count;
    }

    [[nodiscard]] int rowCount(const QModelIndex &parent) const override
    {
        if (!parent.isValid()) {
            return TopLevelItem_Last + 1;
        }
        if (parent.internalId() == Root) {
            const auto topLevelItem = TopLevelItem(parent.row());
            switch (topLevelItem) {
            case LineBreakpointsItem:
                return m_lineBreakpoints.size();
            case FunctionBreakpointItem:
                return m_funcBreakpoints.size();
            case ExceptionBreakpointItem:
                return m_exceptionBreakpoints.size();
            }
            Q_ASSERT(false);
        }
        return 0;
    }

    [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex &parent) const override
    {
        auto rootIndex = Root;
        if (parent.isValid()) {
            if (parent.internalId() == Root) {
                rootIndex = parent.row();
            } else {
                Q_ASSERT(false);
            }
        }
        return createIndex(row, column, rootIndex);
    }

    [[nodiscard]] QModelIndex parent(const QModelIndex &child) const override
    {
        if (child.isValid()) {
            if (child.internalId() == Root) {
                return {};
            }
            const int row = static_cast<int>(child.internalId());
            return createIndex(row, 0, Root);
        }
        return {};
    }

    [[nodiscard]] bool hasChildren(const QModelIndex &parent) const override
    {
        if (parent.isValid()) {
            if (parent.internalId() == Root) {
                const auto topLevelItem = TopLevelItem(parent.row());
                switch (topLevelItem) {
                case LineBreakpointsItem:
                    return !m_lineBreakpoints.empty();
                case FunctionBreakpointItem:
                    return !m_funcBreakpoints.empty();
                case ExceptionBreakpointItem:
                    return !m_exceptionBreakpoints.empty();
                }
                qCWarning(kateBreakpoint, "Invalid top level item: %d", parent.row());
                Q_ASSERT(false);
            } else {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid()) {
            return {};
        }

        const int row = index.row();

        if (index.internalId() == Root) {
            if (role == Qt::DisplayRole) {
                const auto topLevelItem = TopLevelItem(row);
                switch (topLevelItem) {
                case LineBreakpointsItem:
                    return i18n("Line Breakpoints");
                case FunctionBreakpointItem:
                    return i18n("Function Breakpoints");
                case ExceptionBreakpointItem:
                    return i18n("Exception Breakpoints");
                }
            }
            if (role == Qt::FontRole) {
                QFont font;
                font.setBold(true);
                return font;
            }
        } else {
            int rootIndex = static_cast<int>(index.internalId());
            if (rootIndex > TopLevelItem_Last) {
                Q_ASSERT(false);
                return {};
            }

            const int col = index.column();
            if (rootIndex == LineBreakpointsItem) {
                if (row >= m_lineBreakpoints.size()) {
                    qCWarning(kateBreakpoint, "Invalid row: %d", row);
                    return {};
                }
                const auto &item = m_lineBreakpoints[row].breakpoint;

                if (role == Qt::DisplayRole && col == Column0) {
                    QString fileName;
                    if (item && item->source.has_value()) {
                        fileName = item->source.value().name;
                    }
                    if (fileName.isEmpty()) {
                        fileName = m_lineBreakpoints[row].url.fileName();
                    }
                    const int line = m_lineBreakpoints[row].line();
                    return QStringLiteral("%1:%2").arg(fileName).arg(line);
                }

                if (role == Qt::CheckStateRole) {
                    return m_lineBreakpoints[row].checkState;
                }

                if (role == Qt::ToolTipRole && col == Column0) {
                    if (item && item->source.has_value()) {
                        return item->source.value().path.toDisplayString(QUrl::PreferLocalFile);
                    } else {
                        return m_lineBreakpoints[row].url.toDisplayString(QUrl::PreferLocalFile);
                    }
                }
            } else if (rootIndex == FunctionBreakpointItem) {
                if (row >= m_funcBreakpoints.size()) {
                    qCWarning(kateBreakpoint, "Invalid row (function breakpoint): %d", row);
                    return {};
                }

                if (role == Qt::DisplayRole) {
                    const auto &item = m_funcBreakpoints[index.row()];
                    if (col == Column0) {
                        const bool hasBreakpoint = item.breakpoint.has_value();
                        QString verified;
                        QString address;
                        if (hasBreakpoint) {
                            verified = item.breakpoint->verified ? i18n("verified") : i18n("pending");
                            address = item.breakpoint->instructionReference.has_value()
                                ? QStringLiteral(" (%1)").arg(item.breakpoint->instructionReference.value())
                                : QString();
                        } else {
                            verified = i18n("pending");
                        }
                        return QStringLiteral("%1%2 [%3]").arg(item.funcBreakpoint.function, address, verified);
                    }
                }

                if (role == Qt::CheckStateRole) {
                    return m_funcBreakpoints[row].checkState;
                }
            } else if (rootIndex == ExceptionBreakpointItem) {
                const auto &item = m_exceptionBreakpoints[index.row()];
                if (role == Qt::DisplayRole && col == Column0) {
                    return QStringLiteral("%1 - %2").arg(item.filter, item.label);
                }

                if (role == Qt::CheckStateRole) {
                    return (item.defaultValue.has_value() && item.defaultValue.value() == true) ? Qt::Checked : Qt::Unchecked;
                }

                if (role == Qt::ToolTipRole && item.description.has_value()) {
                    return item.description.value();
                }
            } else {
                Q_UNREACHABLE();
            }
        }

        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override
    {
        if (role == Qt::CheckStateRole && index.isValid() && !hasChildren(index) && value.isValid()) {
            if (index.internalId() == LineBreakpointsItem) {
                if (index.row() >= 0 && index.row() < m_lineBreakpoints.size()) {
                    auto &bp = m_lineBreakpoints[index.row()];
                    bp.checkState = value.value<Qt::CheckState>();
                    Q_EMIT dataChanged(index, index, {role});

                    const int line = bp.breakpoint ? bp.breakpoint->line.value_or(-1) : bp.sourceBreakpoint.line;
                    if (line >= 0) {
                        Q_EMIT breakpointEnabledChanged(bp.url, line, bp.isEnabled());
                    }
                    return true;
                }
            } else if (index.internalId() == FunctionBreakpointItem) {
                if (index.row() >= 0 && index.row() < m_funcBreakpoints.size()) {
                    auto &bp = m_funcBreakpoints[index.row()];
                    bp.checkState = value.value<Qt::CheckState>();
                    Q_EMIT dataChanged(index, index, {role});
                    Q_EMIT functionBreakpointEnabledChanged();
                    return true;
                }
            } else if (index.internalId() == ExceptionBreakpointItem) {
                if (index.row() >= 0 && index.row() < m_exceptionBreakpoints.size()) {
                    m_exceptionBreakpoints[index.row()].defaultValue = value.value<Qt::CheckState>() == Qt::Checked;
                    Q_EMIT dataChanged(index, index, {role});
                    Q_EMIT exceptionBreakpointsChanged();
                    return true;
                }
            } else {
                Q_UNREACHABLE();
            }
        }
        return false;
    }

    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex &index) const override
    {
        auto flags = QAbstractItemModel::flags(index);
        if (hasChildren(index)) {
            return flags;
        }

        flags |= Qt::ItemIsUserCheckable;
        return flags;
    }

    [[nodiscard]] static QList<dap::SourceBreakpoint> toSourceBreakpoints(QList<FileBreakpoint> &breakpoints)
    {
        QList<dap::SourceBreakpoint> ret;
        ret.reserve(breakpoints.size());
        for (auto &bp : breakpoints) {
            auto &sourceBreakpoint = bp.sourceBreakpoint;
            if (bp.breakpoint && bp.breakpoint->line.has_value()) {
                // use dap::Breakpoint line if available
                sourceBreakpoint.line = bp.breakpoint->line.value();
            }
            ret.push_back(sourceBreakpoint);
        }
        return ret;
    }

    [[nodiscard]] QList<dap::SourceBreakpoint> sourceBreakpointsForPath(const QUrl &url)
    {
        QList<FileBreakpoint> breakpoints;
        for (const auto &b : std::as_const(m_lineBreakpoints)) {
            if (b.isEnabled() && b.url == url) {
                breakpoints.push_back(b);
            }
        }
        return toSourceBreakpoints(breakpoints);
    }

    [[nodiscard]] QList<dap::SourceBreakpoint>
    toggleBreakpoint(const QUrl &url, const dap::SourceBreakpoint &bp, bool isOneShot, std::optional<bool> breakpointEnabledChange)
    {
        if (breakpointEnabledChange) {
            return sourceBreakpointsForPath(url);
        }

        auto existing = getFileBreakpoints(url);
        auto it = std::lower_bound(existing.begin(), existing.end(), bp, [](const FileBreakpoint &l, const dap::SourceBreakpoint &val) {
            return l.line() < val.line;
        });
        const auto fileStart = existing.empty() ? m_lineBreakpoints.size() : existing.data() - m_lineBreakpoints.data();
        const auto pos = fileStart + static_cast<int>(std::distance(existing.begin(), it));

        const auto parent = index(LineBreakpointsItem, 0, QModelIndex());
        if (it == existing.end() || it->line() != bp.line) {
            beginInsertRows(parent, pos, pos);
            m_lineBreakpoints.insert(pos,
                                     FileBreakpoint{
                                         .url = url,
                                         .sourceBreakpoint = bp,
                                         .breakpoint = {},
                                         .oneShot = isOneShot ? OneShot::Remove : OneShot::None,
                                     });
            endInsertRows();
        } else {
            if (isOneShot) {
                // run to cursor on an existing breakpoint keeps it, a disabled one is only enabled until it is hit
                auto &existingBp = m_lineBreakpoints[pos];
                if (!existingBp.isEnabled()) {
                    existingBp.oneShot = OneShot::Disable;
                    existingBp.checkState = Qt::Checked;
                    auto thisIdx = index(pos, 0, parent);
                    Q_EMIT dataChanged(thisIdx, thisIdx);
                }
            } else {
                beginRemoveRows(parent, pos, pos);
                m_lineBreakpoints.remove(pos);
                endRemoveRows();
            }
        }

        return sourceBreakpointsForPath(url);
    }

    void fileBreakpointsSet(const QUrl &url, QList<dap::Breakpoint> newDapBreakpoints)
    {
        qCDebug(kateBreakpoint, "file breakpoints set");

        std::byte memory[sizeof(FileBreakpoint) * 30];
        std::pmr::monotonic_buffer_resource allocator(memory, sizeof(memory));

        // the response is in the order of the request, i.e. the enabled breakpoints of the file. Breakpoints the
        // debugger couldn't resolve yet (e.g. in a library that isn't loaded yet) have no line, keep the requested one
        const auto requested = sourceBreakpointsForPath(url);
        if (requested.size() == newDapBreakpoints.size()) {
            for (int i = 0; i < newDapBreakpoints.size(); ++i) {
                if (!newDapBreakpoints[i].line) {
                    newDapBreakpoints[i].line = requested[i].line;
                }
            }
        }

        std::span oldBreakpoints = getFileBreakpoints(url);

        // ensure elements are sorted
        std::sort(newDapBreakpoints.begin(), newDapBreakpoints.end(), [](const dap::Breakpoint &l, const dap::Breakpoint &r) {
            return l.line < r.line;
        });

        std::pmr::vector<FileBreakpoint> newBreakpoints(&allocator);
        newBreakpoints.reserve(newDapBreakpoints.size());
        for (auto &&b : newDapBreakpoints) {
            newBreakpoints.push_back(FileBreakpoint{.url = url, .sourceBreakpoint = dap::SourceBreakpoint{INT_MAX}, .breakpoint = std::move(b)});
        }

        auto sortedUniqueInsert = [&newBreakpoints](const FileBreakpoint &b) {
            auto it = std::lower_bound(newBreakpoints.begin(), newBreakpoints.end(), b, [](const FileBreakpoint &l, const FileBreakpoint &val) {
                return l.breakpoint->line < val.line();
            });
            if (it == newBreakpoints.end() || it->breakpoint->line != b.breakpoint->line) {
                newBreakpoints.insert(it, b);
            }
        };

        // merge all old disabled breakpoints into new ones
        for (const auto &b : oldBreakpoints) {
            if (!b.isEnabled()) {
                sortedUniqueInsert(b);
            }
        }

        const auto parent = index(LineBreakpointsItem, 0, QModelIndex());

        if (oldBreakpoints.size() != static_cast<size_t>(newBreakpoints.size())) {
            auto setDifference = [&allocator](const auto &list1, const auto &list2) {
                std::pmr::vector<FileBreakpoint> ret(&allocator);
                auto lessThanByLine = [](const FileBreakpoint &l, const FileBreakpoint &r) {
                    return l.line() < r.line();
                };
                std::set_difference(list1.begin(), list1.end(), list2.begin(), list2.end(), std::back_inserter(ret), lessThanByLine);
                return ret;
            };

            std::pmr::vector<FileBreakpoint> newlyAddedBreakpoints = setDifference(newBreakpoints, oldBreakpoints);
            std::pmr::vector<FileBreakpoint> removedBreakpoints = setDifference(oldBreakpoints, newBreakpoints);

            if (!removedBreakpoints.empty()) {
                const auto startIndex = oldBreakpoints.empty() ? m_lineBreakpoints.size() : static_cast<int>(oldBreakpoints.data() - m_lineBreakpoints.data());
                for (const auto &b : removedBreakpoints) {
                    int i = m_lineBreakpoints.indexOf(b, startIndex);
                    Q_ASSERT(i >= 0);
                    beginRemoveRows(parent, i, i);
                    m_lineBreakpoints.remove(i);
                    endRemoveRows();
                }
            }

            if (!newlyAddedBreakpoints.empty()) {
                // get breakpoints again as they might be invalidated above
                oldBreakpoints = getFileBreakpoints(url);
                const auto startIndex = oldBreakpoints.empty() ? m_lineBreakpoints.size() : static_cast<int>(oldBreakpoints.data() - m_lineBreakpoints.data());
                auto lessThanByLine = [](const FileBreakpoint &l, const FileBreakpoint &r) {
                    return l.line() < r.line();
                };

                for (const auto &b : newlyAddedBreakpoints) {
                    auto it = std::lower_bound(oldBreakpoints.begin(), oldBreakpoints.end(), b, lessThanByLine);
                    Q_ASSERT(it == oldBreakpoints.end() || it->line() != b.line());
                    const auto pos = startIndex + static_cast<int>(std::distance(oldBreakpoints.begin(), it));
                    beginInsertRows(parent, pos, pos);
                    m_lineBreakpoints.insert(pos, b);
                    endInsertRows();
                }
            }

            oldBreakpoints = getFileBreakpoints(url);
            Q_ASSERT(oldBreakpoints.size() == static_cast<size_t>(newBreakpoints.size()));
            // replace the old list below, important as breakpoint ids might have changed even though line/url info matches
        }

        // just replace the old list and emit data changed
        if (!newBreakpoints.empty()) {
            const auto startIndex = oldBreakpoints.empty() ? m_lineBreakpoints.size() : static_cast<int>(oldBreakpoints.data() - m_lineBreakpoints.data());
            auto it = newBreakpoints.begin();
            for (auto &oldBP : oldBreakpoints) {
                oldBP.breakpoint = std::move(it->breakpoint);
                it++;
            }
            Q_EMIT dataChanged(index(startIndex, 0, parent), index(startIndex + newBreakpoints.size() - 1, columnCount(parent) - 1, parent));
        }
    }

    void onBreakpointEvent(const dap::Breakpoint &bp, BackendInterface::BreakpointEventKind kind)
    {
        qCDebug(kateBreakpoint,
                "Breakpoint event, kind: %d, breakpoint: %ls:%d",
                (int)kind,
                qUtf16Printable(bp.source.value_or(dap::Source{}).name),
                bp.line.value_or(-1));

        switch (kind) {
        case BackendInterface::New:
            addNewBreakpoint(bp);
            break;
        case BackendInterface::Changed:
            onBreakpointChanged(bp);
            break;
        case BackendInterface::Removed:
            onBreakpointRemoved(bp);
            break;
        }
    }

    void addNewBreakpoint(const dap::Breakpoint &bp)
    {
        if (!bp.source) {
            qCWarning(kateBreakpoint, "new breakpoint: ignoring because no source set");
            return;
        }

        const auto url = bp.source.value().path;
        const auto fileBreakpoints = getFileBreakpoints(url);
        auto it = std::lower_bound(fileBreakpoints.begin(), fileBreakpoints.end(), bp, [](const FileBreakpoint &l, const dap::Breakpoint &val) {
            return l.line() < val.line;
        });
        const auto fileStart = fileBreakpoints.empty() ? m_lineBreakpoints.size() : fileBreakpoints.data() - m_lineBreakpoints.data();
        const auto pos = fileStart + static_cast<int>(std::distance(fileBreakpoints.begin(), it));

        const auto parent = index(LineBreakpointsItem, 0, QModelIndex());
        beginInsertRows(parent, pos, pos);
        m_lineBreakpoints.insert(pos,
                                 FileBreakpoint{
                                     .url = url,
                                     .sourceBreakpoint = dap::SourceBreakpoint(bp.line.has_value() ? bp.line.value() : INT_MAX),
                                     .breakpoint = bp,
                                 });
        endInsertRows();

        if (bp.line && bp.source.has_value() && !bp.source.value().path.isEmpty()) {
            Q_EMIT breakpointChanged(bp.source.value().path, std::nullopt, bp.line.value(), BackendInterface::BreakpointEventKind::New);
        }
    }

    void onBreakpointChanged(const dap::Breakpoint &bp)
    {
        if (!bp.id) {
            // ignore if no source or id
            return;
        }

        const auto id = bp.id.value();

        // Line breakpoint update
        if (auto it = std::find_if(m_lineBreakpoints.begin(),
                                   m_lineBreakpoints.end(),
                                   [id](const FileBreakpoint &fp) {
                                       return fp.breakpoint && fp.breakpoint->id == id;
                                   });
            it != m_lineBreakpoints.end()) {
            if (it->breakpoint == bp) {
                return;
            }

            // the debugger might report another path for the same file, e.g. the resolved one of a symlink
            const auto url = it->url;
            const auto fileBreakpoints = getFileBreakpoints(url);
            const int fileStartIdx = static_cast<int>(fileBreakpoints.data() - m_lineBreakpoints.data());

            // a breakpoint without line, e.g. pending again, stays where it is
            auto newBp = bp;
            if (!newBp.line) {
                newBp.line = it->line();
            }
            auto fit = std::lower_bound(fileBreakpoints.begin(), fileBreakpoints.end(), newBp.line.value(), [](const FileBreakpoint &l, int line) {
                return l.line() < line;
            });
            qsizetype newPos = fileStartIdx + std::distance(fileBreakpoints.begin(), fit);
            const qsizetype oldPos = std::distance(m_lineBreakpoints.begin(), it);
            const auto parent = index(LineBreakpointsItem, 0, QModelIndex());
            const auto oldLine = it->line();

            if (newPos > oldPos) {
                newPos -= 1;
            }

            if (newPos == oldPos) {
                it->breakpoint = newBp;

                const int pos = it - m_lineBreakpoints.begin();

                Q_EMIT dataChanged(index(pos, 0, parent), index(pos, columnCount() - 1, parent));
            } else {
                // beginMoveRows api is garbage, when moving items to a higher pos, we need to +1
                auto dest = newPos > oldPos ? newPos + 1 : newPos;
                beginMoveRows(parent, oldPos, oldPos, parent, dest);
                qCDebug(kateBreakpoint, "onBreakpointChanged: oldPos %lld, newPos: %lld, total: %lld", oldPos, newPos, m_lineBreakpoints.size());
                m_lineBreakpoints.move(oldPos, newPos);
                m_lineBreakpoints[newPos].breakpoint = newBp;
                endMoveRows();
            }

            Q_EMIT breakpointChanged(url, oldLine, newBp.line.value(), BackendInterface::BreakpointEventKind::Changed);
        }
        // Function breakpoint update
        else if (auto funcBreakPointIt = std::find_if(m_funcBreakpoints.begin(),
                                                      m_funcBreakpoints.end(),
                                                      [id](const FunctionBreakpoint &b) {
                                                          return b.breakpoint.has_value() && b.breakpoint->id == id;
                                                      });
                 funcBreakPointIt != m_funcBreakpoints.end()) {
            funcBreakPointIt->breakpoint = bp;
            const auto parent = index(FunctionBreakpointItem, 0, QModelIndex());
            const auto row = static_cast<int>(std::distance(m_funcBreakpoints.begin(), funcBreakPointIt));
            const auto updateBP = index(row, 0, parent);
            Q_EMIT dataChanged(updateBP, updateBP);
        } else {
            qCWarning(kateBreakpoint, "Unknown breakpoint update event");
        }
    }

    void onBreakpointRemoved(const dap::Breakpoint &bp)
    {
        if (!bp.id) {
            return;
        }
        const auto id = bp.id.value();
        // Line breakpoint
        if (auto it = std::find_if(m_lineBreakpoints.begin(),
                                   m_lineBreakpoints.end(),
                                   [id](const FileBreakpoint &fp) {
                                       return fp.breakpoint && fp.breakpoint->id == id;
                                   });
            it != m_lineBreakpoints.end()) {
            if (it == m_lineBreakpoints.end()) {
                qCWarning(kateBreakpoint, "breakpoint-remove: Unexpected didn't find a breakpoint in the model for id: %d", id);
                return;
            }

            const int pos = it - m_lineBreakpoints.begin();
            const auto parent = index(LineBreakpointsItem, 0, QModelIndex());
            beginRemoveRows(parent, pos, pos);
            m_lineBreakpoints.remove(pos);
            endRemoveRows();

            if (bp.line && bp.source.has_value() && !bp.source.value().path.isEmpty()) {
                Q_EMIT breakpointChanged(bp.source.value().path, std::nullopt, bp.line.value(), BackendInterface::BreakpointEventKind::Removed);
            }
        }
        // Func breakpoint
        else if (auto funcBreakPointIt = std::find_if(m_funcBreakpoints.begin(),
                                                      m_funcBreakpoints.end(),
                                                      [id](const FunctionBreakpoint &b) {
                                                          return b.breakpoint.has_value() && b.breakpoint->id == id;
                                                      });
                 funcBreakPointIt != m_funcBreakpoints.end()) {
            const auto parent = index(FunctionBreakpointItem, 0, QModelIndex());
            const auto row = static_cast<int>(std::distance(m_funcBreakpoints.begin(), funcBreakPointIt));
            beginRemoveRows(parent, row, row);
            m_funcBreakpoints.remove(row);
            endRemoveRows();
        } else {
            qCWarning(kateBreakpoint, "Unknown breakpoint remove event");
        }
    }

    [[nodiscard]] std::map<QUrl, QList<dap::SourceBreakpoint>> allBreakpoints() const
    {
        std::map<QUrl, QList<dap::SourceBreakpoint>> ret;
        for (const auto &fileBreakpoint : m_lineBreakpoints) {
            if (fileBreakpoint.isEnabled()) {
                auto sourceBreakpoint = fileBreakpoint.sourceBreakpoint;
                if (fileBreakpoint.breakpoint && fileBreakpoint.breakpoint->line.has_value()) {
                    sourceBreakpoint.line = fileBreakpoint.breakpoint->line.value();
                }
                ret[fileBreakpoint.url] << sourceBreakpoint;
            }
        }
        return ret;
    }

    [[nodiscard]] QString printBreakpoints()
    {
        QString out;
        int bId = 0;
        for (const auto &breakpoint : std::as_const(m_lineBreakpoints)) {
            out += printBreakpoint(breakpoint.url, breakpoint.sourceBreakpoint, breakpoint.breakpoint, bId);
            out += QStringLiteral("\n");
            ++bId;
        }
        return out;
    }

    [[nodiscard]] std::span<FileBreakpoint> getFileBreakpoints(const QUrl &url)
    {
        auto it = std::find_if(m_lineBreakpoints.begin(), m_lineBreakpoints.end(), [url](const FileBreakpoint &fp) {
            return url == fp.url;
        });
        auto start = it;

        if (start == m_lineBreakpoints.end()) {
            return {};
        }

        while (it != m_lineBreakpoints.end() && it->url == url) {
            ++it;
        }
        return std::span{start, it};
    }

    void clearLineBreakpoints()
    {
        if (m_lineBreakpoints.empty()) {
            return;
        }
        const auto parent = index(LineBreakpointsItem, 0, QModelIndex());
        beginRemoveRows(parent, 0, m_lineBreakpoints.size() - 1);
        m_lineBreakpoints.clear();
        endRemoveRows();
    }

    [[nodiscard]] OneShot oneShotAtLine(const QUrl &url, int line)
    {
        const auto breakpoints = getFileBreakpoints(url);
        auto it = std::find_if(breakpoints.begin(), breakpoints.end(), [line](const FileBreakpoint &n) {
            return n.breakpoint.has_value() && n.breakpoint->line == line;
        });
        return it != breakpoints.end() ? it->oneShot : OneShot::None;
    }

    void disableOneShotBreakpoint(const QUrl &url, int line)
    {
        const auto breakpoints = getFileBreakpoints(url);
        auto it = std::find_if(breakpoints.begin(), breakpoints.end(), [line](const FileBreakpoint &n) {
            return n.breakpoint.has_value() && n.breakpoint->line == line;
        });
        if (it != breakpoints.end()) {
            it->oneShot = OneShot::None;
            const int row = static_cast<int>(&*it - m_lineBreakpoints.data());
            setData(index(row, 0, index(LineBreakpointsItem, 0, QModelIndex())), Qt::Unchecked, Qt::CheckStateRole);
        }
    }

    [[nodiscard]] bool hasBreakpointAtLine(const QUrl &url, int line)
    {
        const auto breakpoints = getFileBreakpoints(url);
        auto it = std::find_if(breakpoints.begin(), breakpoints.end(), [line](const FileBreakpoint &n) {
            return n.line() == line && n.isEnabled();
        });
        return it != breakpoints.end();
    }

    [[nodiscard]] std::pair<QUrl, int> fileAndLineForIndex(const QModelIndex &index)
    {
        Q_ASSERT(index.isValid() && index.model() == this);
        if (!index.parent().isValid()) {
            return {{}, -1};
        }
        if (index.row() >= 0 && index.row() < m_lineBreakpoints.size()) {
            const auto &item = m_lineBreakpoints[index.row()];
            return {item.url, item.line()};
        }
        return {{}, -1};
    }

    void removeLineBreakpoint(int row)
    {
        Q_ASSERT(row < m_lineBreakpoints.size());
        auto url = m_lineBreakpoints[row].url;
        auto line = m_lineBreakpoints[row].line();
        Q_EMIT lineBreakpointRemoveRequested(url, line);
    }

    [[nodiscard]] QList<dap::FunctionBreakpoint> functionBreakpoints() const
    {
        QList<dap::FunctionBreakpoint> ret;
        for (const auto &fp : m_funcBreakpoints) {
            if (fp.isEnabled()) {
                ret << fp.funcBreakpoint;
            }
        }
        return ret;
    }

    [[nodiscard]] QList<QAction *> actionsForIndex(const QModelIndex &index, QObject *parent)
    {
        QList<QAction *> ret;
        if (!index.isValid()) {
            return ret;
        }

        const bool isTopLevel = !index.parent().isValid();
        if (isTopLevel) {
            if (index.row() == FunctionBreakpointItem) {
                auto a = new QAction(i18n("Add Function Breakpoint…"), parent);
                connect(a, &QAction::triggered, this, &BreakpointModel::addFunctionBreakpointRequested);
                ret << a;

                a = new QAction(i18n("Clear All Function Breakpoints"), parent);
                a->setEnabled(rowCount(index) > 0);
                connect(a, &QAction::triggered, this, &BreakpointModel::clearAllFunctionBreakpoints);
                ret << a;
            }
        } else {
            if ((index.internalId() == LineBreakpointsItem || index.internalId() == FunctionBreakpointItem)) {
                auto a = new QAction(i18n("Remove Breakpoint"), parent);
                connect(a, &QAction::triggered, this, [this, persistentIndex = QPersistentModelIndex(index)] {
                    if (persistentIndex.isValid()) {
                        removeBreakpoint(persistentIndex);
                    }
                });
                ret << a;
            }
        }

        return ret;
    }

    [[nodiscard]] bool addFunctionBreakpoint(const QString &function)
    {
        auto it = std::find_if(m_funcBreakpoints.begin(), m_funcBreakpoints.end(), [&function](const FunctionBreakpoint &b) {
            return b.funcBreakpoint.function == function;
        });

        if (it == m_funcBreakpoints.end()) {
            const auto parent = index(FunctionBreakpointItem, 0, QModelIndex());
            const auto pos = m_funcBreakpoints.size();
            beginInsertRows(parent, pos, pos);
            m_funcBreakpoints.push_back(FunctionBreakpoint{
                .funcBreakpoint = dap::FunctionBreakpoint(function),
                .breakpoint = std::nullopt,
            });
            endInsertRows();
            return true;
        }

        return false;
    }

    void onFunctionBreakpointsSet(const QList<dap::FunctionBreakpoint> &requestedBreakpoints, const QList<dap::Breakpoint> &response)
    {
        qCDebug(kateBreakpoint, "function breakpoints set, requested: %lld, response: %lld", requestedBreakpoints.size(), response.size());

        const auto parent = index(FunctionBreakpointItem, 0, {});
        if (requestedBreakpoints.size() != response.size()) {
            qCWarning(kateBreakpoint, "Unexpected response and requested function breakpoints not equal");
            return;
        }

        const int oldCount = m_funcBreakpoints.size();
        const int newCount = response.size();

        if (newCount > 0) {
            const int startRow = oldCount;
            const int endRow = oldCount + newCount - 1;

            beginInsertRows(parent, startRow, endRow);
            for (int i = 0; i < newCount; ++i) {
                m_funcBreakpoints << FunctionBreakpoint{.funcBreakpoint = requestedBreakpoints[i], .breakpoint = response[i]};
            }
            endInsertRows();
        }

        // Collect ranges to remove
        QList<std::pair<int, int>> removalRanges;
        {
            int currentStart = -1;
            for (int i = 0; i < oldCount; ++i) {
                const bool isEnabled = m_funcBreakpoints.at(i).isEnabled();

                if (isEnabled && currentStart == -1) {
                    // Start of a new removable block
                    currentStart = i;
                } else if (!isEnabled && currentStart != -1) {
                    // End of the previous removable block
                    removalRanges.append({currentStart, i - 1});
                    currentStart = -1; // reset
                }
            }

            if (currentStart != -1) {
                removalRanges.append({currentStart, oldCount - 1});
            }
        }

        // remove backwards to maintain index stability during removal
        for (int i = removalRanges.size() - 1; i >= 0; --i) {
            const auto [start, end] = removalRanges[i];
            beginRemoveRows(parent, start, end);
            m_funcBreakpoints.remove(start, (end - start) + 1);
            endRemoveRows();
        }
    }

    void clearAllFunctionBreakpoints()
    {
        const auto parent = index(FunctionBreakpointItem, 0, {});
        beginRemoveRows(parent, 0, m_funcBreakpoints.size() - 1);
        m_funcBreakpoints.clear();
        endRemoveRows();

        Q_EMIT clearAllFunctionBreakpointsRequested();
    }

    void removeFunctionBreakpoint(int funcBreakpointIndex)
    {
        Q_ASSERT(funcBreakpointIndex < m_funcBreakpoints.size());

        const auto parent = index(FunctionBreakpointItem, 0, {});
        beginRemoveRows(parent, funcBreakpointIndex, funcBreakpointIndex);
        m_funcBreakpoints.remove(funcBreakpointIndex, 1);
        endRemoveRows();

        Q_EMIT functionBreakpointRemoved();
    }

    void setExceptionBreakpointFilters(const QList<dap::ExceptionBreakpointsFilter> &filters)
    {
        const auto parent = index(ExceptionBreakpointItem, 0, {});
        if (!m_exceptionBreakpoints.empty()) {
            beginRemoveRows(parent, 0, m_exceptionBreakpoints.size() - 1);
            m_exceptionBreakpoints.clear();
            endRemoveRows();
        }

        if (!filters.empty()) {
            beginInsertRows(parent, 0, filters.size() - 1);
            m_exceptionBreakpoints = filters;
            endInsertRows();
        }
    }

    [[nodiscard]] QStringList enabledExceptionBreakpoints() const
    {
        QStringList ret;
        for (const auto &b : m_exceptionBreakpoints) {
            if (b.defaultValue && b.defaultValue.value() == true) {
                ret << b.filter;
            }
        }
        return ret;
    }

    void removeBreakpoint(const QModelIndex &index)
    {
        if (!index.isValid() || !index.parent().isValid()) {
            Q_UNREACHABLE();
            return;
        }

        if (index.internalId() == LineBreakpointsItem) {
            removeLineBreakpoint(index.row());
        } else if (index.internalId() == FunctionBreakpointItem) {
            removeFunctionBreakpoint(index.row());
        }
    }

    void readSessionConfig(const KConfigGroup &config)
    {
        // We write to an empty model
        beginResetModel();

        m_lineBreakpoints.clear();
        m_exceptionBreakpoints.clear();
        m_funcBreakpoints.clear();

        {
            const QByteArray lineBreakpointsJson = config.readEntry("LineBreakpoints", QByteArray());
            QJsonParseError error;
            QJsonDocument doc = QJsonDocument::fromJson(lineBreakpointsJson, &error);
            if (error.error == QJsonParseError::NoError) {
                const auto breakpointsArray = doc.array();
                m_lineBreakpoints.reserve(breakpointsArray.size());

                for (const auto &breakJson : breakpointsArray) {
                    FileBreakpoint b;
                    if (b.fromJson(breakJson.toObject())) {
                        m_lineBreakpoints << b;
                    }
                }
            }
        }

        {
            const QByteArray funcBreakpointsJson = config.readEntry("FuncBreakpoints", QByteArray());
            QJsonParseError error;
            QJsonDocument doc = QJsonDocument::fromJson(funcBreakpointsJson, &error);
            if (error.error == QJsonParseError::NoError) {
                const auto breakpointsArray = doc.array();
                m_funcBreakpoints.reserve(breakpointsArray.size());

                for (const auto &breakJson : breakpointsArray) {
                    FunctionBreakpoint b;
                    if (b.fromJson(breakJson.toObject())) {
                        m_funcBreakpoints << b;
                    }
                }
            }
        }

        endResetModel();
    }

    void writeSessionConfig(KConfigGroup &config)
    {
        if (!m_lineBreakpoints.empty()) {
            QJsonArray lineBreakpointsJson;
            for (const auto &b : std::as_const(m_lineBreakpoints)) {
                lineBreakpointsJson.push_back(b.toJson());
            }
            config.writeEntry<QByteArray>("LineBreakpoints", QJsonDocument(lineBreakpointsJson).toJson(QJsonDocument::Compact));
        } else {
            config.deleteEntry("LineBreakpoints");
        }

        if (!m_funcBreakpoints.empty()) {
            QJsonArray funcBreakpointsJson;
            for (const auto &b : std::as_const(m_funcBreakpoints)) {
                funcBreakpointsJson.push_back(b.toJson());
            }
            config.writeEntry<QByteArray>("FuncBreakpoints", QJsonDocument(funcBreakpointsJson).toJson(QJsonDocument::Compact));
        } else {
            config.deleteEntry("FuncBreakpoints");
        }
    }

Q_SIGNALS:
    /**
     * Breakpoint at file:line changed
     * line is 1 based index
     */
    void breakpointChanged(const QUrl &url, std::optional<int> oldline, int line, BackendInterface::BreakpointEventKind);
    void breakpointEnabledChanged(const QUrl &url, int line, bool enabled);
    void addFunctionBreakpointRequested();
    void clearAllFunctionBreakpointsRequested();
    void functionBreakpointEnabledChanged();
    void exceptionBreakpointsChanged();
    void functionBreakpointRemoved();
    void lineBreakpointRemoveRequested(const QUrl &url, int line);
};

BreakpointView::BreakpointView(KTextEditor::MainWindow *mainWindow, BackendInterface *backend, QWidget *parent)
    : QWidget(parent)
    , m_mainWindow(mainWindow)
    , m_backend(backend)
    , m_treeview(new QTreeView(this))
    , m_breakpointModel(new BreakpointModel(this))
{
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins({});
    layout->addWidget(m_treeview);

    m_treeview->setUniformRowHeights(true);
    m_treeview->setHeaderHidden(true);
    m_treeview->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_treeview->setSelectionMode(QAbstractItemView::SingleSelection);

    connect(m_treeview, &QTreeView::doubleClicked, this, [this](const QModelIndex &index) {
        if (index.isValid()) {
            const auto [url, line] = m_breakpointModel->fileAndLineForIndex(index);
            if (url.isValid()) {
                if (auto view = m_mainWindow->openUrl(url)) {
                    view->setCursorPosition({line - 1, 0});
                }
            }
        }
    });

    QItemSelectionModel *m = m_treeview->selectionModel();
    m_treeview->setModel(m_breakpointModel);
    delete m;

    auto delegate = new BreakpointViewDelegate(this);
    delegate->addOverlayButton({
        .icon = QIcon::fromTheme(QStringLiteral("delete")),
        .m_onClick =
            [this](const QModelIndex &index) {
                m_breakpointModel->removeBreakpoint(index);
            },
        .m_enabledForItemKinds = {{
            /*LineBreakpointsItem=*/true,
            /*FunctionBreakpointItem=*/true,
            /*ExceptionBreakpointItem=*/false,
        }},
    });
    m_treeview->setItemDelegate(delegate);

    m_treeview->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_treeview, &QTreeView::customContextMenuRequested, this, &BreakpointView::onContextMenuRequested);

    connect(m_backend, &BackendInterface::breakPointsSet, this, &BreakpointView::slotBreakpointsSet);
    connect(m_backend, &BackendInterface::breakpointEvent, this, &BreakpointView::onBreakpointEvent);
    connect(m_backend, &BackendInterface::functionBreakpointsSet, m_breakpointModel, &BreakpointModel::onFunctionBreakpointsSet);
    connect(m_backend, &BackendInterface::debuggerCapabilitiesChanged, this, [this] {
        m_breakpointModel->setExceptionBreakpointFilters(m_backend->exceptionBreakpointFilters());
    });
    connect(m_backend, &BackendInterface::gdbEnded, this, [this] {
        m_breakpointModel->setExceptionBreakpointFilters({});
    });

    connect(m_backend, &BackendInterface::removeBreakpointRequested, this, &BreakpointView::onRemoveBreakpointRequested);
    connect(m_backend, &BackendInterface::addBreakpointRequested, this, &BreakpointView::onAddBreakpointRequested);
    connect(m_backend, &BackendInterface::listBreakpointsRequested, this, &BreakpointView::onListBreakpointsRequested);
    connect(m_backend, &BackendInterface::runToLineRequested, this, &BreakpointView::runToPosition);

    connect(m_breakpointModel,
            &BreakpointModel::breakpointChanged,
            this,
            [this](const QUrl &url, std::optional<int> oldLine, int line, BackendInterface::BreakpointEventKind kind) {
                auto app = KTextEditor::Editor::instance()->application();
                if (auto doc = app->findUrl(url)) {
                    disconnect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints);

                    if (kind == BackendInterface::BreakpointEventKind::Changed) {
                        if (oldLine.has_value()) {
                            doc->removeMark(oldLine.value() - 1, KTextEditor::Document::BreakpointActive);
                        }
                        // Ensure there is a red dot for this line
                        if ((doc->mark(line - 1) & KTextEditor::Document::BreakpointActive) == 0) {
                            doc->addMark(line - 1, KTextEditor::Document::BreakpointActive);
                        }
                    } else if (kind == BackendInterface::BreakpointEventKind::Removed) {
                        doc->removeMark(line - 1, KTextEditor::Document::BreakpointActive);
                    } else if (kind == BackendInterface::BreakpointEventKind::New) {
                        doc->addMark(line - 1, KTextEditor::Document::BreakpointActive);
                    }

                    connect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints, Qt::UniqueConnection);
                }
            });

    connect(m_breakpointModel, &BreakpointModel::breakpointEnabledChanged, this, [this](const QUrl &url, int line, bool enabled) {
        auto app = KTextEditor::Editor::instance()->application();

        if (auto doc = app->findUrl(url)) {
            disconnect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints);
            if (enabled) {
                doc->addMark(line - 1, KTextEditor::Document::BreakpointActive);
            } else {
                doc->removeMark(line - 1, KTextEditor::Document::BreakpointActive);
            }
            connect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints, Qt::UniqueConnection);
        }
        setBreakpoint(url, dap::SourceBreakpoint(line), enabled);
    });

    connect(m_breakpointModel, &BreakpointModel::addFunctionBreakpointRequested, this, &BreakpointView::onAddFunctionBreakpoint);
    connect(m_breakpointModel, &BreakpointModel::clearAllFunctionBreakpointsRequested, this, [this] {
        if (m_backend->debuggerRunning()) {
            m_backend->setFunctionBreakpoints({});
        }
    });
    connect(m_breakpointModel, &BreakpointModel::functionBreakpointEnabledChanged, this, [this] {
        if (m_backend->debuggerRunning()) {
            m_backend->setFunctionBreakpoints(m_breakpointModel->functionBreakpoints());
        }
    });
    connect(m_breakpointModel, &BreakpointModel::functionBreakpointRemoved, this, [this]() {
        if (m_backend->debuggerRunning()) {
            m_backend->setFunctionBreakpoints(m_breakpointModel->functionBreakpoints());
        }
    });
    connect(m_breakpointModel, &BreakpointModel::exceptionBreakpointsChanged, this, &BreakpointView::onExceptionBreakpointsChanged);
    connect(m_breakpointModel, &BreakpointModel::lineBreakpointRemoveRequested, this, &BreakpointView::onRemoveBreakpointRequested);

    connect(m_breakpointModel, &QAbstractItemModel::rowsInserted, this, [this](const QModelIndex &parentIdx) {
        if (parentIdx.isValid() && m_breakpointModel->rowCount(parentIdx) > 0 && !m_treeview->isExpanded(parentIdx)) {
            m_treeview->expand(parentIdx);
        }
    });

    const auto documents = KTextEditor::Editor::instance()->application()->documents();
    for (auto doc : documents) {
        enableBreakpointMarks(doc);
    }
    connect(KTextEditor::Editor::instance()->application(), &KTextEditor::Application::documentCreated, this, &BreakpointView::enableBreakpointMarks);
}

void BreakpointView::toggleBreakpoint()
{
    // qCDebug(kateBreakpoint, "%s", __FUNCTION__);

    if (m_backend->debuggerRunning() && !m_backend->canContinue()) {
        m_backend->slotInterrupt();
    } else {
        if (!m_mainWindow) {
            return;
        }

        KTextEditor::View *editView = m_mainWindow->activeView();
        if (!editView) {
            return;
        }
        QUrl currURL = editView->document()->url();
        if (!currURL.isValid()) {
            return;
        }

        int line = editView->cursorPosition().line() + 1;
        setBreakpoint(currURL, dap::SourceBreakpoint(line), {});
        addOrRemoveDocumentBreakpointMark(currURL, line, m_breakpointModel->hasBreakpointAtLine(currURL, line));
    }
}

void BreakpointView::slotBreakpointsSet(const QUrl &file, const QList<dap::Breakpoint> &breakpoints)
{
    qCDebug(kateBreakpoint, "%s %ls numBreakpoints: %lld", __FUNCTION__, qUtf16Printable(file.fileName()), breakpoints.size());
    auto app = KTextEditor::Editor::instance()->application();
    if (auto doc = app->findUrl(file)) {
        disconnect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints);

        for (const auto &bp : breakpoints) {
            if (bp.line) {
                const int line = bp.line.value() - 1;
                const auto mark = doc->mark(line);
                if ((mark & KTextEditor::Document::BreakpointActive) == 0) {
                    doc->addMark(line, KTextEditor::Document::BreakpointActive);
                    qCDebug(kateBreakpoint) << "add mark" << line;
                }
            }
        }

        const auto marks = doc->marks();
        for (const auto &[line, mark] : marks.asKeyValueRange()) {
            if (mark->type == KTextEditor::Document::BreakpointActive) {
                auto it = std::find_if(breakpoints.begin(), breakpoints.end(), [line](const dap::Breakpoint &bp) {
                    return bp.line.has_value() && line == bp.line.value() - 1;
                });
                if (it == breakpoints.end()) {
                    doc->removeMark(line, KTextEditor::Document::BreakpointActive);
                    qCDebug(kateBreakpoint) << "remove mark" << line;
                }
            }
        }

        connect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints, Qt::UniqueConnection);
    }

    m_breakpointModel->fileBreakpointsSet(file, breakpoints);
}

void BreakpointView::clearLineBreakpoints()
{
    qCDebug(kateBreakpoint, "%s", __FUNCTION__);

    if (m_backend->debuggerRunning()) {
        auto allBreakpoints = m_breakpointModel->allBreakpoints();
        for (auto &[url, breakpoints] : allBreakpoints) {
            breakpoints.clear();
            m_backend->setBreakpoints(url, breakpoints);
        }
    }

    // clear the model
    m_breakpointModel->clearLineBreakpoints();

    // remove all breakpoint marks in open files
    auto app = KTextEditor::Editor::instance()->application();
    const auto documents = app->documents();
    for (KTextEditor::Document *doc : documents) {
        const QHash<int, KTextEditor::Mark *> marks = doc->marks();
        if (!marks.isEmpty()) {
            disconnect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints);
            QHashIterator<int, KTextEditor::Mark *> i(marks);
            while (i.hasNext()) {
                i.next();
                if (i.value()->type & KTextEditor::Document::BreakpointActive) {
                    doc->removeMark(i.value()->line, KTextEditor::Document::BreakpointActive);
                }
            }
            connect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints, Qt::UniqueConnection);
        }
    }
}

void BreakpointView::runToCursor()
{
    KTextEditor::View *editView = m_mainWindow->activeView();
    QUrl currURL = editView->document()->url();
    if (!currURL.isValid()) {
        return;
    }
    KTextEditor::Cursor cursor = editView->cursorPosition();

    runToPosition(currURL, cursor.line() + 1);
}

void BreakpointView::onStoppedAtLine(const QUrl &url, int line)
{
    Q_ASSERT(m_backend->canContinue());
    switch (m_breakpointModel->oneShotAtLine(url, line)) {
    case OneShot::None:
        break;
    case OneShot::Remove:
        qCDebug(kateBreakpoint, "run-to-cursor, removing one-shot breakpoint");
        setBreakpoint(url, dap::SourceBreakpoint(line), std::nullopt);
        break;
    case OneShot::Disable:
        qCDebug(kateBreakpoint, "run-to-cursor, disabling the breakpoint again");
        m_breakpointModel->disableOneShotBreakpoint(url, line);
        break;
    }
}

void BreakpointView::updateBreakpoints(const KTextEditor::Document *document, const KTextEditor::Mark mark)
{
    if (!document->url().isValid()) {
        return;
    }

    if (mark.type == KTextEditor::Document::MarkTypes::BreakpointActive) {
        if (m_backend->debuggerRunning() && !m_backend->canContinue()) {
            m_backend->slotInterrupt();
        }
        setBreakpoint(document->url(), dap::SourceBreakpoint(mark.line + 1), {});
    }
}

void BreakpointView::setBreakpoint(const QUrl &file, const dap::SourceBreakpoint &bp, std::optional<bool> enabledStateChange, bool isOneShot)
{
    auto breakpoints = m_breakpointModel->toggleBreakpoint(file, bp, isOneShot, enabledStateChange);
    if (m_backend->debuggerRunning()) {
        m_backend->setBreakpoints(file, breakpoints);
    }
}

void BreakpointView::enableBreakpointMarks(KTextEditor::Document *doc)
{
    if (doc) {
        doc->setEditableMarks(doc->editableMarks() | KTextEditor::Document::BreakpointActive);
        doc->setMarkDescription(KTextEditor::Document::BreakpointActive, i18n("Breakpoint"));
        doc->setMarkIcon(KTextEditor::Document::BreakpointActive, QIcon::fromTheme(QStringLiteral("media-record")));

        // Update breakpoints when they're added or removed to the debugger
        connect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints, Qt::UniqueConnection);

        // When a view is created, add breakpoint marks. We don't do it upfront to avoid wasteful work
        connect(doc, &KTextEditor::Document::viewCreated, this, [this, doc] {
            if (!doc->url().isValid()) {
                return;
            }
            const auto fileBreakpoints = m_breakpointModel->getFileBreakpoints(doc->url());
            if (fileBreakpoints.empty()) {
                return;
            }

            const int lines = doc->lines();
            disconnect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints);
            for (auto i = 0; i < lines; i++) {
                auto it = std::find_if(fileBreakpoints.begin(), fileBreakpoints.end(), [i](const FileBreakpoint &b) {
                    return b.line() - 1 == i;
                });
                if (it != fileBreakpoints.end()) {
                    doc->setMark(i, KTextEditor::Document::MarkTypes::BreakpointActive);
                }
            }
            connect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints, Qt::UniqueConnection);
        });
    }
}

void BreakpointView::onRemoveBreakpointRequested(const QUrl &url, int line)
{
    auto existing = m_breakpointModel->sourceBreakpointsForPath(url);
    auto existingIt = std::find_if(existing.begin(), existing.end(), [line](const dap::SourceBreakpoint &n) {
        return n.line == line;
    });
    if (existingIt != existing.end()) {
        setBreakpoint(url, dap::SourceBreakpoint(line), {});
        addOrRemoveDocumentBreakpointMark(url, line, /*add=*/false);
    } else {
        const auto fileBreakpoints = m_breakpointModel->getFileBreakpoints(url);
        auto it = std::find_if(fileBreakpoints.begin(), fileBreakpoints.end(), [line](const FileBreakpoint &n) {
            return n.line() == line;
        });
        // either we don't find the breakpoint or it is disabled
        if (it != fileBreakpoints.end() && !it->isEnabled()) {
            // ignore the return value, this was a disabled breakpoint we don't need to update the backend
            std::ignore = m_breakpointModel->toggleBreakpoint(url, dap::SourceBreakpoint(line), false, {});
        }
    }
}

void BreakpointView::onAddBreakpointRequested(const QUrl &url, const dap::SourceBreakpoint &breakpoint)
{
    auto existing = m_breakpointModel->sourceBreakpointsForPath(url);
    auto it = std::find_if(existing.begin(), existing.end(), [line = breakpoint.line](const dap::SourceBreakpoint &n) {
        return n.line == line;
    });
    if (it == existing.end()) {
        setBreakpoint(url, breakpoint, {});
        addOrRemoveDocumentBreakpointMark(url, breakpoint.line, /*add=*/true);
    } else {
        Q_EMIT m_backend->outputError(i18n("line %1 already has a breakpoint", breakpoint.line));
    }
}

void BreakpointView::onListBreakpointsRequested()
{
    const QString breakpoints = m_breakpointModel->printBreakpoints();
    if (breakpoints.isEmpty()) {
        Q_EMIT m_backend->outputText(i18n("No breakpoints set"));
    } else {
        Q_EMIT m_backend->outputText(QStringLiteral("\n") + breakpoints);
    }
}

void BreakpointView::runToPosition(const QUrl &url, int line)
{
    qCDebug(kateBreakpoint, "run-to-cursor: %ls:%d", qUtf16Printable(url.toString()), line);
    setBreakpoint(url, dap::SourceBreakpoint(line), std::nullopt, /*isOneShot=*/true);
    if (m_backend->canContinue()) {
        m_backend->slotContinue();
    }
}

void BreakpointView::addOrRemoveDocumentBreakpointMark(const QUrl &url, int line, bool add) const
{
    auto app = KTextEditor::Editor::instance()->application();
    if (auto doc = app->findUrl(url)) {
        disconnect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints);
        if (add) {
            doc->addMark(line - 1, KTextEditor::Document::BreakpointActive);
        } else {
            doc->removeMark(line - 1, KTextEditor::Document::BreakpointActive);
        }
        connect(doc, &KTextEditor::Document::markChanged, this, &BreakpointView::updateBreakpoints, Qt::UniqueConnection);
    }
}

void BreakpointView::onContextMenuRequested(QPoint pos)
{
    const auto index = m_treeview->indexAt(pos);
    if (!index.isValid()) {
        return;
    }

    QMenu menu(this);
    buildContextMenu(index, &menu);
    if (menu.isEmpty()) {
        return;
    }

    menu.exec(m_treeview->viewport()->mapToGlobal(pos));
}

void BreakpointView::buildContextMenu(const QModelIndex &index, QMenu *menu)
{
    Q_ASSERT(index.isValid());
    const auto actions = m_breakpointModel->actionsForIndex(index, menu);
    if (actions.isEmpty()) {
        return;
    }

    menu->addActions(actions);
}

void BreakpointView::onAddFunctionBreakpoint()
{
    QInputDialog dlg(this);
    dlg.setWindowTitle(i18n("Add Function Breakpoint"));
    dlg.setLabelText(i18n("Function name:"));
    dlg.setInputMode(QInputDialog::TextInput);
    dlg.resize(400, dlg.height());

    int res = dlg.exec();
    bool suc = res == QDialog::Accepted;
    if (!suc || dlg.textValue().isEmpty()) {
        return;
    }
    QString value = dlg.textValue();
    addFunctionBreakpoint(value);
}

void BreakpointView::addFunctionBreakpoint(const QString &function)
{
    Q_ASSERT(!function.isEmpty());
    if (!m_breakpointModel->addFunctionBreakpoint(function)) {
        return;
    }
    if (m_backend->debuggerRunning()) {
        m_backend->setFunctionBreakpoints(m_breakpointModel->functionBreakpoints());
    }
}

void BreakpointView::onExceptionBreakpointsChanged()
{
    if (m_backend->debuggerRunning()) {
        m_backend->setExceptionBreakpoints(m_breakpointModel->enabledExceptionBreakpoints());
    }
}

std::map<QUrl, QList<dap::SourceBreakpoint>> BreakpointView::allBreakpoints() const
{
    return m_breakpointModel->allBreakpoints();
}

QList<dap::FunctionBreakpoint> BreakpointView::allFunctionBreakpoints() const
{
    return m_breakpointModel->functionBreakpoints();
}

void BreakpointView::onBreakpointEvent(const dap::Breakpoint &bp, BackendInterface::BreakpointEventKind kind)
{
    m_breakpointModel->onBreakpointEvent(bp, kind);
}

void BreakpointView::readSessionConfig(const KConfigGroup &config)
{
    m_breakpointModel->readSessionConfig(config);
}

void BreakpointView::writeSessionConfig(KConfigGroup &config)
{
    m_breakpointModel->writeSessionConfig(config);
}

#include "breakpointview.moc"
