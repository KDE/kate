/*
    SPDX-FileCopyrightText: 2022 Waqar Ahmed <waqar.17a@gmail.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/
#include "kate_view_mgmt_tests.h"
#include "diffwidget.h"
#include "katedocmanager.h"

#include <KLocalizedString>
#include <KSharedConfig>

#include <QClipboard>
#include <QCommandLineParser>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSignalSpy>
#include <QSplitter>
#include <QTemporaryFile>
#include <QTest>
#include <QToolButton>

QTEST_MAIN(KateViewManagementTests)

struct TempConfigChanger {
    Q_DISABLE_COPY_MOVE(TempConfigChanger)

    template<typename T>
    TempConfigChanger(KateApp *a, const char *key, T value)
        : app(a)
        , setingKey(key)
    {
        KSharedConfig::Ptr config = KSharedConfig::openConfig();
        KConfigGroup cgGeneral = KConfigGroup(config, QStringLiteral("General"));
        cgGeneral.writeEntry(setingKey, value);
        app->configurationChanged();
    }

    ~TempConfigChanger()
    {
        reset();
    }

    void reset()
    {
        if (didReset) {
            return;
        }
        // fallback to default
        didReset = true;
        KSharedConfig::Ptr config = KSharedConfig::openConfig();
        KConfigGroup cgGeneral = KConfigGroup(config, QStringLiteral("General"));
        cgGeneral.deleteEntry(setingKey);
        app->configurationChanged();
    }

    KateApp *const app;
    bool didReset = false;
    const char *setingKey;
};

static bool viewspaceContainsView(KateViewSpace *vs, KTextEditor::View *v)
{
    return vs->hasDocument(v->document());
}

static int tabIdxForDoc(QTabBar *t, KTextEditor::Document *d)
{
    Q_ASSERT(t);
    for (int i = 0; i < t->count(); ++i) {
        if (t->tabData(i).value<DocOrWidget>().doc() == d) {
            return i;
        }
    }
    return -1;
}

KateViewManagementTests::KateViewManagementTests(QObject *)
{
    // ensure we are in test mode, for the part, too
    QStandardPaths::setTestModeEnabled(true);

    // ensure ui file can be found and the translation domain is set to avoid warnings
    qApp->setApplicationName(QStringLiteral("kate"));
    KLocalizedString::setApplicationDomain(QByteArrayLiteral("kate"));
}

void KateViewManagementTests::init()
{
    m_tempdir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_tempdir->isValid());

    // ensure we use some dummy config
    KConfig::setMainConfigName(m_tempdir->path() + QStringLiteral("/testconfigfilerc"));

    static QCommandLineParser parser;
    app.reset(); // needed as KateApp mimics a singleton
    app = std::make_unique<KateApp>(parser, KateApp::ApplicationKWrite, m_tempdir->path());
}

void KateViewManagementTests::cleanup()
{
    app->documentManager()->closeAllDocuments();
}

void KateViewManagementTests::testSingleViewspaceDoesntCloseWhenLastViewClosed()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    // Test that if we have 1 viewspaces then
    // closing the last view doesn't close the viewspace

    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();

    // Initially we have one viewspace and one view
    QCOMPARE(vm->m_views.size(), 1);
    QCOMPARE(vm->m_viewSpaceList.size(), 1);

    // close active view
    vm->closeView(vm->activeView());

    // still same
    QCOMPARE(vm->m_views.size(), 0);
    QCOMPARE(vm->m_viewSpaceList.size(), 1);
}

void KateViewManagementTests::testViewspaceClosesWhenLastViewClosed()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    // Test that if we have greater than 1 viewspaces then
    // closing the last view in a viewspace closes that view
    // space

    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();

    // Initially we have one viewspace
    QCOMPARE(vm->m_viewSpaceList.size(), 1);

    vm->slotSplitViewSpaceVert();

    // Now we have two
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    // and two views, one in each viewspace
    QCOMPARE(vm->m_views.size(), 2);

    // close active view
    vm->closeView(vm->activeView());

    QCOMPARE(vm->m_views.size(), 1);
    QCOMPARE(vm->m_viewSpaceList.size(), 1);
}

void KateViewManagementTests::testViewspaceClosesWhenThereIsWidget()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    // Test that if we have greater than 1 viewspaces then
    // closing the last view in a viewspace closes that view
    // space

    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    QCOMPARE(vm->m_viewSpaceList.size(), 1);

    vm->slotSplitViewSpaceVert();
    // Now we have two viewspaces
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    auto *leftVS = vm->m_viewSpaceList[0];
    auto *rightVS = vm->m_viewSpaceList[1];
    QCOMPARE(rightVS, vm->activeViewSpace());

    // add a widget
    QPointer<QWidget> widget = new QWidget;
    app->activeMainWindow()->addWidget(widget);
    // active viewspace remains the same
    QCOMPARE(vm->m_viewSpaceList[1], vm->activeViewSpace());
    // the widget should be active in activeViewSpace
    QCOMPARE(vm->activeViewSpace()->currentWidget(), widget);
    // activeView() should be nullptr
    QVERIFY(!vm->activeView());

    // there should still be 2 views
    // widget is not counted in views
    QCOMPARE(vm->m_views.size(), 2);

    const auto sortedViews = vm->views();
    QCOMPARE(sortedViews.size(), 2);

    // ensure we know where both of the views are and
    // we close the right one
    QVERIFY(viewspaceContainsView(rightVS, sortedViews.at(0)));
    QVERIFY(viewspaceContainsView(leftVS, sortedViews.at(1)));

    // Make the KTE::view in right viewspace active
    vm->activateView(sortedViews.at(0));
    QVERIFY(vm->activeView() == sortedViews.at(0));

    // close active view
    vm->closeView(vm->activeView());

    // one view left, but two viewspaces
    QCOMPARE(vm->m_views.size(), 1);
    QCOMPARE(vm->m_viewSpaceList.size(), 2);

    // close the widget!
    QVERIFY(vm->removeWidget(widget));
    QTRY_VERIFY(!widget); // widget should be gone

    // only one viewspace should be left now
    QCOMPARE(vm->m_views.size(), 1);
    QCOMPARE(vm->m_viewSpaceList.size(), 1);
}

void KateViewManagementTests::testMoveViewBetweenViewspaces()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    vm->slotSplitViewSpaceVert();

    // we have two viewspaces with 2 views
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    QCOMPARE(vm->m_views.size(), 2);

    auto src = vm->activeViewSpace();
    auto dest = vm->m_viewSpaceList.front();
    QVERIFY(src != dest);
    vm->moveViewToViewSpace(dest, src, vm->activeView()->document());
    qApp->processEvents();

    // after moving we should have 2 views but only one viewspace left
    QCOMPARE(vm->m_viewSpaceList.size(), 1);
    QCOMPARE(vm->m_views.size(), 2);
}

void KateViewManagementTests::testTwoMainWindowsCloseInitialDocument1()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    // get first main window
    KateMainWindow *first = app->activeKateMainWindow();
    QVERIFY(first);

    // create a second one
    std::unique_ptr<KateMainWindow> second(app->newMainWindow());
    QVERIFY(second);

    // close the initial document
    QVERIFY(app->closeDocument(first->viewManager()->activeView()->document()));

    // create a new document, this did crash due to empty view space
    second->viewManager()->slotDocumentNew();
}

void KateViewManagementTests::testTwoMainWindowsCloseInitialDocument2()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    // get first main window
    KateMainWindow *first = app->activeKateMainWindow();
    QVERIFY(first);

    // create a second one
    std::unique_ptr<KateMainWindow> second(app->newMainWindow());
    QVERIFY(second);

    // close the initial document tab in second window
    second->viewManager()->activeViewSpace()->closeDocument(first->viewManager()->activeView()->document());

    // create a new document, this did crash due to empty view space
    second->viewManager()->slotDocumentNew();
}

void KateViewManagementTests::testTwoMainWindowsCloseInitialDocument3()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    // get first main window
    KateMainWindow *first = app->activeKateMainWindow();
    QVERIFY(first);

    // create a second one
    std::unique_ptr<KateMainWindow> second(app->newMainWindow());
    QVERIFY(second);

    // close the initial document tab in second window
    second->viewManager()->closeView(second->viewManager()->activeView());

    // create a new document, this did crash due to empty view space
    second->viewManager()->slotDocumentNew();
}

void KateViewManagementTests::testTabLRUWithWidgets()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();

    // get first main window
    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    auto vs = vm->activeViewSpace();

    auto view1 = vm->createView(nullptr);
    auto view2 = vm->createView(nullptr);

    QCOMPARE(vs->m_registeredDocuments.size(), 3);
    // view2 should be active
    QCOMPARE(vm->activeView(), view2);

    // Add a widget
    auto *widget = new QWidget;
    widget->setObjectName(QStringLiteral("widget"));
    app->activeMainWindow()->addWidget(widget);

    QCOMPARE(vs->currentWidget(), widget);
    // There should be no activeView
    QVERIFY(!vm->activeView());

    QCOMPARE(vs->m_registeredDocuments.size(), 4);
    // activate view1
    vm->activateView(view1->document());
    QVERIFY(vm->activeView());

    // activate widget again
    QCOMPARE(vs->currentWidget(), nullptr);
    vm->activateWidget(widget);
    QCOMPARE(vs->currentWidget(), widget);
    QVERIFY(!vm->activeView());

    // close "widget"
    vm->slotDocumentClose();

    // on closing the widget we should fallback to view1
    // as it was the last visited view
    QCOMPARE(vs->m_registeredDocuments.size(), 3);
    QCOMPARE(vm->activeView(), view1);
    vm->slotDocumentClose();
    // and view2 after closing view1
    QCOMPARE(vs->m_registeredDocuments.size(), 2);
    QCOMPARE(vm->activeView(), view2);
}

void KateViewManagementTests::testViewChangedEmittedOnAddWidget()
{
    app->sessionManager()->sessionNew();
    auto kmw = app->activeMainWindow();
    QSignalSpy spy(kmw, &KTextEditor::MainWindow::viewChanged);
    kmw->addWidget(new QWidget);
    spy.wait();
    QVERIFY(spy.count() == 1);
}

void KateViewManagementTests::testWidgetAddedEmittedOnAddWidget()
{
    app->sessionManager()->sessionNew();
    QSignalSpy spy(app->activeMainWindow(), &KTextEditor::MainWindow::widgetAdded);
    app->activeMainWindow()->addWidget(new QWidget);
    spy.wait();
    QVERIFY(spy.count() == 1);
}

void KateViewManagementTests::testWidgetRemovedEmittedOnRemoveWidget()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeMainWindow();
    QSignalSpy spy(mw, &KTextEditor::MainWindow::widgetRemoved);
    auto w = new QWidget;
    mw->addWidget(w);
    mw->removeWidget(w);
    spy.wait();
    QVERIFY(spy.count() == 1);
}

void KateViewManagementTests::testActivateNotAddedWidget()
{
    app->sessionManager()->sessionNew();
    auto kmw = app->activeMainWindow();
    QSignalSpy spy(kmw, &KTextEditor::MainWindow::widgetAdded);
    QSignalSpy spy1(kmw, &KTextEditor::MainWindow::viewChanged);
    auto w = new QWidget;
    kmw->activateWidget(w);
    spy.wait();
    spy1.wait();
    QVERIFY(spy.count() == 1);
    QVERIFY(spy1.count() == 1);
}

void KateViewManagementTests::testBug460613()
{
    // See the bug for details
    // This test basically splits into two viewspaces
    // Both viewspaces have 1 view
    // Adds a new doc to first viewsace and activates
    // and then adds the same doc to second viewspace
    // without activation
    // TEST: closing the doc should only close it
    // in the first viewspace, not second as well!
    // TEST: closing the doc without view should work

    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    vm->createView(nullptr);

    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);

    auto vs1 = *vm->m_viewSpaceList.begin();
    auto vs2 = *(vm->m_viewSpaceList.begin() + 1);

    vm->setActiveSpace(vs1);
    vs1->createNewDocument();
    QCOMPARE(vm->activeView(), vs1->currentView());

    KTextEditor::Document *doc = vm->activeView()->document();
    vs2->registerDocument(doc); // registered, but has no view yet

    vm->slotDocumentClose();

    // The doc should still be there in the second viewspace
    QVERIFY(vs2->m_registeredDocuments.contains(doc));

    // Try to close the doc in second viewspace
    vs2->closeDocument(doc);
    QVERIFY(!vs2->hasDocument(doc));
}

void KateViewManagementTests::testWindowsClosesDocuments()
{
    app->sessionManager()->sessionNew();
    app->activeKateMainWindow()->viewManager()->slotDocumentNew();
    QCOMPARE(app->documentManager()->documentList().size(), 1);

    // get first main window
    KateMainWindow *first = app->activeKateMainWindow();
    QVERIFY(first);

    // create a second one, shall not create a new document
    KateMainWindow *second = app->newMainWindow();
    QCOMPARE(app->documentManager()->documentList().size(), 1);
    QVERIFY(second);

    // second window shall have a new document
    second->viewManager()->slotDocumentNew();
    QCOMPARE(app->documentManager()->documentList().size(), 2);

    // if we close the second window, the second document shall be gone
    delete second;
    QCOMPARE(app->documentManager()->documentList().size(), 1);
}

void KateViewManagementTests::testTabBarHidesShows()
{
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    clearAllDocs(mw);
    auto vm = mw->viewManager();
    auto vs = vm->activeViewSpace();
    QTabBar *tabs = vs->m_tabBar;
    vs->m_autoHideTabBar = true;
    vs->tabBarToggled();

    vm->slotDocumentClose();

    app->activeKateMainWindow()->viewManager()->slotDocumentNew();
    QCOMPARE(tabs->count(), 1);
    QVERIFY(tabs->isHidden()); // only 1 => hide

    app->activeKateMainWindow()->viewManager()->slotDocumentNew();
    QCOMPARE(tabs->count(), 2);
    QVERIFY(!tabs->isHidden()); // 2 => show

    vm->slotDocumentClose();
    QCOMPARE(tabs->count(), 1);
    QVERIFY(!vs->m_tabBar->isVisible()); // 1 -> hide

    app->activeMainWindow()->addWidget(new QWidget);
    QVERIFY(vs->m_tabBar->isVisible()); // 1 + widget => show

    vm->slotDocumentClose();
    QVERIFY(!vs->m_tabBar->isVisible()); // 1 -> hide

    vm->splitViewSpace();
    auto *secondVS = vm->activeViewSpace();
    QVERIFY(secondVS != vs);

    // if one viewspace has more than 1 tab and its
    // tabbar is visible, all other viewspaces shall
    // also have visible tabbars

    // make first vs active and create a doc in it
    // Expect: both viewspaces have tabbar visible
    vm->setActiveSpace(vs);
    vm->slotDocumentNew();
    QCOMPARE(vs->m_tabBar->count(), 2);
    QVERIFY(!vs->m_tabBar->isHidden());
    QCOMPARE(secondVS->m_tabBar->count(), 1);
    QVERIFY(!secondVS->m_tabBar->isHidden());

    // Expect both have tabbar hidden
    vm->slotDocumentClose();
    QVERIFY(vs->m_tabBar->isHidden());
    QVERIFY(secondVS->m_tabBar->isHidden());
}

void KateViewManagementTests::testNewWindowHasSameGlobalOptions()
{
    /**
     * - One mainwindow open with tabbar visible
     * - User hides tabbar
     * - Then creates a new window
     * => TEST: new window should have the tabbar hidden
     */
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    mw->openUrl(QUrl());
    mw->openUrl(QUrl());
    QAction *act = mw->action(QStringLiteral("settings_show_tab_bar"));
    QVERIFY(act && act->isCheckable());
    const bool state = act->isChecked();
    act->setChecked(!state);
    QVERIFY(mw->viewManager()->activeViewSpace()->m_tabBar->isVisible() == act->isChecked());

    // create new window
    std::unique_ptr<KateMainWindow> w2(app->newMainWindow(KateApp::self()->sessionManager()->activeSession()->config()));
    w2->openUrl(QUrl());
    w2->openUrl(QUrl());
    QCOMPARE(w2->viewManager()->activeViewSpace()->m_tabBar->isVisible(), mw->viewManager()->activeViewSpace()->m_tabBar->isVisible());
}

