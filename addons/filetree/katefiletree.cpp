/* This file is part of the KDE project
   SPDX-FileCopyrightText: 2010 Thomas Fjellstrom <thomas@fjellstrom.ca>
   SPDX-FileCopyrightText: 2014 Joseph Wenninger <jowenn@kde.org>

   SPDX-License-Identifier: LGPL-2.0-or-later
*/

// BEGIN Includes
#include "katefiletree.h"

#include "filehistorywidget.h"
#include "katefileactions.h"
#include "katefiletreemodel.h"
#include "katefiletreeproxymodel.h"
#include "ktexteditor_utils.h"

#include <KTextEditor/Document>
#include <ktexteditor/application.h>
#include <ktexteditor/editor.h>

#include <KIO/CopyJob>
#include <KIO/DeleteJob>
#include <KIO/OpenFileManagerWindowJob>
#include <KLocalizedString>
#include <KMessageBox>
#include <KStandardAction>
#include <KTextEditor/MainWindow>
#include <KXmlGuiWindow>

#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QFileDialog>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMimeDatabase>
#include <QStyledItemDelegate>
// END Includes

namespace
{
KTextEditor::Document *docFromIndex(const QModelIndex &index)
{
    return index.data(KateFileTreeModel::DocumentRole).value<KTextEditor::Document *>();
}

QList<KTextEditor::Document *> docTreeFromIndex(const QModelIndex &index)
{
    return index.data(KateFileTreeModel::DocumentTreeRole).value<QList<KTextEditor::Document *>>();
}

bool closeDocs(const QList<KTextEditor::Document *> &docs)
{
    return KTextEditor::Editor::instance()->application()->closeDocuments(docs);
}

class CloseIconStyleDelegate : public QStyledItemDelegate
{
public:
    explicit CloseIconStyleDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
    {
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);

        if (!m_showCloseBtn) {
            return;
        }

        if (index.column() == 1 && option.state & QStyle::State_Enabled && option.state & QStyle::State_MouseOver) {
            const QIcon icon = QIcon::fromTheme(QStringLiteral("tab-close"));
            const int w = option.decorationSize.width();
            QRect textRect = option.widget->style()->subElementRect(QStyle::SE_ItemViewItemText, &option, option.widget);
            QRect iconRect(textRect.right() - w, textRect.top(), w, textRect.height());
            icon.paint(painter, iconRect, Qt::AlignRight | Qt::AlignVCenter);
        }
    }

    void setShowCloseButton(bool s)
    {
        m_showCloseBtn = s;
    }

private:
    bool m_showCloseBtn = false;
};
} // namespace

// BEGIN KateFileTree

KateFileTree::KateFileTree(KTextEditor::MainWindow *mainWindow, QWidget *parent)
    : QTreeView(parent)
    , m_mainWindow(mainWindow)
{
    setIndentation(12);
    setAllColumnsShowFocus(true);
    setFocusPolicy(Qt::NoFocus);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    // for hover close button
    viewport()->setAttribute(Qt::WA_Hover);

    // DND
    setDefaultDropAction(Qt::MoveAction);
    setDragDropMode(QAbstractItemView::InternalMove);
    setDragDropOverwriteMode(false);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragEnabled(true);
    setUniformRowHeights(true);

    setItemDelegate(new CloseIconStyleDelegate(this));

    // handle activated (e.g. for pressing enter) + clicked (to avoid to need to do double-click e.g. on Windows)
    connect(this, &KateFileTree::activated, this, &KateFileTree::mouseClicked);
    connect(this, &KateFileTree::clicked, this, &KateFileTree::mouseClicked);

    QPalette p = palette();
    p.setColor(QPalette::Inactive, QPalette::Highlight, p.color(QPalette::Active, QPalette::Highlight));
    p.setColor(QPalette::Inactive, QPalette::HighlightedText, p.color(QPalette::Active, QPalette::HighlightedText));
    setPalette(p);
}

KateFileTree::~KateFileTree() = default;

