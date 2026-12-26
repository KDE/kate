#include "diffwidget_tests.h"
#include "diffwidget.h"
#include "gitdiff.h"

#include <QMenu>
#include <QScrollBar>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTextBlock>

#include <memory>

QTEST_MAIN(DiffWidgetTests)

bool operator==(DiffWidget::ChangePair l, DiffWidget::ChangePair r)
{
    return l.left.pos == r.left.pos && l.left.len == r.left.len && l.right.pos == r.right.pos && l.right.len == r.right.len;
}

namespace QTest
{
template<>
char *toString(const DiffWidget::ChangePair &p)
{
    char buf[256]{};
    int out = std::snprintf(buf, 255, "{{%lld -> %lld} -- {%lld -> %lld}}", p.left.pos, p.left.len, p.right.pos, p.right.len);
    buf[out] = 0;
    return qstrdup(buf);
}
}

void DiffWidgetTests::initTestCase()
{
    // changing the diff style writes the config
    QStandardPaths::setTestModeEnabled(true);
}

void DiffWidgetTests::test_scrollbarAtTopOnOpen()
{
    QFile f(QStringLiteral(":/katetest/test.diff"));
    QVERIFY(f.open(QFile::ReadOnly));
    const QByteArray diff = f.readAll();

    DiffWidget dw(DiffParams{});
    dw.show();
    dw.m_style = SideBySide;

    dw.openDiff(diff);

    qApp->processEvents();

    // Test not empty
    QVERIFY(!dw.m_left->document()->isEmpty());
    QVERIFY(!dw.m_right->document()->isEmpty());

    // Scrollbar should be at the top
    QCOMPARE(dw.m_left->verticalScrollBar()->value(), 0);
    QCOMPARE(dw.m_right->verticalScrollBar()->value(), 0);

    // Clear
    dw.clearData();
    // After clear both should be empty
    QVERIFY(dw.m_left->document()->isEmpty());
    QVERIFY(dw.m_right->document()->isEmpty());

    // Change to unified
    dw.m_style = Unified;
    dw.openDiff(diff);
    qApp->processEvents();

    QVERIFY(!dw.m_left->document()->isEmpty());
    QVERIFY(dw.m_right->document()->isEmpty()); // In Unified, right is empty

    QCOMPARE(dw.m_left->verticalScrollBar()->value(), 0);
}

void DiffWidgetTests::test_inlineDiff_data()
{
    QTest::addColumn<QString>("left");
    QTest::addColumn<QString>("right");
    QTest::addColumn<DiffWidget::ChangePair>("expected");

    using ChangePair = DiffWidget::ChangePair;

    QTest::addRow("1") << QStringLiteral("asdCat") << QStringLiteral("xzCat") << ChangePair{.left = {.pos = 0, .len = 3}, .right = {.pos = 0, .len = 2}};
    QTest::addRow("2") << QStringLiteral("hello") << QStringLiteral("hello") << ChangePair{.left = {.pos = 5, .len = 0}, .right = {.pos = 5, .len = 0}};
    QTest::addRow("3") << QStringLiteral("") << QStringLiteral("") << ChangePair{};
    QTest::addRow("4") << QStringLiteral("c") << QStringLiteral("cat") << ChangePair{.left = {.pos = 1, .len = 0}, .right = {.pos = 1, .len = 2}};
    QTest::addRow("5") << QStringLiteral("a b c") << QStringLiteral("a d e") << ChangePair{.left = {.pos = 2, .len = 3}, .right = {.pos = 2, .len = 3}};
    QTest::addRow("6") << QString() << QString() << ChangePair{};
}

void DiffWidgetTests::test_inlineDiff()
{
    QFETCH(QString, left);
    QFETCH(QString, right);
    QFETCH(DiffWidget::ChangePair, expected);

    QCOMPARE(DiffWidget::inlineDiff(left, right), expected);
    // qDebug() << result.left.pos << result.left.len << result.right.pos << result.right.len;
}

void DiffWidgetTests::test_editLineInMultiFileDiff_data()
{
    QTest::addColumn<int>("style");
    QTest::addRow("side by side") << int(SideBySide);
    QTest::addRow("unified") << int(Unified);
}