void KateViewManagementTests::testBug465811()
{
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    auto v1 = vm->createView(nullptr);
    auto v2 = vm->createView(nullptr);

    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);

    auto vs1 = *vm->m_viewSpaceList.begin();
    auto vs2 = *(vm->m_viewSpaceList.begin() + 1);

    // on creation there is already a view copied from first viewspace
    QCOMPARE(vs1->m_docToView.size(), 2);
    QCOMPARE(vs2->m_docToView.size(), 1);
    QCOMPARE(vs2->m_docToView.begin()->second->document(), v2->document());

    // Add an unactivated doc to the second viewspace meaning
    // there is a doc but no view for it yet
    KTextEditor::Document *doc = v1->document();
    QVERIFY(doc != v2->document());
    vs2->registerDocument(doc);

    // Activate first viewspace
    vm->setActiveSpace(vs1);

    // Precondition checks
    QCOMPARE(vm->activeViewSpace(), vs1);
    QCOMPARE(vs1->m_docToView.size(), 2);
    QCOMPARE(vs2->m_docToView.size(), 1); // 1 view
    QCOMPARE(vs2->m_registeredDocuments.size(), 2); // 2 docs available

    // Close the active tab of second viewspace(which is inactive)
    vs2->closeTabRequest(0);
    // The second document's view should be created, instead of it being created in the
    // active viewspace
    QCOMPARE(vs2->m_docToView.size(), 1);
}