void KateFileTree::setModel(QAbstractItemModel *model)
{
    m_proxyModel = static_cast<KateFileTreeProxyModel *>(model);
    Q_ASSERT(m_proxyModel); // we don't really work with anything else
    QTreeView::setModel(model);
    m_sourceModel = static_cast<KateFileTreeModel *>(m_proxyModel->sourceModel());

    header()->hide();
    header()->setStretchLastSection(false);
    header()->setSectionResizeMode(0, QHeaderView::Stretch);

    const int minSize = m_hasCloseButton ? 16 : 1;
    header()->setMinimumSectionSize(minSize);
    header()->setSectionResizeMode(1, QHeaderView::Fixed);
    header()->resizeSection(1, minSize);

    // proxy never emits rowsMoved
    connect(m_proxyModel->sourceModel(), &QAbstractItemModel::rowsMoved, this, &KateFileTree::onRowsMoved);
}

void KateFileTree::onRowsMoved(const QModelIndex &sourceParent, int sourceStart, int sourceEnd, const QModelIndex &destination, int destRow)
{
    const int count = sourceEnd - sourceStart + 1;
    // Moving down within the same parent: rows land *before* destRow
    const bool movedDown = (sourceParent == destination) && (destRow > sourceEnd);
    const int first = movedDown ? destRow - count : destRow;

    for (int r = first; r < first + count; ++r) {
        const QModelIndex idx = m_proxyModel->mapFromSource(m_sourceModel->index(r, 0, destination));
        if (!idx.isValid() || !isExpanded(idx)) {
            continue;
        }
        // Make every ancestor visible, not just up to the first expanded one
        for (QModelIndex p = idx.parent(); p.isValid(); p = p.parent()) {
            if (!isExpanded(p)) {
                expand(p);
            }
        }
    }
}

void KateFileTree::setShowCloseButton(bool show)
{
    m_hasCloseButton = show;
    static_cast<CloseIconStyleDelegate *>(itemDelegate())->setShowCloseButton(show);

    if (!header()) {
        return;
    }

    const int minSize = show ? 16 : 1;
    header()->setMinimumSectionSize(minSize);
    header()->resizeSection(1, minSize);
    header()->viewport()->update();
}

void KateFileTree::setMiddleClickToClose(bool value)
{
    if (m_middleClickToClose == value) {
        return;
    }

    m_middleClickToClose = value;
    if (value) {
        viewport()->installEventFilter(this);
    } else {
        viewport()->removeEventFilter(this);
    }
}

QAction *KateFileTree::setupOption(QActionGroup *group,
                                   const QIcon &icon,
                                   const QString &text,
                                   const QString &whatsThis,
                                   const Func &slot,
                                   Qt::CheckState checked /* = Qt::Unchecked */)
{
    auto *new_action = new QAction(icon, text, group);
    new_action->setWhatsThis(whatsThis);
    new_action->setActionGroup(group);
    new_action->setCheckable(true);
    new_action->setChecked(checked == Qt::Checked);
    connect(new_action, &QAction::triggered, this, slot);
    return new_action;
}

void KateFileTree::slotListMode()
{
    Q_EMIT viewModeChanged(true);
}

void KateFileTree::slotTreeMode()
{
    Q_EMIT viewModeChanged(false);
}

void KateFileTree::slotSortName()
{
    Q_EMIT sortRoleChanged(Qt::DisplayRole);
}

void KateFileTree::slotSortPath()
{
    Q_EMIT sortRoleChanged(KateFileTreeModel::PathRole);
}

void KateFileTree::slotSortOpeningOrder()
{
    Q_EMIT sortRoleChanged(KateFileTreeModel::OpeningOrderRole);
}

void KateFileTree::slotCurrentChanged(const QModelIndex &current, const QModelIndex &previous)
{
    Q_UNUSED(previous);
    if (!current.isValid()) {
        return;
    }

    KTextEditor::Document *doc = m_proxyModel->docFromIndex(current);
    if (doc) {
        m_previouslySelected = current;
    }
}

