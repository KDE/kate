/*  This file is part of the Kate project.
 *
 *  SPDX-FileCopyrightText: 2013 Dominik Haumann <dhaumann.org>
 *
 *  SPDX-License-Identifier: LGPL-2.0-or-later
 */

#include "kateprojecttreeviewcontextmenu.h"
#include "filehistorywidget.h"
#include "git/gitforgelink.h"
#include "git/gitutils.h"
#include "katefileactions.h"
#include "kateproject.h"
#include "kateprojectinfoviewterminal.h"
#include "kateprojectitem.h"
#include "kateprojectplugin.h"
#include "kateprojectpluginview.h"
#include "kateprojectviewtree.h"
#include <kateapp.h>

#include <KAuthorized>
#include <KIO/OpenFileManagerWindowJob>
#include <KIO/WidgetsAskUserActionHandler>

#include <KLocalizedString>
#include <KPropertiesDialog>
#include <KTerminalLauncherJob>
#include <KTextEditor/Document>
#include <KTextEditor/MainWindow>
#include <KTextEditor/View>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QIcon>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QMimeDatabase>
#include <QMimeType>
#include <QStandardPaths>
#include <QtConcurrentRun>

#include <ktexteditor/application.h>
#include <ktexteditor/editor.h>

static QString getName(QWidget *parent, const QString &title)
{
    QInputDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.setLabelText(i18n("Enter name:"));
    dlg.setInputMode(QInputDialog::TextInput);
    dlg.resize(400, dlg.height());

    int res = dlg.exec();
    bool suc = res == QDialog::Accepted;
    if (!suc || dlg.textValue().isEmpty()) {
        return {};
    }
    return dlg.textValue();
}

static void onDeleteFile(const QModelIndex &index, const QString &path, KateProjectViewTree *parent)
{
    if (!index.isValid())
        return;

    QUrl url = QUrl::fromLocalFile(path);
    QFileInfo fileInfo(path);
    const QPersistentModelIndex idx = index;

    auto handler = new KIO::WidgetsAskUserActionHandler();

    QObject::connect(handler,
                     &KIO::WidgetsAskUserActionHandler::askUserDeleteResult,
                     parent,
                     [idx, path, parent, handler, url, fileInfo](bool allow, const QList<QUrl> &) {
                         if (allow) {
                             if (!idx.isValid())
                                 return;
                             const QList<KTextEditor::Document *> openDocuments = KTextEditor::Editor::instance()->application()->documents();

                             // if is open, close
                             for (auto doc : openDocuments) {
                                 if (fileInfo.isDir()) {
                                     if (url.isParentOf(doc->url())) {
                                         KTextEditor::Editor::instance()->application()->closeDocument(doc);
                                     }
                                 } else {
                                     if (doc->url().adjusted(QUrl::RemoveScheme) == url.adjusted(QUrl::RemoveScheme)) {
                                         KTextEditor::Editor::instance()->application()->closeDocument(doc);
                                         break;
                                     }
                                 }
                             }
                             parent->removePath(idx, path);
                         }
                         if (handler) {
                             handler->deleteLater();
                         }
                     });

    handler->askUserDelete({url}, KIO::AskUserActionInterface::Delete, KIO::AskUserActionInterface::ForceConfirmation, parent);
}