void KateViewManagementTests::testBug465807()
{
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    auto v1 = vm->createView(nullptr);
    auto v2 = vm->createView(nullptr);

    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);

    auto vs1 = *vm->m_viewSpaceList.begin();
    auto vs2 = *(vm->m_viewSpaceList.begin() + 1);

    // on creation there is already a view copied from first viewspace
    QCOMPARE(vs1->m_docToView.size(), 2);
    QCOMPARE(vs2->m_docToView.size(), 1);
    QCOMPARE(vs2->m_docToView.begin()->second->document(), v2->document());

    vm->setActiveSpace(vs1);
    vm->activateView(v1);

    QCOMPARE(vs1->m_tabBar->tabData(0).value<DocOrWidget>().doc(), v1->document());
    vs1->closeTabRequest(0);

    QCOMPARE(vm->activeViewSpace(), vs1);
    QCOMPARE(vm->activeView(), v2);
}

void KateViewManagementTests::testBug465808()
{
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    auto v1 = vm->createView(nullptr);
    auto v2 = vm->createView(nullptr);

    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);

    auto vs1 = *vm->m_viewSpaceList.begin();
    auto vs2 = *(vm->m_viewSpaceList.begin() + 1);

    // on creation there is already a view copied from first viewspace
    QCOMPARE(vs1->m_docToView.size(), 2);
    QCOMPARE(vs2->m_docToView.size(), 1);
    QCOMPARE(vs2->m_docToView.begin()->second->document(), v2->document());

    // Switch back to v1
    vm->setActiveSpace(vs1);
    vm->activateView(v1);

    // Switch to second viewspace and create a view there
    vm->setActiveSpace(vs2);
    auto v3 = vm->createView();
    QCOMPARE(vs2->currentView(), v3);

    // Now vs1 has v1 active and vs2 has v3 active,
    // v2 with same doc exists in both viewspaces

    // switch to first viewspace
    vm->setActiveSpace(vs1);
    QCOMPARE(vs1->currentView(), v1);

    // while vs1 is active, close v3 of vs2
    int idx = tabIdxForDoc(vs2->m_tabBar, v3->document());
    QVERIFY(idx != -1);
    vs2->closeTabRequest(idx);

    // Closing the tab should not change the view in vs1
    QCOMPARE(vs1->currentView(), v1);
}