void KateFileTree::closeClicked(const QModelIndex &index)
{
    if (m_proxyModel->isDir(index)) {
        const QList<KTextEditor::Document *> list = m_proxyModel->docTreeFromIndex(index);
        closeDocs(list);
        return;
    } else if (m_proxyModel->isWidgetDir(index)) {
        const auto idx = index.siblingAtColumn(0);
        const auto count = m_proxyModel->rowCount(idx);
        QWidgetList widgets;
        widgets.reserve(count);
        for (int i = 0; i < count; ++i) {
            widgets << m_proxyModel->index(i, 0, idx).data(KateFileTreeModel::WidgetRole).value<QWidget *>();
        }

        for (QWidget *w : std::as_const(widgets)) {
            m_mainWindow->removeWidget(w);
        }
    }

    if (auto *doc = m_proxyModel->docFromIndex(index)) {
        closeDocs({doc});
    } else if (auto *w = index.data(KateFileTreeModel::WidgetRole).value<QWidget *>()) {
        m_mainWindow->removeWidget(w);
    }
}

void KateFileTree::mouseClicked(const QModelIndex &index)
{
    if (m_hasCloseButton && index.column() == 1) {
        closeClicked(index);
        return;
    }

    if (auto *doc = m_proxyModel->docFromIndex(index)) {
        m_mainWindow->activateView(doc);
    } else if (auto *w = index.data(KateFileTreeModel::WidgetRole).value<QWidget *>()) {
        m_mainWindow->activateWidget(w);
    }
}

KateContextMenu::MenuDescription KateFileTree::contextMenuDescription()
{
    return {
        .id = KateContextMenu::DocumentsMenu,
        .name = i18n("Documents"),
        .iconName = QStringLiteral("folder-documents-symbolic"),
        .entries =
            {
                {QStringLiteral("open_with"), i18nc("@action:inmenu", "Open With"), QStringLiteral("system-run")},
                {QStringLiteral("open"), i18n("Open..."), {}},
                {QStringLiteral("copy_location"), i18nc("@action:inmenu", "Copy Location"), QStringLiteral("edit-copy-path")},
                {QStringLiteral("rename"), i18nc("@action:inmenu", "Rename..."), QStringLiteral("edit-rename")},
                {QStringLiteral("delete"), i18nc("@action:inmenu", "Delete"), QStringLiteral("edit-delete")},
                {QStringLiteral("reload"), i18nc("@action:inmenu", "Reloa&d"), QStringLiteral("view-refresh")},
                {QStringLiteral("show_git_history"), i18n("Show Git History"), QStringLiteral("view-history")},
                {QStringLiteral("pin_document"), i18n("Pin/Unpin Document"), QStringLiteral("pin")},
                {QStringLiteral("external_tools"), i18n("External Tools"), QStringLiteral("system-run")},
                {QStringLiteral("open_containing_folder"), i18nc("@action:inmenu", "Open Containing Folder"), QStringLiteral("document-open-folder")},
                {QStringLiteral("close"), i18nc("@action:inmenu", "Close"), QStringLiteral("document-close")},
                {QStringLiteral("close_other"), i18nc("@action:inmenu", "Close Other"), QStringLiteral("document-close")},
                {QStringLiteral("print"), i18n("Print"), QStringLiteral("document-print")},
                {QStringLiteral("print_preview"), i18n("Print Preview"), QStringLiteral("document-print-preview")},
                {QStringLiteral("expand_recursively"), i18nc("@action:inmenu", "Expand Recursively"), QStringLiteral("view-list-tree")},
                {QStringLiteral("collapse_recursively"), i18nc("@action:inmenu", "Collapse Recursively"), QStringLiteral("view-list-tree")},
                {QStringLiteral("view_mode"), i18nc("@action:inmenu", "View Mode"), {}},
                {QStringLiteral("sort_by"), i18nc("@action:inmenu", "Sort By"), QStringLiteral("view-sort")},
                {QStringLiteral("clear_history"), i18nc("@action:inmenu", "Clear History"), QStringLiteral("edit-clear-history")},
            },
    };
}