void KateProjectTreeViewContextMenu::exec(const QString &filename, const QModelIndex &index, const QPoint &pos, KateProjectViewTree *parent)
{
    /**
     * Create context menu
     */
    QMenu menu(parent);
    const auto menuDescription = description();

    /**
     * Copy Path, always available, put that to the top
     */
    QAction *copyAction = menuDescription.createAction(QStringLiteral("copy_location"), &menu);
    menu.addAction(copyAction);

    const bool isRootDirectory = !index.isValid();

    QAction *addFile = nullptr;
    QAction *addFolder = nullptr;
    if (isRootDirectory || index.data(KateProjectItem::TypeRole).toInt() == KateProjectItem::Directory) {
        addFile = menuDescription.createAction(QStringLiteral("new_file"), &menu);
        addFolder = menuDescription.createAction(QStringLiteral("new_folder"), &menu);
        menu.addAction(addFile);
        menu.addAction(addFolder);
    }

    // we can ATM only handle file renames
    QAction *rename = nullptr;
    QAction *fileDelete = nullptr;
    if (index.data(KateProjectItem::TypeRole).toInt() == KateProjectItem::File) {
        rename = menuDescription.createAction(QStringLiteral("rename"), &menu);
        menu.addAction(rename);
    }

    // allowing to delete the entire project root seems stupid :)
    if (filename != parent->project()->baseDir()) {
        fileDelete = menuDescription.createAction(QStringLiteral("delete"), &menu);
        menu.addAction(fileDelete);
    }

    /**
     * File Properties Dialog
     */
    auto filePropertiesAction = menuDescription.createAction(QStringLiteral("properties"), &menu);
    menu.addAction(filePropertiesAction);

    QUrl url = QUrl::fromLocalFile(filename);
    menu.addSeparator();
    QMenu *openWithMenu = menuDescription.createMenu(QStringLiteral("open_with"), &menu);
    menu.addMenu(openWithMenu);
    KateFileActions::prepareOpenWithMenu(url, openWithMenu);
    openWithMenu->setEnabled(!openWithMenu->isEmpty());

    /**
     * Open external terminal here
     */
    if (KateProjectInfoViewTerminal::isLoadable() && KAuthorized::authorize(QStringLiteral("shell_access"))) {
        QAction *internalTerminal = menuDescription.createAction(QStringLiteral("open_internal_terminal"), &menu);
        menu.addAction(internalTerminal);
        QObject::connect(internalTerminal, &QAction::triggered, parent, [parent, &filename]() {
            QFileInfo checkFile(filename);
            if (checkFile.isFile()) {
                parent->openTerminal(checkFile.absolutePath());
            } else {
                parent->openTerminal(filename);
            }
        });
    }

    QAction *terminal = nullptr;
    if (KAuthorized::authorize(QStringLiteral("shell_access"))) {
        terminal = menuDescription.createAction(QStringLiteral("open_external_terminal"), &menu);
        menu.addAction(terminal);
    }

    /**
     * Open Containing folder
     */
    auto openContaingFolderAction = menuDescription.createAction(QStringLiteral("open_containing_folder"), &menu);
    menu.addAction(openContaingFolderAction);

    /**
     * Git history
     */
    QAction *fileHistory = nullptr;
    QMenu gitMenu; // must live as long as the maybe filled menu items should live
    if (GitUtils::isGitRepo(QFileInfo(filename).absolutePath())) {
        menu.addSeparator();
        fileHistory = menuDescription.createAction(QStringLiteral("show_git_history"), &menu);
        menu.addAction(fileHistory);
    }

    if (QFileInfo(filename).isFile()) {
        QMenu *hostingMenu = menuDescription.createMenu(QStringLiteral("git_hosting"), &menu);
        menu.addMenu(hostingMenu);
        QAction *detectingAction = hostingMenu->addAction(i18n("Detecting Git hosting service…"));
        detectingAction->setEnabled(false);

        auto *watcher = new QFutureWatcher<std::optional<GitForge::Link>>(hostingMenu);
        QObject::connect(watcher, &QFutureWatcher<std::optional<GitForge::Link>>::finished, hostingMenu, [hostingMenu, watcher]() {
            const auto link = watcher->result();
            watcher->deleteLater();
            hostingMenu->clear();
            if (!link) {
                hostingMenu->menuAction()->setVisible(false);
                return;
            }
            const QString provider = GitForge::providerName(link->provider);
            hostingMenu->addAction(QIcon::fromTheme(QStringLiteral("internet-web-browser")), i18n("Open on %1", provider), hostingMenu, [url = link->url]() {
                QDesktopServices::openUrl(url);
            });
            hostingMenu->addAction(QIcon::fromTheme(QStringLiteral("edit-copy")), i18n("Copy %1 Link", provider), hostingMenu, [url = link->url]() {
                QApplication::clipboard()->setText(url.toString(QUrl::FullyEncoded));
            });
        });
        const auto mappings = GitForge::effectiveHostMappings(parent->project()->plugin()->gitHostMappings(), parent->project()->projectMap());
        watcher->setFuture(QtConcurrent::run([filename, mappings]() {
            return GitForge::linkForFile(filename, mappings);
        }));
    }

    auto externaltoolsplugin = parent->mainWindow()->pluginView(QStringLiteral("externaltoolsplugin"));
    auto view = parent->mainWindow()->activeView();
    auto doc = view ? view->document() : nullptr;
    if (doc && externaltoolsplugin) {
        QAction *a = nullptr;
        QMetaObject::invokeMethod(externaltoolsplugin, "externalToolsForDocumentAction", Q_RETURN_ARG(QAction *, a), doc);
        if (a) {
            a->setParent(&menu);
            KateContextMenu::setActionKey(a, QStringLiteral("external_tools"));
            menu.addAction(a);
        }
    }

    const int itemType = isRootDirectory ? KateProjectItem::Project : index.data(KateProjectItem::TypeRole).toInt();
    Q_EMIT parent->m_pluginView->projectTreeContextMenuAboutToShow(&menu, QFileInfo(filename).absoluteFilePath(), parent->project()->baseDir(), itemType);

    KateContextMenu::Manager::applyHiddenActions(&menu, KateContextMenu::ProjectsMenu);

    /**
     * run menu and handle the triggered action
     */
    if (QAction *const action = menu.exec(pos)) {
        if (action == copyAction) {
            QApplication::clipboard()->setText(filename);
        } else if (terminal && action == terminal) {
            // handle "open terminal here"
            QFileInfo checkFile(filename);
            auto *job = new KTerminalLauncherJob(QString());
            if (checkFile.isFile()) {
                job->setWorkingDirectory(checkFile.absolutePath());
            } else {
                job->setWorkingDirectory(filename);
            }
            job->start();
        } else if (action->parent() == openWithMenu) {
            KateFileActions::showOpenWithMenu(parent, url, action);
        } else if (action == openContaingFolderAction) {
            KIO::highlightInFileManager({url});
        } else if (fileDelete && action == fileDelete) {
            onDeleteFile(index, filename, parent);
        } else if (action == filePropertiesAction) {
            // code copied and adapted from frameworks/kio/src/filewidgets/knewfilemenu.cpp
            KFileItem fileItem(url);
            QDialog *dlg = new KPropertiesDialog(fileItem, parent);
            dlg->setAttribute(Qt::WA_DeleteOnClose);
            dlg->show();
        } else if (rename && action == rename) {
            if (!index.isValid()) {
                return;
            }
            /**
             * hack:
             * We store a reference to project in the item so that
             * after rename we can update file2Item map properly.
             */
            KateProjectItem *item = parent->project()->itemForFile(index.data(Qt::UserRole).toString());
            if (!item) {
                return;
            }
            item->setData(QVariant::fromValue(parent->project()), KateProjectItem::ProjectRole);

            /** start the edit */
            parent->edit(index);
        } else if (action == fileHistory) {
            FileHistory::showFileHistory(index.data(Qt::UserRole).toString());
        } else if (addFile && action == addFile) {
            QString name = getName(parent, i18n("New File"));
            if (!name.isEmpty()) {
                parent->addFile(index, name);
            }
        } else if (addFolder && action == addFolder) {
            QString name = getName(parent, i18n("New Folder"));
            if (!name.isEmpty()) {
                parent->addDirectory(index, name);
            }
        } else {
            // One of the git actions was triggered
        }
    }
}