void KateViewManagementTests::testNewViewCreatedIfViewNotinViewspace()
{
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    vm->createView(nullptr);

    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);

    auto vs1 = *vm->m_viewSpaceList.begin();
    auto vs2 = *(vm->m_viewSpaceList.begin() + 1);

    QVERIFY(vs2->isActiveSpace());

    auto v2 = vm->createView();
    QCOMPARE(vs2->m_docToView.size(), 2);

    v2->insertText(QStringLiteral("Line1\nLine2\nLine3"));
    v2->setCursorPosition({2, 2});

    // activate first space
    vm->setActiveSpace(vs1);
    // Try to activate the doc for which there is no view
    // in first space
    vm->activateView(v2->document());
    // first space should now have 2 views i.e., a view
    // should be created for v2->document()
    QCOMPARE(vs1->m_docToView.size(), 2);
    QCOMPARE(vs1->m_registeredDocuments, vs2->m_registeredDocuments);
    // Cursor position is maintained in the new view
    QCOMPARE(vs1->m_docToView[v2->document()]->cursorPosition(), v2->cursorPosition());

    v2->document()->clear();
    v2->document()->setModified(false);
}

void KateViewManagementTests::testNewSessionClearsWindowWidgets()
{
    // BUG: 466526
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    clearAllDocs(mw);

    QPointer<QWidget> w1 = new QWidget;
    QPointer<QWidget> w2 = new QWidget;
    app->activeMainWindow()->addWidget(w1);
    app->activeMainWindow()->addWidget(w2);

    QCOMPARE(mw->viewManager()->activeViewSpace()->m_registeredDocuments.size(), 2);

    app->sessionManager()->sessionNew();

    qApp->processEvents();

    // Widgets are gone now
    QCOMPARE(mw->viewManager()->activeViewSpace()->m_registeredDocuments.size(), 1);
    QVERIFY(!w1);
    QVERIFY(!w2);
}

void KateViewManagementTests::testViewspaceWithWidgetDoesntCrashOnClose()
{
    // two viewspaces, one with widget. Closing the space shouldn't crash us
    app->sessionManager()->sessionNew();
    KateMainWindow *mw = app->activeKateMainWindow();
    clearAllDocs(mw);

    auto vm = mw->viewManager();
    vm->createView();
    auto vs1 = vm->activeViewSpace();
    vm->slotSplitViewSpaceVert();
    QVERIFY(vs1 != vm->activeViewSpace());
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    QPointer<KateViewSpace> vs2 = vm->activeViewSpace();

    QPointer<QWidget> w1 = new QWidget;
    app->activeMainWindow()->addWidget(w1);
    QCOMPARE(vs2->currentWidget(), w1);
    QVERIFY(vm->activeView() == nullptr);

    QSignalSpy spy(app->activeMainWindow(), &KTextEditor::MainWindow::widgetRemoved);

    // close the viewspace
    vm->slotCloseCurrentViewSpace();

    // The widget and viewspace should be gone
    QVERIFY(!vs2);
    QVERIFY(!w1);
    QVERIFY(spy.count() == 1);
}

void KateViewManagementTests::testDetachDoc()
{
    // two viewspaces, one with widget. Closing the space shouldn't crash us
    app->sessionManager()->sessionNew();
    const auto mainWindows = app->mainWindows();
    for (auto mw : mainWindows) {
        if (mw != app->activeMainWindow()) {
            delete mw->window();
        }
    }
    KateMainWindow *mw = app->activeKateMainWindow();
    clearAllDocs(mw);
    QCOMPARE(app->mainWindowsCount(), 1);

    auto vm = mw->viewManager();
    auto doc = vm->createView()->document();
    auto action = mw->action(QStringLiteral("detach_active_view_doc"));
    action->trigger();
    QCOMPARE(app->mainWindowsCount(), 2);
    QVERIFY(app->activeKateMainWindow()->viewManager()->activeView()->document() == doc);
}

void KateViewManagementTests::testKwriteInSDIModeWithOpenMultipleUrls()
{
    /**
     * In this test, we simulate opening KWrite from the terminal and passing in 2 docs
     * - KWrite is in SDI Mode
     * - We should get 2 windows for 2 docs
     */

    app->sessionManager()->sessionNew();
    const auto mainWindows = app->mainWindows();
    for (auto mw : mainWindows) {
        if (mw != app->activeMainWindow()) {
            delete mw->window();
        }
    }

    TempConfigChanger changeSdiMode(app.get(), "SDI Mode", true);

    KateMainWindow *mw = app->activeKateMainWindow();
    QVERIFY(mw->viewManager()->m_sdiMode);
    clearAllDocs(mw);
    QCOMPARE(app->mainWindowsCount(), 1);
    QCOMPARE(mw->views().size(), 0);

    const QDir d = QDir::current();
    const QUrl file1 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File1")));
    const QUrl file2 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File2")));

    app->openDocUrl(file1, QString(), false, /*activateView=*/false);
    app->openDocUrl(file2, QString(), false, /*activateView=*/false);

    QCOMPARE(app->mainWindowsCount(), 2);

    const auto mainWindowsAfter = app->mainWindows();
    for (auto mainWin : mainWindowsAfter) {
        QCOMPARE(mainWin->views().size(), 1);
    }
}