void KateFileTree::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    buildContextMenu(indexAt(event->pos()), menu);
    KateContextMenu::Manager::applyHiddenActions(&menu, KateContextMenu::DocumentsMenu);
    menu.exec(viewport()->mapToGlobal(event->pos()));

    if (m_previouslySelected.isValid()) {
        selectionModel()->setCurrentIndex(m_previouslySelected, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }

    event->accept();
}

void KateFileTree::buildContextMenu(const QModelIndex &index, QMenu &menu)
{
    m_indexContextMenu = index;
    if (m_indexContextMenu.isValid()) {
        selectionModel()->setCurrentIndex(m_indexContextMenu, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }

    KTextEditor::Document *doc = docFromIndex(m_indexContextMenu);

    bool isDir = m_proxyModel->isDir(m_indexContextMenu);
    bool isWidgetDir = m_proxyModel->isWidgetDir(m_indexContextMenu);
    bool isWidget = m_indexContextMenu.data(KateFileTreeModel::WidgetRole).value<QWidget *>() != nullptr;

    const auto description = contextMenuDescription();
    const auto addAction = [this, &description, &menu](const QString &key, Func slot, const QString &whatsThis) {
        QAction *action = description.createAction(key, &menu);
        connect(action, &QAction::triggered, this, slot);
        action->setWhatsThis(whatsThis);
        return action;
    };

    // File open action
    // shown only if the current index is a directory or a doc
    // opens the file dialog in the parent directory of the doc or the selected dir
    QAction *fileOpen = nullptr;
    if (isDir || doc) {
        fileOpen = description.createAction(QStringLiteral("open"), &menu);
        auto path = m_indexContextMenu.data(KateFileTreeModel::PathRole).value<QString>();
        connect(fileOpen, &QAction::triggered, this, [this, path, isDir, doc] {
            const auto startUrl = isDir ? QUrl::fromLocalFile(QDir(path).absolutePath()) : doc->url();
            const QList<QUrl> urls = QFileDialog::getOpenFileUrls(m_mainWindow->window(), i18n("Open File"), startUrl);
            for (const auto &url : urls) {
                m_mainWindow->openUrl(url);
            }
        });
    }

    auto filelistReloadDocument = addAction(QStringLiteral("reload"), &KateFileTree::slotDocumentReload, i18n("Reload selected document(s) from disk."));
    auto filelistCloseDocument = addAction(QStringLiteral("close"), &KateFileTree::slotDocumentClose, i18n("Close the current document."));
    auto filelistExpandRecursive =
        addAction(QStringLiteral("expand_recursively"), &KateFileTree::slotExpandRecursive, i18n("Expand the file list sub tree recursively."));
    auto filelistCollapseRecursive =
        addAction(QStringLiteral("collapse_recursively"), &KateFileTree::slotCollapseRecursive, i18n("Collapse the file list sub tree recursively."));
    auto filelistCloseOtherDocument =
        addAction(QStringLiteral("close_other"), &KateFileTree::slotDocumentCloseOther, i18n("Close other documents in this folder."));
    auto filelistOpenContainingFolder =
        addAction(QStringLiteral("open_containing_folder"), &KateFileTree::slotOpenContainingFolder, i18n("Open the folder this file is located in."));
    auto filelistCopyFilename = addAction(QStringLiteral("copy_location"), &KateFileTree::slotCopyFilename, i18n("Copy path and filename to the clipboard."));
    auto filelistRenameFile = addAction(QStringLiteral("rename"), &KateFileTree::slotRenameFile, i18n("Rename the selected file."));
    auto filelistDeleteDocument = addAction(QStringLiteral("delete"), &KateFileTree::slotDocumentDelete, i18n("Close and delete selected file from storage."));

    // the standard actions keep their own text and icon
    auto filelistPrintDocument = KateContextMenu::setActionKey(KStandardAction::print(this, &KateFileTree::slotPrintDocument, &menu), QStringLiteral("print"));
    filelistPrintDocument->setWhatsThis(i18n("Print selected document."));

    auto filelistPrintDocumentPreview =
        KateContextMenu::setActionKey(KStandardAction::printPreview(this, &KateFileTree::slotPrintDocumentPreview, &menu), QStringLiteral("print_preview"));
    filelistPrintDocumentPreview->setWhatsThis(i18n("Show print preview of current document"));

    // setup context menu action groups

    auto *modeGroup = new QActionGroup(&menu);

    auto treeModeAction = setupOption(modeGroup,
                                      QIcon::fromTheme(QStringLiteral("view-list-tree")),
                                      i18nc("@action:inmenu", "Tree Mode"),
                                      i18n("Set view style to Tree Mode"),
                                      &KateFileTree::slotTreeMode,
                                      Qt::Checked);

    auto listModeAction = setupOption(modeGroup,
                                      QIcon::fromTheme(QStringLiteral("view-list-text")),
                                      i18nc("@action:inmenu", "List Mode"),
                                      i18n("Set view style to List Mode"),
                                      &KateFileTree::slotListMode);

    auto *sortGroup = new QActionGroup(&menu);

    auto sortByFile = setupOption(sortGroup,
                                  QIcon(),
                                  i18nc("@action:inmenu sorting option", "Document Name"),
                                  i18n("Sort by Document Name"),
                                  &KateFileTree::slotSortName,
                                  Qt::Checked);

    auto sortByPath =
        setupOption(sortGroup, QIcon(), i18nc("@action:inmenu sorting option", "Document Path"), i18n("Sort by Document Path"), &KateFileTree::slotSortPath);

    auto sortByOpeningOrder = setupOption(sortGroup,
                                          QIcon(),
                                          i18nc("@action:inmenu sorting option", "Opening Order"),
                                          i18n("Sort by Opening Order"),
                                          &KateFileTree::slotSortOpeningOrder);

    auto customSorting = new QAction(QIcon(), i18n("Custom Sorting"), sortGroup);
    customSorting->setCheckable(true);
    customSorting->setActionGroup(sortGroup);
    connect(customSorting, &QAction::triggered, this, [this] {
        Q_EMIT sortRoleChanged(CustomSorting);
    });

    const bool listMode = m_sourceModel->listMode();
    treeModeAction->setChecked(!listMode);
    listModeAction->setChecked(listMode);

    const int sortRole = m_proxyModel->sortRole();
    sortByFile->setChecked(sortRole == Qt::DisplayRole);
    sortByPath->setChecked(sortRole == KateFileTreeModel::PathRole);
    sortByOpeningOrder->setChecked(sortRole == KateFileTreeModel::OpeningOrderRole);
    customSorting->setChecked(sortRole == CustomSorting);

    auto resetHistory = addAction(QStringLiteral("clear_history"), &KateFileTree::slotResetHistory, i18n("Clear edit/view history."));

    if (doc) {
        if (doc->url().isValid()) {
            QMenu *openWithMenu = description.createMenu(QStringLiteral("open_with"), &menu);
            menu.addMenu(openWithMenu);
            connect(openWithMenu, &QMenu::aboutToShow, this, [this, openWithMenu]() {
                slotFixOpenWithMenu(openWithMenu);
            });
            connect(openWithMenu, &QMenu::triggered, this, &KateFileTree::slotOpenWithMenuAction);

            menu.addAction(fileOpen);

            menu.addSeparator();
            menu.addAction(filelistCopyFilename);
            menu.addAction(filelistRenameFile);
            menu.addAction(filelistDeleteDocument);
            menu.addAction(filelistReloadDocument);

            if (doc->url().isLocalFile()) {
                {
                    auto a = description.createAction(QStringLiteral("show_git_history"), &menu);
                    menu.addAction(a);
                    connect(a, &QAction::triggered, this, [doc] {
                        auto url = doc->url();
                        if (url.isValid() && url.isLocalFile()) {
                            FileHistory::showFileHistory(url.toLocalFile());
                        }
                    });
                }

                QAction *pinAction = description.createAction(QStringLiteral("pin_document"), &menu);
                if (Utils::isDocumentPinned(doc)) {
                    pinAction->setIcon(QIcon::fromTheme(QStringLiteral("window-unpin")));
                    pinAction->setText(i18n("Unpin Document"));
                } else {
                    pinAction->setText(i18n("Pin Document"));
                }
                menu.addAction(pinAction);
                connect(pinAction, &QAction::triggered, this, [doc] {
                    Utils::togglePinDocument(doc);
                });

                auto externaltoolsplugin = m_mainWindow->pluginView(QStringLiteral("externaltoolsplugin"));
                if (externaltoolsplugin) {
                    QAction *a = nullptr;
                    QMetaObject::invokeMethod(externaltoolsplugin, "externalToolsForDocumentAction", Q_RETURN_ARG(QAction *, a), doc);
                    if (a) {
                        a->setParent(&menu);
                        KateContextMenu::setActionKey(a, QStringLiteral("external_tools"));
                        menu.addAction(a);
                    }
                }
            }

            menu.addSeparator();
            menu.addAction(filelistOpenContainingFolder);

            menu.addSeparator();
            menu.addAction(filelistCloseDocument);
            menu.addAction(filelistCloseOtherDocument);

            menu.addSeparator();
            menu.addAction(filelistPrintDocument);
            menu.addAction(filelistPrintDocumentPreview);
        } else {
            // untitled documents
            menu.addAction(filelistCloseDocument);

            menu.addSeparator();
        }
    } else if (isDir || isWidgetDir || isWidget) {
        if (isDir) {
            menu.addAction(fileOpen);
            menu.addAction(filelistReloadDocument);
        }

        menu.addSeparator();
        menu.addAction(filelistCloseDocument);

        menu.addSeparator();
        menu.addAction(filelistExpandRecursive);
        menu.addAction(filelistCollapseRecursive);
    }

    menu.addSeparator();
    QMenu *view_menu = description.createMenu(QStringLiteral("view_mode"), &menu);
    menu.addMenu(view_menu);
    view_menu->addAction(treeModeAction);
    view_menu->addAction(listModeAction);

    QMenu *sort_menu = description.createMenu(QStringLiteral("sort_by"), &menu);
    menu.addMenu(sort_menu);
    sort_menu->addAction(sortByFile);
    sort_menu->addAction(sortByPath);
    sort_menu->addAction(sortByOpeningOrder);
    sort_menu->addAction(customSorting);

    filelistCloseDocument->setEnabled(m_indexContextMenu.isValid());

    if (m_sourceModel->shadingEnabled()) {
        menu.addAction(resetHistory);
    }
}

bool KateFileTree::eventFilter(QObject *o, QEvent *e)
{
    if (m_middleClickToClose && o == viewport() && e->type() == QEvent::MouseButtonRelease) {
        auto me = static_cast<QMouseEvent *>(e);
        if (me->button() == Qt::MiddleButton && me->modifiers() == Qt::NoModifier) {
            closeClicked(indexAt(me->pos()));
            return true;
        }
    }

    return QAbstractItemView::eventFilter(o, e);
}

void KateFileTree::slotFixOpenWithMenu(QMenu *menu)
{
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);
    if (!doc) {
        return;
    }

    KateFileActions::prepareOpenWithMenu(doc->url(), menu);
}

