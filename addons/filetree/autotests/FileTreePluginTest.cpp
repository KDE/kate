/*
    SPDX-FileCopyrightText: 2026 Asit Raj
    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "kateapptest.h"

#include <KConfig>
#include <KConfigGroup>
#include <KTextEditor/SessionConfigInterface>
#include <KTextEditor/View>

#include <QAbstractItemModel>
#include <QLineEdit>
#include <QTest>
#include <QTreeView>

#include <memory>

using namespace Qt::StringLiterals;

namespace
{
QModelIndex findDirIndex(const QAbstractItemModel *model, const QString &dirName, const QModelIndex &parent = {})
{
    if (!model) {
        return {};
    }

    const int rows = model->rowCount(parent);
    for (int row = 0; row < rows; ++row) {
        const QModelIndex idx = model->index(row, 0, parent);
        if (model->hasChildren(idx)) {
            const QString text = idx.data(Qt::DisplayRole).toString();
            if (text == dirName || text.endsWith(u'/' + dirName)) {
                return idx;
            }
            if (const QModelIndex child = findDirIndex(model, dirName, idx); child.isValid()) {
                return child;
            }
        }
    }
    return {};
}

void expandWithParents(QTreeView *tree, const QModelIndex &idx)
{
    for (QModelIndex cur = idx; cur.isValid(); cur = cur.parent()) {
        tree->expand(cur);
    }
}
} // namespace

class FileTreePluginTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void cleanupTestCase();
    void init();

    void testPreserveExpandedStateAfterFilter();
    void testSessionConfigSaveAndRestore();
    void testSessionConfigSavesPreFilterState();

private:
    bool isDirExpanded(const QString &dirName) const;
    void openTwoDirectoryFiles();

    std::unique_ptr<KateAppTest> m_app;
    QWidget *m_toolView = nullptr;
    QTreeView *m_treeView = nullptr;
    QLineEdit *m_filterEdit = nullptr;
};

static const auto FileTreePlugin = u"katefiletreeplugin"_s;
static const auto FileTreeToolView = u"kate_private_plugin_katefiletreeplugin"_s;

void FileTreePluginTest::initTestCase()
{
    m_app = std::make_unique<KateAppTest>(QStringList{FileTreePlugin});
    QVERIFY(m_app->showToolView(FileTreeToolView));

    m_toolView = m_app->toolView(FileTreeToolView);
    QVERIFY(m_toolView);

    m_treeView = m_toolView->findChild<QTreeView *>();
    m_filterEdit = m_toolView->findChild<QLineEdit *>();
    QVERIFY(m_treeView);
    QVERIFY(m_filterEdit);
}

void FileTreePluginTest::cleanupTestCase()
{
    m_app.reset();
}

void FileTreePluginTest::init()
{
    m_filterEdit->clear();
    QVERIFY(m_app->closeAllDocuments());
}

bool FileTreePluginTest::isDirExpanded(const QString &dirName) const
{
    const QModelIndex idx = findDirIndex(m_treeView->model(), dirName);
    return idx.isValid() && m_treeView->isExpanded(idx);
}

void FileTreePluginTest::openTwoDirectoryFiles()
{
    QVERIFY(m_app->openFile(m_app->writeFile(u"dirA/alpha.txt"_s, u"alpha"_s)));
    QVERIFY(m_app->openFile(m_app->writeFile(u"dirB/beta.txt"_s, u"beta"_s)));

    QTRY_VERIFY(findDirIndex(m_treeView->model(), u"dirA"_s).isValid());
    QTRY_VERIFY(findDirIndex(m_treeView->model(), u"dirB"_s).isValid());
}

void FileTreePluginTest::testPreserveExpandedStateAfterFilter()
{
    openTwoDirectoryFiles();

    const QModelIndex dirA = findDirIndex(m_treeView->model(), u"dirA"_s);
    const QModelIndex dirB = findDirIndex(m_treeView->model(), u"dirB"_s);
    expandWithParents(m_treeView, dirA);
    m_treeView->collapse(dirB);

    QVERIFY(isDirExpanded(u"dirA"_s));
    QVERIFY(!isDirExpanded(u"dirB"_s));

    // Filtering should expand matching branches without losing pre-filter state
    m_filterEdit->setText(u"beta"_s);
    QTRY_VERIFY(isDirExpanded(u"dirB"_s));

    // Additional keystrokes while already filtered must not overwrite pre-filter
    // state
    m_filterEdit->setText(u"beta.t"_s);
    QTRY_VERIFY(isDirExpanded(u"dirB"_s));

    // Clearing the filter should restore dirA expanded and dirB collapsed
    m_filterEdit->clear();
    QTRY_VERIFY(isDirExpanded(u"dirA"_s));
    QTRY_VERIFY(!isDirExpanded(u"dirB"_s));
}

void FileTreePluginTest::testSessionConfigSaveAndRestore()
{
    openTwoDirectoryFiles();

    const QModelIndex dirA = findDirIndex(m_treeView->model(), u"dirA"_s);
    const QModelIndex dirB = findDirIndex(m_treeView->model(), u"dirB"_s);
    expandWithParents(m_treeView, dirA);
    m_treeView->collapse(dirB);

    auto *sessionIface = qobject_cast<KTextEditor::SessionConfigInterface *>(m_app->pluginView(FileTreePlugin));
    QVERIFY(sessionIface);

    KConfig config(QString(), KConfig::SimpleConfig);
    KConfigGroup group(&config, u"FileTreeState"_s);
    sessionIface->writeSessionConfig(group);
    QVERIFY(group.hasKey(u"expanded"_s));

    // Flip tree state before restoring from session config
    m_treeView->collapse(dirA);
    expandWithParents(m_treeView, dirB);
    QVERIFY(!isDirExpanded(u"dirA"_s));
    QVERIFY(isDirExpanded(u"dirB"_s));

    sessionIface->readSessionConfig(group);
    QTRY_VERIFY(isDirExpanded(u"dirA"_s));
    QTRY_VERIFY(!isDirExpanded(u"dirB"_s));
}

void FileTreePluginTest::testSessionConfigSavesPreFilterState()
{
    openTwoDirectoryFiles();

    const QModelIndex dirA = findDirIndex(m_treeView->model(), u"dirA"_s);
    const QModelIndex dirB = findDirIndex(m_treeView->model(), u"dirB"_s);
    expandWithParents(m_treeView, dirA);
    m_treeView->collapse(dirB);

    // Filter expands dirB temporarily
    m_filterEdit->setText(u"beta"_s);
    QTRY_VERIFY(isDirExpanded(u"dirB"_s));

    auto *sessionIface = qobject_cast<KTextEditor::SessionConfigInterface *>(m_app->pluginView(FileTreePlugin));
    QVERIFY(sessionIface);

    KConfig config(QString(), KConfig::SimpleConfig);
    KConfigGroup group(&config, u"FileTreeFilteredState"_s);
    sessionIface->writeSessionConfig(group);

    // Clear filter and invert state, then restore saved config
    m_filterEdit->clear();
    QTRY_VERIFY(isDirExpanded(u"dirA"_s));

    m_treeView->collapse(findDirIndex(m_treeView->model(), u"dirA"_s));
    expandWithParents(m_treeView, findDirIndex(m_treeView->model(), u"dirB"_s));

    sessionIface->readSessionConfig(group);
    QTRY_VERIFY(isDirExpanded(u"dirA"_s));
    QTRY_VERIFY(!isDirExpanded(u"dirB"_s));
}

QTEST_MAIN(FileTreePluginTest)

#include "FileTreePluginTest.moc"