void KateViewManagementTests::testSDIModeDoesNotRestoreMinimizedWindow()
{
    app->sessionManager()->sessionNew();
    const auto mainWindows = app->mainWindows();
    for (auto mw : mainWindows) {
        if (mw != app->activeMainWindow()) {
            delete mw->window();
        }
    }

    TempConfigChanger changeSdiMode(app.get(), "SDI Mode", true);

    KateMainWindow *mw = app->activeKateMainWindow();
    QVERIFY(mw->viewManager()->m_sdiMode);
    clearAllDocs(mw);
    QCOMPARE(app->mainWindowsCount(), 1);

    const QDir d = QDir::current();
    const QUrl file1 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File1")));
    const QUrl file2 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File2")));
    const QUrl file3 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File3")));

    app->openDocUrl(file1, QString(), false, /*activateView=*/false);
    mw->showMinimized();
    QVERIFY(mw->isMinimized());

    app->prepareActivate(QString());
    app->openDocUrl(file2, QString(), false, /*activateView=*/false);
    app->openDocUrl(file3, QString(), false, /*activateView=*/false);
    app->activate();

    QCOMPARE(app->mainWindowsCount(), 3);
    KateMainWindow *newWin = app->kateMainWindows().at(1);
    KateMainWindow *thirdWin = app->kateMainWindows().constLast();
    QVERIFY(newWin != mw);
    QVERIFY(thirdWin != newWin);
    QVERIFY(mw->isMinimized());
    QVERIFY(!newWin->isMinimized());
    QVERIFY(!thirdWin->isMinimized());

    const QUrl file4 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File4")));
    const QJsonObject msg{
        {QStringLiteral("urls"), QJsonArray{QJsonObject{{QStringLiteral("url"), file4.toString()}}}},
    };
    app->remoteMessageReceived(0, QJsonDocument(msg).toJson(QJsonDocument::Compact));
    QCOMPARE(app->mainWindowsCount(), 4);
    QVERIFY(mw->isMinimized());
}

void KateViewManagementTests::testTabbarContextMenu()
{
    QTemporaryFile f1;
    QVERIFY(f1.open());
    f1.write("Hello world");
    f1.close();
    const auto url = QUrl::fromLocalFile(f1.fileName());

    app->sessionManager()->sessionNew();
    QCOMPARE(app->mainWindowsCount(), 1);
    KateMainWindow *mw = app->activeKateMainWindow();
    KateViewManager *vm = mw->viewManager();

    TempConfigChanger dontAutoHideTabs(app.get(), "Auto Hide Tabs", false);
    TempConfigChanger enableShowTabBar(app.get(), "Show Tab Bar", true);
    QVERIFY(mw->showTabBar());

    vm->createView();
    vm->slotSplitViewSpaceVert();

    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    auto *leftVS = vm->m_viewSpaceList[0];
    QPointer<KateViewSpace> rightVS = vm->m_viewSpaceList[1];
    QVERIFY(rightVS->isActiveSpace());

    // left has empty doc, right has proper doc
    app->activeKateMainWindow()->openUrl(url);
    QCOMPARE(leftVS->currentView()->document()->url(), QUrl());
    QCOMPARE(rightVS->currentView()->document()->url(), url);

    // close first doc, second one is the one with url
    rightVS->m_tabBar->tabCloseRequested(0);
    QTRY_COMPARE(rightVS->m_registeredDocuments.size(), 1);

    {
        QMenu menu;

        rightVS->buildContextMenu(0, menu);
        QVERIFY(!menu.isEmpty());

        // A document menu must expose exactly the entries offered by settings.
        QStringList describedKeys;
        for (const auto &entry : KateViewSpace::tabContextMenuDescription(mw).entries) {
            describedKeys.push_back(entry.key);
        }
        QStringList constructedKeys;
        for (auto *action : menu.actions()) {
            if (!action->isSeparator()) {
                constructedKeys.push_back(KateContextMenu::actionKey(action));
            }
        }
        describedKeys.sort();
        constructedKeys.sort();
        QCOMPARE(constructedKeys, describedKeys);

        QVERIFY(getAction(menu, "Copy Location")->isEnabled());
        QVERIFY(getAction(menu, "Copy Filename")->isEnabled());
        QVERIFY(getAction(menu, "Rename...")->isEnabled());
        QVERIFY(getAction(menu, "Properties")->isEnabled());
        QVERIFY(getAction(menu, "Delete")->isEnabled());

        auto delAction = getAction(menu, "Delete");
        QVERIFY(delAction->isEnabled());
    }

    {
        QMenu menu;

        leftVS->buildContextMenu(0, menu);

        QVERIFY(!getAction(menu, "Copy Location")->isEnabled());
        QVERIFY(!getAction(menu, "Copy Filename")->isEnabled());
        QVERIFY(!getAction(menu, "Rename...")->isEnabled());
        QVERIFY(!getAction(menu, "Delete")->isEnabled());
        QVERIFY(!getAction(menu, "Properties")->isEnabled());

        QVERIFY(getAction(menu, "Open…")->isEnabled());
        QVERIFY(getAction(menu, "Close Tab")->isEnabled());
        // The next two menu entries should be disabled when there is only one tab
        QVERIFY(getAction(menu, "Close Other Tabs")->isEnabled() == false);
        QVERIFY(getAction(menu, "Close All Tabs")->isEnabled() == false);
    }

    {
        vm->setActiveSpace(leftVS);
        // Add widget1
        QPointer<QWidget> widget1 = new QWidget;
        widget1->setObjectName(QStringLiteral("widget1"));
        app->activeMainWindow()->addWidget(widget1);

        // Add widget2
        QPointer<QWidget> widget2 = new QWidget;
        widget2->setObjectName(QStringLiteral("widget2"));
        app->activeMainWindow()->addWidget(widget2);

        QMenu menu;
        leftVS->buildContextMenu(1, menu);
        QVERIFY(!menu.isEmpty());
        QStringList widgetKeys;
        for (auto *action : menu.actions()) {
            if (!action->isSeparator()) {
                widgetKeys.push_back(KateContextMenu::actionKey(action));
            }
        }
        QCOMPARE(widgetKeys, QStringList({QStringLiteral("close_tab"), QStringLiteral("close_other_tabs"), QStringLiteral("close_all_tabs")}));
        auto closeTab = getAction(menu, "Close Tab");
        QVERIFY(closeTab && closeTab->isEnabled());
        closeTab->trigger();
        QTRY_VERIFY(widget1 == nullptr);

        leftVS->buildContextMenu(0, menu); // Context menu of doc
        QVERIFY(!menu.isEmpty());
        auto closeOtherTabs = getAction(menu, "Close Other Tabs");
        QVERIFY(closeOtherTabs && closeOtherTabs->isEnabled());
        closeOtherTabs->trigger();
        QTRY_VERIFY(widget2 == nullptr);
    }
}