void KateFileTree::slotOpenWithMenuAction(QAction *a)
{
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);
    if (!doc) {
        return;
    }

    KateFileActions::showOpenWithMenu(m_mainWindow->window(), doc->url(), a);
}

void KateFileTree::slotDocumentClose()
{
    m_previouslySelected = QModelIndex();
    if (!m_indexContextMenu.isValid()) {
        return;
    }
    const auto closeColumnIndex = m_indexContextMenu.sibling(m_indexContextMenu.row(), 1);
    closeClicked(closeColumnIndex);
}

void KateFileTree::addChildrenTolist(const QModelIndex &index, QList<QPersistentModelIndex> *worklist)
{
    const int count = m_proxyModel->rowCount(index);
    worklist->reserve(worklist->size() + count);
    for (int i = 0; i < count; ++i) {
        worklist->append(m_proxyModel->index(i, 0, index));
    }
}

void KateFileTree::slotExpandRecursive()
{
    if (!m_indexContextMenu.isValid()) {
        return;
    }

    // Work list for DFS walk over sub tree
    QList<QPersistentModelIndex> worklist = {m_indexContextMenu};

    while (!worklist.isEmpty()) {
        QPersistentModelIndex index = worklist.takeLast();

        // Expand current item
        expand(index);

        // Append all children of current item
        addChildrenTolist(index, &worklist);
    }
}