void DiffWidgetTests::test_editLineInMultiFileDiff()
{
    QFETCH(int, style);

    // what GitWidget shows for "Show All" of the modified files: no file in the params, only the repository
    const QByteArray diff =
        "diff --git a/first.cpp b/first.cpp\n"
        "index 1111111..2222222 100644\n"
        "--- a/first.cpp\n"
        "+++ b/first.cpp\n"
        "@@ -1,2 +1,2 @@\n"
        " int a;\n"
        "-int b;\n"
        "+int c;\n"
        "diff --git a/dir/second.cpp b/dir/second.cpp\n"
        "index 3333333..4444444 100644\n"
        "--- a/dir/second.cpp\n"
        "+++ b/dir/second.cpp\n"
        "@@ -10,2 +10,3 @@\n"
        " int x;\n"
        "+int added;\n"
        " int y;\n";

    DiffParams params;
    params.workingDir = QStringLiteral("/repo/");
    params.flags.setFlag(DiffParams::ShowEditRightSide, true);
    params.flags.setFlag(DiffParams::ShowFileName, true);
    DiffWidget dw(params);
    dw.openDiff(diff);
    dw.handleStyleChange(style);

    // edit the added line of the second file, it is shown in the right editor side by side and in the left one unified
    DiffEditor *editor = style == SideBySide ? dw.m_right : dw.m_left;
    const QTextBlock block = editor->document()->find(QStringLiteral("int added;")).block();
    QVERIFY(block.isValid());
    editor->setTextCursor(QTextCursor(block));

    const std::unique_ptr<QMenu> menu(editor->createContextMenu());
    const auto actions = menu->actions();
    const auto editLine = std::find_if(actions.cbegin(), actions.cend(), [](QAction *action) {
        return action->text() == QLatin1String("Edit Line");
    });
    QVERIFY(editLine != actions.cend());
    QVERIFY((*editLine)->isEnabled());

    QSignalSpy openRequests(&dw, &DiffWidget::openFileRequested);
    (*editLine)->trigger();
    QCOMPARE(openRequests.size(), 1);
    QCOMPARE(openRequests.at(0).at(0).toString(), QStringLiteral("/repo/dir/second.cpp"));
    QCOMPARE(openRequests.at(0).at(1).toInt(), 11);
}

void DiffWidgetTests::test_quotedDiffParsing()
{
    const QByteArray diff =
        "diff --git \"a/foo bar.cpp\" \"b/foo bar.cpp\"\n"
        "index 1234..5678 100644\n"
        "--- \"a/foo bar.cpp\"\n"
        "+++ \"b/foo bar.cpp\"\n"
        "@@ -1,2 +1,2 @@\n"
        " hello\n"
        "-world\n"
        "+kate\n";

    DiffParams params;
    params.flags = DiffParams::ShowFileName;
    DiffWidget dw(params);
    dw.show();
    dw.m_style = SideBySide;
    dw.openDiff(diff);

    QCOMPARE(dw.m_style, SideBySide);
    QVERIFY(!dw.m_left->document()->isEmpty());
    QVERIFY(!dw.m_right->document()->isEmpty());

    const auto fileNameLines = dw.fileNameLines();
    QCOMPARE(fileNameLines.size(), std::size_t(1));
    QCOMPARE(fileNameLines[0], 0);
    QCOMPARE(dw.m_left->document()->findBlockByNumber(0).text(), QStringLiteral("foo bar.cpp"));
    QCOMPARE(dw.m_right->document()->findBlockByNumber(0).text(), QStringLiteral("foo bar.cpp"));

    const QByteArray edgeDiff =
        "--- select 1\n"
        "+++ not a header\n"
        "diff --git a/\"\\303\\251.cpp\" b/\"\\303\\251.cpp\"\n"
        "--- /dev/null\n"
        "+++ \"b/\\303\\251.cpp\"\n"
        "@@ -0,0 +1,1 @@\n"
        "+hi\n";
    DiffWidget edgeDw(params);
    edgeDw.show();
    edgeDw.m_style = SideBySide;
    edgeDw.openDiff(edgeDiff);
    const auto edgeLines = edgeDw.fileNameLines();
    QCOMPARE(edgeLines.size(), std::size_t(1));
    QVERIFY(edgeDw.m_right->document()->findBlockByNumber(edgeLines[0]).text().contains(QStringLiteral("\u00e9.cpp")));

    const QByteArray tsDiff =
        "--- old.cpp\t2026-01-01 00:00:00 +0000\n"
        "+++ /dev/null\n"
        "@@ -1,1 +0,0 @@\n"
        "-bye\n";
    DiffWidget tsDw(params);
    tsDw.show();
    tsDw.m_style = SideBySide;
    tsDw.openDiff(tsDiff);
    const auto tsLines = tsDw.fileNameLines();
    QCOMPARE(tsLines.size(), std::size_t(1));
    QVERIFY(tsDw.m_left->document()->findBlockByNumber(tsLines[0]).text().contains(QStringLiteral("old.cpp")));

    VcsDiff vcsDiff;
    vcsDiff.setDiff(QStringLiteral("diff --git a/\"foo \\\"bar\\\".cpp\" b/\"foo \\\"bar\\\".cpp\"\n"
                                   "new file mode 100644\n"
                                   "index 0000000..1234567\n"
                                   "--- /dev/null\n"
                                   "+++ \"b/foo \\\"bar\\\".cpp\"\n"
                                   "@@ -0,0 +1,2 @@\n"
                                   "+hello\n"
                                   "--- select 1\n"));
    const QString sub = vcsDiff.subDiff(6, 6).diff();
    QVERIFY(sub.contains(QStringLiteral("--- /dev/null\n")));
    QVERIFY(!sub.contains(QStringLiteral("--- a//dev/null")));
    QVERIFY(sub.contains(QStringLiteral("+++ \"b/foo \\\"bar\\\".cpp\"\n")));

    VcsDiff utf8Diff;
    utf8Diff.setDiff(QStringLiteral("--- /dev/null\n+++ \"b/\\303\\251.cpp\"\n@@ -0,0 +1,1 @@\n+hi\n"));
    QVERIFY(utf8Diff.subDiff(3, 3).diff().contains(QStringLiteral("+++ \"b/\\303\\251.cpp\"\n")));
}

#include "moc_diffwidget_tests.cpp"