void KateViewManagementTests::testTabbarContextMenu2()
{
    app->sessionManager()->sessionNew();
    QCOMPARE(app->mainWindowsCount(), 1);
    KateMainWindow *mw = app->activeKateMainWindow();
    KateViewManager *vm = mw->viewManager();
    auto vs = vm->activeViewSpace();

    vm->setActiveSpace(vs);

    const QDir d = QDir::current();
    const QUrl file1 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File1")));
    const QUrl file2 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File2")));

    auto doc1 = app->openDocUrl(file1, QString(), false, /*activateView=*/false);
    auto doc2 = app->openDocUrl(file2, QString(), false, /*activateView=*/false);

    QCOMPARE(vm->activeView()->document(), doc1);
    QCOMPARE(vs->m_tabBar->currentIndex(), 0);

    // tab 0 is active, but context menu is for tab 1
    QMenu menu;
    vs->buildContextMenu(1, menu);

    auto loc = getAction(menu, "Copy Location");
    QVERIFY(loc->isEnabled());
    loc->trigger();
    QCOMPARE(qApp->clipboard()->text(), QDir::toNativeSeparators(doc2->url().toLocalFile()));

    auto filename = getAction(menu, "Copy Filename");
    QVERIFY(filename->isEnabled());
    filename->trigger();
    QCOMPARE(qApp->clipboard()->text(), QStringLiteral("File2"));
}

void KateViewManagementTests::testTabbarMiddleClick()
{
    app->sessionManager()->sessionNew();
    QCOMPARE(app->mainWindowsCount(), 1);
    KateMainWindow *mw = app->activeKateMainWindow();
    KateViewManager *vm = mw->viewManager();
    QTabBar *tabbar = vm->activeViewSpace()->m_tabBar;

    const QDir d = QDir::current();
    const QUrl file1 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File1")));
    const QUrl file2 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("File2")));

    struct TestCase {
        bool middleClickEnable = true;
        bool closeButtonEnable = true;
        int expectedTabCountAfterMiddleClick = 1;
    };

    constexpr int testCount = 4;
    const TestCase testCases[testCount]{
        TestCase{.middleClickEnable = true, .closeButtonEnable = true, .expectedTabCountAfterMiddleClick = 1},
        TestCase{.middleClickEnable = true, .closeButtonEnable = false, .expectedTabCountAfterMiddleClick = 1},
        TestCase{.middleClickEnable = false, .closeButtonEnable = false, .expectedTabCountAfterMiddleClick = 2},
        TestCase{.middleClickEnable = false, .closeButtonEnable = true, .expectedTabCountAfterMiddleClick = 2},
    };

    for (auto test : testCases) {
        TempConfigChanger changeMiddleClick(app.get(), "Tab Middle Click Close Document", test.middleClickEnable);
        TempConfigChanger changeCloseButton(app.get(), "Show Tabs Close Button", test.closeButtonEnable);

        std::ignore = app->openDocUrl(file1, QString(), false, /*activateView=*/false);
        std::ignore = app->openDocUrl(file2, QString(), false, /*activateView=*/false);

        QCOMPARE(tabbar->count(), 2);

        QTest::mouseClick(tabbar, Qt::MiddleButton, Qt::NoModifier, tabbar->tabRect(1).center());

        QTRY_COMPARE(tabbar->count(), test.expectedTabCountAfterMiddleClick);
    }
}

void KateViewManagementTests::testCloseAllDocumentsWithMultipleDocs()
{
    app->sessionManager()->sessionNew();
    QCOMPARE(app->mainWindowsCount(), 1);
    KateDocManager *docMan = app->documentManager();

    const QDir d = QDir::current();
    const QUrl file1 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("CloseAllFile1")));
    const QUrl file2 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("CloseAllFile2")));
    const QUrl file3 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("CloseAllFile3")));
    const QUrl file4 = QUrl::fromLocalFile(d.absoluteFilePath(QStringLiteral("CloseAllFile4")));

    auto doc1 = docMan->openUrl(file1);
    auto doc2 = docMan->openUrl(file2);
    auto doc3 = docMan->openUrl(file3);
    auto doc4 = docMan->openUrl(file4);

    QPointer<KTextEditor::Document> p1 = doc1;
    QPointer<KTextEditor::Document> p2 = doc2;
    QPointer<KTextEditor::Document> p3 = doc3;
    QPointer<KTextEditor::Document> p4 = doc4;

    QVERIFY(doc1 && doc2 && doc3 && doc4);
    QCOMPARE(docMan->documentList().size(), 4);

    QSignalSpy spyDeleted(docMan, &KateDocManager::documentDeleted);
    QSignalSpy spyAllDeleted(docMan, &KateDocManager::documentsDeleted);

    bool slotRan = false;
    auto conn = connect(docMan, &KateDocManager::documentWillBeDeleted, this, [docMan, doc3, &slotRan](KTextEditor::Document *d) {
        if (!slotRan && d != doc3) {
            slotRan = true;
            // this should fail if we do it when documents are being closed already
            QVERIFY(!docMan->closeDocument(doc3));
        }
    });

    const bool closed = docMan->closeAllDocuments();
    QVERIFY(closed);
    QCOMPARE(docMan->documentList().size(), 0);
    QCOMPARE(spyDeleted.count(), 4);
    QCOMPARE(spyAllDeleted.count(), 1);
    QVERIFY(slotRan);

    QVERIFY(!p1);
    QVERIFY(!p2);
    QVERIFY(!p3);
    QVERIFY(!p4);
}

// Closing a split must delete all its views via the view manager, also if a widget (e.g.
// the welcome view or a diff) is its current tab. Otherwise views deleted together with
// the split stay in the view manager and e.g. MainWindow::views() returns dangling pointers.
void KateViewManagementTests::testClosingSplitWithWidgetDeletesAllItsViews()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();

    vm->createView();
    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    vm->createView(); // a second document in the new split

    // remember all views, to detect deleted ones without dereferencing them
    std::vector<QPointer<KTextEditor::View>> views;
    for (const auto &[view, _] : vm->m_views) {
        views.emplace_back(view);
    }

    // the new split shows a widget, e.g. the welcome view or a diff
    mw->wrapper()->addWidget(new QWidget);
    QVERIFY(vm->activeViewSpace()->currentWidget());

    vm->slotCloseCurrentViewSpace();
    QCOMPARE(vm->m_viewSpaceList.size(), 1);

    for (const auto &[view, _] : vm->m_views) {
        const bool alive = std::any_of(views.begin(), views.end(), [view](const auto &p) {
            return p && p.data() == view;
        });
        QVERIFY2(alive, "m_views contains a deleted view");
    }
    // mainwindow API on top of m_views must work
    const auto mwViews = mw->views();
    for (auto v : mwViews) {
        QVERIFY(v->document());
    }
}