void KateFileTree::slotCollapseRecursive()
{
    if (!m_indexContextMenu.isValid()) {
        return;
    }

    // Work list for DFS walk over sub tree
    QList<QPersistentModelIndex> worklist = {m_indexContextMenu};

    while (!worklist.isEmpty()) {
        QPersistentModelIndex index = worklist.takeLast();

        // Expand current item
        collapse(index);

        // Prepend all children of current item
        addChildrenTolist(index, &worklist);
    }
}

void KateFileTree::slotDocumentCloseOther()
{
    QList<KTextEditor::Document *> closingDocuments;
    if (m_indexContextMenu.parent().isValid()) {
        closingDocuments = m_proxyModel->docTreeFromIndex(m_indexContextMenu.parent());
    } else {
        closingDocuments = KTextEditor::Editor::instance()->application()->documents();
    }
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);
    closingDocuments.removeOne(doc);
    closeDocs(closingDocuments);
}

void KateFileTree::slotDocumentReload()
{
    const QList<KTextEditor::Document *> docs = docTreeFromIndex(m_indexContextMenu);
    for (auto *doc : docs) {
        doc->documentReload();
    }
}

void KateFileTree::slotOpenContainingFolder()
{
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);

    if (!doc) {
        return;
    }

    KateFileActions::openContainingFolder(doc);
}

