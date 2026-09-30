/*
    SPDX-FileCopyrightText: 2026 Patrizio Bekerle <patrizio@bekerle.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/
#include "kateapp.h"
#include "katecontextmenu.h"
#include "katemainwindow.h"
#include "kateviewmanager.h"

#include <KActionCollection>
#include <KConfigGroup>
#include <KLocalizedString>
#include <KSharedConfig>
#include <KTextEditor/View>
#include <KXMLGUIClient>
#include <KXMLGUIFactory>

#include <QAction>
#include <QCommandLineParser>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

#include <memory>

static QDialog *findConfigDialog()
{
    const auto tops = qApp->topLevelWidgets();
    for (QWidget *w : tops) {
        auto *dlg = qobject_cast<QDialog *>(w);
        if (!dlg || !dlg->isVisible() || QByteArray("KateConfigDialog") != dlg->metaObject()->className()) {
            continue;
        }
        return dlg;
    }
    return nullptr;
}

// keys of all entries of the menu, separators are empty
static QStringList menuKeys(const QMenu *menu)
{
    QStringList keys;
    for (auto *action : menu->actions()) {
        keys.push_back(KateContextMenu::actionKey(action));
    }
    return keys;
}

struct ShownMenu {
    // the entries while the menu was shown
    QStringList keys;
    // whether the menu got its original entries back once hidden
    bool restored = false;
};

// open the real context menu of the view like a right click does, KTextEditor disconnects all aboutToHide receivers of it
static ShownMenu showEditorContextMenu(KTextEditor::View *view)
{
    // fetch the menu each time, applying settings can rebuild the XMLGUI containers,
    // any client defining it may have created it
    auto *menu = qobject_cast<QMenu *>(view->factory()->container(QStringLiteral("ktexteditor_popup"), nullptr));
    auto *editor = view->focusProxy();
    if (!menu || !editor) {
        return {};
    }
    const auto originalActions = menu->actions();

    const QPoint pos = editor->rect().center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, editor->mapToGlobal(pos));
    QApplication::sendEvent(editor, &event);
    if (!QTest::qWaitFor([menu] {
            return menu->isVisible();
        })) {
        return {};
    }

    ShownMenu shown{.keys = menuKeys(menu)};
    menu->hide();
    shown.restored = menu->actions() == originalActions;
    // let KTextEditor's queued popup cleanup finish before a settings change rebuilds the menus
    QCoreApplication::sendPostedEvents();
    return shown;
}

static QTreeWidgetItem *contextMenuEntry(QTreeWidget *tree, const QString &menuId, const QString &key)
{
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto *menuItem = tree->topLevelItem(i);
        if (menuItem->data(0, Qt::UserRole).toString() != menuId) {
            continue;
        }
        for (int j = 0; j < menuItem->childCount(); ++j) {
            if (menuItem->child(j)->data(0, Qt::UserRole).toString() == key) {
                return menuItem->child(j);
            }
        }
    }
    return nullptr;
}

// open the settings dialog, set the entries of the menu on the Context Menus page to wanted and press Ok,
// returns the states the entries had, empty if the dialog or an entry wasn't found
static QList<Qt::CheckState> configureContextMenuEntries(KateMainWindow *mainWindow, const QString &menuId, const QStringList &keys, Qt::CheckState wanted)
{
    auto states = std::make_shared<QList<Qt::CheckState>>();
    // the dialog is modal, this runs before trigger() returns
    QMetaObject::invokeMethod(
        qApp,
        [states, menuId, keys, wanted] {
            auto *dialog = findConfigDialog();
            if (!dialog) {
                return;
            }
            auto *tree = dialog->findChild<QTreeWidget *>(QStringLiteral("contextMenuEntries"));
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QList<QTreeWidgetItem *> entries;
            for (const auto &key : keys) {
                entries.push_back(tree ? contextMenuEntry(tree, menuId, key) : nullptr);
            }
            if (!buttons || entries.contains(nullptr)) {
                dialog->reject();
                return;
            }
            for (auto *entry : std::as_const(entries)) {
                states->push_back(entry->checkState(0));
                entry->setCheckState(0, wanted);
            }
            QTest::mouseClick(buttons->button(QDialogButtonBox::Ok), Qt::LeftButton);
        },
        Qt::QueuedConnection);
    mainWindow->actionCollection()->action(QStringLiteral("options_configure"))->trigger();
    return *states;
}

// stands in for a plugin with entries in the editor context menu
class ContextMenuTestPlugin : public KXMLGUIClient
{
public:
    ContextMenuTestPlugin()
    {
        setComponentName(QStringLiteral("contextmenutestplugin"), QStringLiteral("Context Menu Test Plugin"));
        actionCollection()->addAction(QStringLiteral("plugin_action"), new QAction(QStringLiteral("Plugin Action"), actionCollection()));
        setXML(
            QStringLiteral("<!DOCTYPE gui SYSTEM \"kpartgui.dtd\"><gui name=\"contextmenutestplugin\" version=\"1\">"
                           "<Menu name=\"ktexteditor_popup\" noMerge=\"1\"><Action name=\"plugin_action\"/></Menu></gui>"));
    }
};

class ContextMenuConfigTest : public QObject
{
    Q_OBJECT
public:
    ContextMenuConfigTest();

private Q_SLOTS:
    void test_contextMenuConfiguration();
    void test_contextMenuMoveToEnd();

private:
    std::unique_ptr<QTemporaryDir> m_tempdir;
    std::unique_ptr<KateApp> app;
};

ContextMenuConfigTest::ContextMenuConfigTest()
{
    // ensure we are in test mode, for the part, too
    QStandardPaths::setTestModeEnabled(true);

    // ensure ui file can be found and the translation domain is set to avoid warnings
    qApp->setApplicationName(QStringLiteral("kate"));
    KLocalizedString::setApplicationDomain(QByteArrayLiteral("kate"));

    m_tempdir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_tempdir->isValid());

    // ensure we use some dummy config
    KConfig::setMainConfigName(m_tempdir->path() + QStringLiteral("/testconfigfilerc"));

    static QCommandLineParser parser;
    app = std::make_unique<KateApp>(parser, KateApp::ApplicationKate, m_tempdir->path());
}

void ContextMenuConfigTest::test_contextMenuConfiguration()
{
    using KateContextMenu::EditorMenu;
    using States = QList<Qt::CheckState>;

    KConfigGroup config(KSharedConfig::openConfig(), QStringLiteral("Context Menu"));
    config.deleteGroup();
    const auto cleanup = qScopeGuard([config]() mutable {
        config.deleteGroup();
    });

    app->sessionManager()->sessionNew();
    auto *mainWindow = app->activeKateMainWindow();

    // like plugins with entries in the editor context menu, e.g. the project plugin, add the menu before any view exists
    ContextMenuTestPlugin plugin;
    mainWindow->guiFactory()->addClient(&plugin);
    const auto removePlugin = qScopeGuard([mainWindow, &plugin] {
        mainWindow->guiFactory()->removeClient(&plugin);
    });

    mainWindow->viewManager()->slotDocumentNew();
    auto *view = mainWindow->viewManager()->activeView();
    QVERIFY(view);
    auto *copy = view->actionCollection()->action(QStringLiteral("edit_copy"));
    QVERIFY(copy);
    const auto shortcuts = copy->shortcuts();

    // an entry of a plugin that isn't loaded keeps its setting
    auto *manager = KateApp::self()->contextMenuManager();
    manager->setHiddenActions(EditorMenu, {QStringLiteral("unloaded_plugin_action")});

    // the entries are named on the actions or, for XMLGUI sub menus, on the menus
    const QStringList keys{QStringLiteral("edit_copy"), QStringLiteral("speech"), QStringLiteral("plugin_action")};
    // whether each of the keys is in the shown editor context menu, empty if the menu wasn't restored
    const auto inEditorMenu = [view, keys] {
        const auto menu = showEditorContextMenu(view);
        QList<bool> result;
        for (const auto &key : keys) {
            result.push_back(menu.keys.contains(key));
        }
        return menu.restored ? result : QList<bool>();
    };

    QCOMPARE(inEditorMenu(), QList<bool>({true, true, true}));

    // hide the entries
    QCOMPARE(configureContextMenuEntries(mainWindow, EditorMenu, keys, Qt::Unchecked), States({Qt::Checked, Qt::Checked, Qt::Checked}));
    QCOMPARE(inEditorMenu(), QList<bool>({false, false, false}));

    // hidden entries stay usable via the main menu and shortcuts
    QVERIFY(copy->isVisible());
    QVERIFY(copy->isEnabled());
    QCOMPARE(copy->shortcuts(), shortcuts);

    // the dialog shows the saved state, show the entries again
    QCOMPARE(configureContextMenuEntries(mainWindow, EditorMenu, keys, Qt::Checked), States({Qt::Unchecked, Qt::Unchecked, Qt::Unchecked}));
    QCOMPARE(inEditorMenu(), QList<bool>({true, true, true}));
    QCOMPARE(manager->hiddenActions(EditorMenu), QStringList({QStringLiteral("unloaded_plugin_action")}));
}

void ContextMenuConfigTest::test_contextMenuMoveToEnd()
{
    KConfigGroup config(KSharedConfig::openConfig(), QStringLiteral("Context Menu"));
    config.deleteGroup();
    const auto cleanup = qScopeGuard([config]() mutable {
        config.deleteGroup();
    });

    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();
    auto *view = app->activeKateMainWindow()->viewManager()->activeView();
    QVERIFY(view);
    KateApp::self()->contextMenuManager()->setHiddenActions(KateContextMenu::EditorMenu, {QStringLiteral("edit_copy")});

    // like the project plugin does for Git Hosting, after the hidden entries got removed
    const auto connection = connect(view, &KTextEditor::View::contextMenuAboutToShow, this, [](KTextEditor::View *, QMenu *menu) {
        KateContextMenu::moveActionsToEnd(menu, {QStringLiteral("edit_cut"), QStringLiteral("edit_copy")});
    });
    const auto disconnect = qScopeGuard([connection] {
        QObject::disconnect(connection);
    });

    const auto menu = showEditorContextMenu(view);
    QVERIFY(menu.restored);
    QCOMPARE(menu.keys.mid(menu.keys.size() - 2), QStringList({QString(), QStringLiteral("edit_cut")}));
    QVERIFY(!menu.keys.contains(QStringLiteral("edit_copy")));
}

QTEST_MAIN(ContextMenuConfigTest)

#include "context_menu_config_test.moc"