// Clicking into a widget (e.g. a diff view) in an inactive split must make that split the
// active one: the editor view of the other split must not stay active (KatePart actions,
// "Hide Inactive Views"), and the clicked child must keep the focus. Bug 485209
void KateViewManagementTests::testFocusInWidgetActivatesViewspace()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    mw->show();
    QVERIFY(QTest::qWaitForWindowActive(mw));

    auto v1 = vm->createView();
    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    auto vs1 = vm->m_viewSpaceList[0];
    auto vs2 = vm->m_viewSpaceList[1];

    // a diff view in the second split
    auto diff = new DiffWidget(DiffParams{});
    diff->openDiff(QByteArrayLiteral("diff --git a/a.txt b/a.txt\n--- a/a.txt\n+++ b/a.txt\n@@ -1,2 +1,2 @@\n-old\n+new\n same\n"));
    mw->wrapper()->addWidget(diff);
    QCOMPARE(vs2->currentWidget(), diff);
    const auto editors = diff->findChildren<QPlainTextEdit *>();
    QVERIFY(!editors.isEmpty());
    auto editor = editors.first();

    // the user works in the other split
    vm->activateView(v1->document(), vs1);
    v1->setFocus();
    QTRY_COMPARE(vm->activeViewSpace(), vs1);
    QCOMPARE(vm->activeView(), v1);

    // and clicks into the diff
    editor->setFocus(Qt::MouseFocusReason);
    QTRY_COMPARE(vm->activeViewSpace(), vs2);
    QCOMPARE(vm->activeView(), nullptr);
    QVERIFY(editor->hasFocus());

    // "Hide Inactive Views" keeps the diff visible
    vm->slotHideOtherViews(true);
    QVERIFY(vs2->isVisible());
    QVERIFY(!vs1->isVisible());
    vm->slotHideOtherViews(false);

    // the same when clicking on the tab of the diff
    vm->activateView(v1->document(), vs1);
    v1->setFocus();
    QTRY_COMPARE(vm->activeViewSpace(), vs1);
    QCOMPARE(vm->activeView(), v1);
    const auto tabBar = vs2->m_tabBar;
    QTest::mouseClick(tabBar, Qt::LeftButton, {}, tabBar->tabRect(tabBar->currentIndex()).center());
    QTRY_COMPARE(vm->activeViewSpace(), vs2);
    QCOMPARE(vm->activeView(), nullptr);
}

// "Move Splitter Left/Right/Up/Down" must work when the active split shows a widget
// (e.g. the welcome view or a diff) instead of a view
void KateViewManagementTests::testMoveSplitterWithWidgetTab()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    mw->resize(1600, 900); // room to move the splitter, both splits are at their minimum width otherwise
    mw->show();

    vm->createView();
    vm->slotSplitViewSpaceVert();
    auto vs = vm->activeViewSpace();
    mw->wrapper()->addWidget(new QWidget);
    QVERIFY(vs->currentWidget());
    QCOMPARE(vm->activeView(), nullptr);

    auto splitter = qobject_cast<QSplitter *>(vs->parent());
    QVERIFY(splitter);
    const auto sizesBefore = splitter->sizes();
    vm->moveSplitterLeft();
    QVERIFY(splitter->sizes() != sizesBefore);
}

// "Left/Right/Upward/Downward Split View" must work when the active split shows a widget,
// also when the target is a split with the other orientation
void KateViewManagementTests::testNeighborSplitNavigationWithWidgetTab()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();
    mw->show();

    // [ vs1 | [ vs2 / vs3 ] ]
    vm->createView();
    auto vs1 = vm->activeViewSpace();
    vm->slotSplitViewSpaceVert();
    auto vs2 = vm->activeViewSpace();
    vm->slotSplitViewSpaceHoriz();
    auto vs3 = vm->activeViewSpace();
    QVERIFY(vs1 != vs2 && vs2 != vs3);

    // vs1 shows a widget
    vm->setActiveSpace(vs1);
    mw->wrapper()->addWidget(new QWidget);
    QVERIFY(vs1->currentWidget());
    QCOMPARE(vm->activeView(), nullptr);

    vm->activateRightView();
    QVERIFY(vm->activeViewSpace() == vs2 || vm->activeViewSpace() == vs3);
}

// The viewspace that was active when the session was saved must be active again after
// restoring it. Viewspaces are restored in splitter tree order, which differs from their
// creation order once a split that isn't the last one gets split again.
void KateViewManagementTests::testRestoreActivatesSavedActiveViewspace()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();

    auto vA = vm->createView();
    auto vs0 = vm->activeViewSpace();
    vm->slotSplitViewSpaceVert(); // vs1
    vm->createView();
    // split vs0 again => vs2 is created next to vs0, but appended to m_viewSpaceList
    vm->setActiveSpace(vs0);
    vm->activateView(vA->document());
    vm->slotSplitViewSpaceVert();
    auto docC = vm->createView()->document();
    QCOMPARE(vm->activeViewSpace()->currentView()->document(), docC);

    KConfig cfg(m_tempdir->path() + QStringLiteral("/view6.katesession"), KConfig::SimpleConfig);
    app->documentManager()->saveDocumentList(&cfg);
    KConfigGroup g(&cfg, QStringLiteral("MainWindow0-ViewManager"));
    vm->saveViewConfiguration(g);
    cfg.sync();

    vm->restoreViewConfiguration(g);
    QCOMPARE(vm->m_viewSpaceList.size(), 3);
    auto cv = vm->activeViewSpace()->currentView();
    QVERIFY(cv);
    QCOMPARE(cv->document(), docC);
}