void KateFileTree::slotCopyFilename()
{
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);

    if (!doc) {
        return;
    }

    KateFileActions::copyFilePathToClipboard(doc);
}

void KateFileTree::slotRenameFile()
{
    KateFileActions::renameDocumentFile(this, m_proxyModel->docFromIndex(m_indexContextMenu));
}

void KateFileTree::slotDocumentPrev()
{
    QModelIndex current_index = currentIndex();
    QModelIndex prev;

    // scan up the tree skipping any dir nodes
    while (current_index.isValid()) {
        if (current_index.row() > 0) {
            current_index = m_proxyModel->sibling(current_index.row() - 1, current_index.column(), current_index);
            if (!current_index.isValid()) {
                break;
            }

            if (m_proxyModel->isDir(current_index)) {
                // try and select the last child in this parent
                int children = m_proxyModel->rowCount(current_index);
                current_index = m_proxyModel->index(children - 1, 0, current_index);
                if (m_proxyModel->isDir(current_index)) {
                    // since we're a dir, keep going
                    while (m_proxyModel->isDir(current_index)) {
                        children = m_proxyModel->rowCount(current_index);
                        current_index = m_proxyModel->index(children - 1, 0, current_index);
                    }

                    if (!m_proxyModel->isDir(current_index)) {
                        prev = current_index;
                        break;
                    }

                    continue;
                } else {
                    // we're the previous file, set prev
                    prev = current_index;
                    break;
                }
            } else { // found document item
                prev = current_index;
                break;
            }
        } else {
            // just select the parent, the logic above will handle the rest
            current_index = m_proxyModel->parent(current_index);
            if (!current_index.isValid()) {
                // paste the root node here, try and wrap around

                int children = m_proxyModel->rowCount(current_index);
                QModelIndex last_index = m_proxyModel->index(children - 1, 0, current_index);
                if (!last_index.isValid()) {
                    break;
                }

                if (m_proxyModel->isDir(last_index)) {
                    // last node is a dir, select last child row
                    int last_children = m_proxyModel->rowCount(last_index);
                    prev = m_proxyModel->index(last_children - 1, 0, last_index);
                    // bug here?
                    break;
                } else {
                    // got last file node
                    prev = last_index;
                    break;
                }
            }
        }
    }

    if (prev.isValid()) {
        if (auto *doc = m_proxyModel->docFromIndex(prev)) {
            m_mainWindow->activateView(doc);
        } else if (auto *w = prev.data(KateFileTreeModel::WidgetRole).value<QWidget *>()) {
            m_mainWindow->activateWidget(w);
        }
    }
}