KateContextMenu::MenuDescription KateProjectTreeViewContextMenu::description()
{
    return {
        .id = KateContextMenu::ProjectsMenu,
        .name = i18n("Projects"),
        .iconName = QStringLiteral("project-open"),
        .entries =
            {
                {QStringLiteral("copy_location"), i18n("Copy Location"), QStringLiteral("edit-copy-path")},
                {QStringLiteral("new_file"), i18n("New File…"), QStringLiteral("document-new")},
                {QStringLiteral("new_folder"), i18n("New Folder…"), QStringLiteral("folder-new")},
                {QStringLiteral("rename"), i18n("&Rename"), QStringLiteral("edit-rename")},
                {QStringLiteral("delete"), i18n("Delete"), QStringLiteral("delete")},
                {QStringLiteral("properties"), i18n("Properties"), QStringLiteral("dialog-object-properties")},
                {QStringLiteral("open_with"), i18n("Open With"), QStringLiteral("system-run")},
                {QStringLiteral("open_internal_terminal"), i18n("Open Internal Terminal Here"), QStringLiteral("terminal")},
                {QStringLiteral("open_external_terminal"), i18n("Open External Terminal Here"), QStringLiteral("utilities-terminal")},
                {QStringLiteral("open_containing_folder"), i18n("&Open Containing Folder"), QStringLiteral("document-open-folder")},
                {QStringLiteral("show_git_history"), i18n("Show Git History"), QStringLiteral("view-history")},
                {QStringLiteral("git_hosting"), i18n("Git Hosting"), QStringLiteral("vcs-branch")},
                {QStringLiteral("external_tools"), i18n("External Tools"), QStringLiteral("system-run")},
            },
    };
}