// activateView(doc, vs) must return the view of doc in vs, also when vs isn't the active
// viewspace and a new view has to be created there. E.g. dropping a document on an
// inactive split uses the returned view to set the cursor.
void KateViewManagementTests::testActivateViewInOtherViewspaceReturnsItsView()
{
    app->sessionManager()->sessionNew();
    auto vm = app->activeKateMainWindow()->viewManager();

    auto vA = vm->createView();
    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    auto vs1 = vm->m_viewSpaceList[0];
    auto vs2 = vm->m_viewSpaceList[1];
    vm->setActiveSpace(vs1);
    vm->activateView(vA->document());

    auto *b = app->documentManager()->createDoc();
    auto ret = vm->activateView(b, vs2);
    QVERIFY(ret);
    QCOMPARE(ret->document(), b);
    QVERIFY(viewspaceContainsView(vs2, ret));
}

// With a tab limit, documents without a tab replace closed tabs. Changing the limit adds
// or removes tabs, the bookkeeping of which documents have a tab must follow, else a
// document that already has a tab is used as replacement and shows up in two tabs.
// The second tab then outlives the document which leads to a crash once it gets closed.
void KateViewManagementTests::testTabLimitIncreaseDoesNotDuplicateTabs()
{
    app->sessionManager()->sessionNew();
    auto vm = app->activeKateMainWindow()->viewManager();
    auto vs = vm->activeViewSpace();

    TempConfigChanger limit2(app.get(), "Tabbar Tab Limit", 2);
    for (int i = 0; i < 4; ++i) {
        vm->createView();
    }
    QCOMPARE(vs->tabCount(), 2);

    TempConfigChanger limit4(app.get(), "Tabbar Tab Limit", 4);
    QCOMPARE(vs->tabCount(), 4);

    vm->slotDocumentClose();
    QTest::qWait(10);

    const auto docs = vs->documentList();
    QSet<QObject *> unique;
    for (const auto &d : docs) {
        unique.insert(d.qobject());
    }
    QCOMPARE(unique.size(), docs.size());
}

// Lowering the tab limit removes tabs, these documents must become available again
// as replacement when another tab is closed
void KateViewManagementTests::testTabLimitDecreaseKeepsReplacementTabs()
{
    app->sessionManager()->sessionNew();
    auto vm = app->activeKateMainWindow()->viewManager();
    auto vs = vm->activeViewSpace();

    TempConfigChanger limit4(app.get(), "Tabbar Tab Limit", 4);
    for (int i = 0; i < 4; ++i) {
        vm->createView();
    }
    QCOMPARE(vs->tabCount(), 4);

    TempConfigChanger limit2(app.get(), "Tabbar Tab Limit", 2);
    QCOMPARE(vs->tabCount(), 2);

    // a document without tab takes over the tab of the closed one
    vm->slotDocumentClose();
    QTest::qWait(10);
    QCOMPARE(vs->tabCount(), 2);
}

// With a tab limit, closing a tab reuses it for a document that has no tab. When the
// closed tab is a background tab, the replacement must not become the active document.
void KateViewManagementTests::testTabLimitClosingBackgroundTabKeepsActiveView()
{
    app->sessionManager()->sessionNew();
    auto vm = app->activeKateMainWindow()->viewManager();
    auto vs = vm->activeViewSpace();

    TempConfigChanger limit(app.get(), "Tabbar Tab Limit", 3);
    // hidden doc (oldest, will lose its tab)
    auto *hidden = app->documentManager()->createDoc();
    vs->registerDocument(hidden);
    // background doc with a tab but no view
    auto *background = app->documentManager()->createDoc();
    vs->registerDocument(background);
    vm->createView();
    auto active = vm->createView();
    QCOMPARE(vm->activeView(), active);

    vs->closeDocument(background);
    QTest::qWait(10);

    QCOMPARE(vm->activeView(), active);
    // the hidden document took over the freed tab
    QCOMPARE(vs->tabCount(), 3);
    QVERIFY(vs->documentList().contains(DocOrWidget(hidden)));
}

// A viewspace with scroll sync enabled keeps syncing its current view. Showing a widget
// in it (no scrolling) and switching back to the view must sync the view again.
void KateViewManagementTests::testScrollSyncSurvivesWidgetTabRoundTrip()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();

    vm->createView();
    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    auto vs1 = vm->m_viewSpaceList[0];
    auto vs2 = vm->m_viewSpaceList[1];

    vm->setActiveSpace(vs1);
    vm->activateView(vs1->currentView()->document());
    vs1->toggleScrollSync();
    vm->setActiveSpace(vs2);
    vm->activateView(vs2->currentView()->document());
    auto v2 = vs2->currentView();
    vs2->toggleScrollSync();
    QVERIFY(vm->m_scrollSynchronisation.viewScrollInfo.contains(v2));

    mw->wrapper()->addWidget(new QWidget); // vs2 shows a widget
    vm->activateView(v2->document()); // and back to v2

    QVERIFY(vs2->m_scrollSync->isChecked());
    QVERIFY(vm->m_scrollSynchronisation.viewScrollInfo.contains(v2));
}

// After showing a widget in a scroll synched viewspace and switching back to the view,
// turning scroll sync off and on again for the viewspace must work
void KateViewManagementTests::testScrollSyncCanBeToggledAfterWidgetTabRoundTrip()
{
    app->sessionManager()->sessionNew();
    auto mw = app->activeKateMainWindow();
    auto vm = mw->viewManager();

    vm->createView();
    vm->slotSplitViewSpaceVert();
    QCOMPARE(vm->m_viewSpaceList.size(), 2);
    auto vs1 = vm->m_viewSpaceList[0];
    auto vs2 = vm->m_viewSpaceList[1];

    vm->setActiveSpace(vs1);
    vm->activateView(vs1->currentView()->document());
    vs1->toggleScrollSync();
    vm->setActiveSpace(vs2);
    vm->activateView(vs2->currentView()->document());
    auto v2 = vs2->currentView();
    vs2->toggleScrollSync();

    mw->wrapper()->addWidget(new QWidget); // vs2 shows a widget
    vm->activateView(v2->document()); // and back to v2

    vs2->toggleScrollSync(); // off
    QVERIFY(!vs2->m_scrollSync->isChecked());
    QVERIFY(!vm->m_scrollSynchronisation.synchedViewSpaces.contains(vs2));
    QVERIFY(!vm->m_scrollSynchronisation.viewScrollInfo.contains(v2));

    vs2->toggleScrollSync(); // on again
    QVERIFY(vs2->m_scrollSync->isChecked());
    QCOMPARE(vm->m_scrollSynchronisation.synchedViewSpaces.value(vs2), v2);
    QVERIFY(vm->m_scrollSynchronisation.viewScrollInfo.contains(v2));
}

#include "moc_kate_view_mgmt_tests.cpp"