void KateFileTree::slotDocumentNext()
{
    QModelIndex current_index = currentIndex();
    int parent_row_count = m_proxyModel->rowCount(m_proxyModel->parent(current_index));
    QModelIndex next;

    // scan down the tree skipping any dir nodes
    while (current_index.isValid()) {
        if (current_index.row() < parent_row_count - 1) {
            current_index = m_proxyModel->sibling(current_index.row() + 1, current_index.column(), current_index);
            if (!current_index.isValid()) {
                break;
            }

            if (m_proxyModel->isDir(current_index)) {
                // we have a dir node
                while (m_proxyModel->isDir(current_index)) {
                    current_index = m_proxyModel->index(0, 0, current_index);
                }

                parent_row_count = m_proxyModel->rowCount(m_proxyModel->parent(current_index));

                if (!m_proxyModel->isDir(current_index)) {
                    next = current_index;
                    break;
                }
            } else { // found document item
                next = current_index;
                break;
            }
        } else {
            // select the parent's next sibling
            QModelIndex parent_index = m_proxyModel->parent(current_index);
            int grandparent_row_count = m_proxyModel->rowCount(m_proxyModel->parent(parent_index));

            current_index = parent_index;
            parent_row_count = grandparent_row_count;

            // at least if we're not past the last node
            if (!current_index.isValid()) {
                // paste the root node here, try and wrap around
                QModelIndex last_index = m_proxyModel->index(0, 0, QModelIndex());
                if (!last_index.isValid()) {
                    break;
                }

                if (m_proxyModel->isDir(last_index)) {
                    // last node is a dir, select first child row
                    while (m_proxyModel->isDir(last_index)) {
                        if (m_proxyModel->rowCount(last_index)) {
                            // has children, select first
                            last_index = m_proxyModel->index(0, 0, last_index);
                        }
                    }

                    next = last_index;
                    break;
                } else {
                    // got first file node
                    next = last_index;
                    break;
                }
            }
        }
    }

    if (next.isValid()) {
        if (auto *doc = m_proxyModel->docFromIndex(next)) {
            m_mainWindow->activateView(doc);
        } else if (auto *w = next.data(KateFileTreeModel::WidgetRole).value<QWidget *>()) {
            m_mainWindow->activateWidget(w);
        }
    }
}

void KateFileTree::slotPrintDocument()
{
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);

    if (!doc) {
        return;
    }

    doc->print();
}

void KateFileTree::slotPrintDocumentPreview()
{
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);

    if (!doc) {
        return;
    }

    doc->printPreview();
}

void KateFileTree::slotResetHistory()
{
    m_sourceModel->resetHistory();
}

void KateFileTree::slotDocumentDelete()
{
    KTextEditor::Document *doc = m_proxyModel->docFromIndex(m_indexContextMenu);
    KateFileActions::deleteDocumentFile(m_mainWindow->window(), doc);
}

// END KateFileTree

#include "moc_katefiletree.cpp"
