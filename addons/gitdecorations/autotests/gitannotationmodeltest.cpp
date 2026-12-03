/*
    SPDX-FileCopyrightText: 2026 Waqar Ahmed <waqar.17a@gmail.com>
    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "gitannotationmodel.h"
#include "gitchangepopup.h"

#include <KTextEditor/Document>
#include <KTextEditor/Editor>
#include <KTextEditor/View>

#include <QFrame>
#include <QLabel>
#include <QObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTest>

using ChangeType = GitAnnotationModel::ChangeType;
using ChangeTypes = GitAnnotationModel::ChangeTypes;

class GitAnnotationModelTest : public QObject
{
    Q_OBJECT

private:
    static ChangeTypes flagsAt(const GitAnnotationModel &model, int line)
    {
        const QVariant value = model.data(line, GitAnnotationModel::ChangeRole);
        return value.isValid() ? ChangeTypes(value.toInt()) : ChangeTypes();
    }

    static QString header()
    {
        return QStringLiteral(
            "diff --git a/file.txt b/file.txt\n"
            "index 1111111..2222222 100644\n"
            "--- a/file.txt\n"
            "+++ b/file.txt\n");
    }

private Q_SLOTS:
    void modifiedLines();
    void moreRemovedThanAdded();
    void pureDeletionMarksNextLine();
    void deletionAtEndOfFile();
    void removedLineLookingLikeHeader();
    void hunksWithoutContext();
    void noNewlineMarkerAndCrlf();
    void lineWithTwoDeletions();
    void emptyDiffClearsChanges();
    void popupShowsChange();
};

void GitAnnotationModelTest::modifiedLines()
{
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -1,5 +1,5 @@\n"
                                   " a\n"
                                   " b\n"
                                   "-c\n"
                                   "+C\n"
                                   " d\n"
                                   " e\n"));

    QCOMPARE(flagsAt(model, 1), ChangeTypes());
    QCOMPARE(flagsAt(model, 2), ChangeTypes(ChangeType::Modified));
    QCOMPARE(flagsAt(model, 3), ChangeTypes());

    const auto changes = model.changesAt(2);
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes[0].startLine, 2);
    QCOMPARE(changes[0].endLine, 2);
    QCOMPARE(changes[0].removedLines, QStringList{QStringLiteral("c")});
    QCOMPARE(changes[0].addedLines, QStringList{QStringLiteral("C")});
    QVERIFY(model.changesAt(1).isEmpty());
}

void GitAnnotationModelTest::moreRemovedThanAdded()
{
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -1,4 +1,3 @@\n"
                                   " a\n"
                                   "-b\n"
                                   "-c\n"
                                   "+B\n"
                                   " d\n"));

    QCOMPARE(flagsAt(model, 1), ChangeTypes(ChangeType::Modified) | ChangeType::RemovedBefore);
    const auto changes = model.changesAt(1);
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes[0].removedLines, (QStringList{QStringLiteral("b"), QStringLiteral("c")}));
    QCOMPARE(changes[0].oldStartLine, 1);
    QCOMPARE(changes[0].addedLines, QStringList{QStringLiteral("B")});
}

void GitAnnotationModelTest::pureDeletionMarksNextLine()
{
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -1,4 +1,3 @@\n"
                                   " a\n"
                                   "-b\n"
                                   " c\n"
                                   " d\n"));

    QCOMPARE(flagsAt(model, 1), ChangeTypes(ChangeType::RemovedBefore));
    const auto changes = model.changesAt(1);
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes[0].removedLines, QStringList{QStringLiteral("b")});
    QVERIFY(changes[0].addedLines.isEmpty());
}

void GitAnnotationModelTest::deletionAtEndOfFile()
{
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -1,3 +1,2 @@\n"
                                   " a\n"
                                   " b\n"
                                   "-c\n"));

    QCOMPARE(flagsAt(model, 1), ChangeTypes(ChangeType::RemovedAfter));
    QCOMPARE(flagsAt(model, 2), ChangeTypes());
    QCOMPARE(model.changesAt(1).size(), 1);
}

void GitAnnotationModelTest::removedLineLookingLikeHeader()
{
    // A removed "-- comment" line shows up as "--- comment" in the diff
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -1,3 +1,2 @@\n"
                                   " a\n"
                                   "--- comment\n"
                                   " b\n"));

    QCOMPARE(flagsAt(model, 1), ChangeTypes(ChangeType::RemovedBefore));
    const auto changes = model.changesAt(1);
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes[0].removedLines, QStringList{QStringLiteral("-- comment")});
}

void GitAnnotationModelTest::hunksWithoutContext()
{
    // As produced by "git diff -U0"
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -2 +1,0 @@\n"
                                   "-b\n"
                                   "@@ -5 +4 @@\n"
                                   "-e\n"
                                   "+E\n"));

    // "b" was removed after line 1 (index 0)
    QCOMPARE(flagsAt(model, 0), ChangeTypes(ChangeType::RemovedAfter));
    QCOMPARE(model.changesAt(0).size(), 1);
    QCOMPARE(model.changesAt(0)[0].removedLines, QStringList{QStringLiteral("b")});

    QCOMPARE(flagsAt(model, 3), ChangeTypes(ChangeType::Modified));
    QCOMPARE(model.changesAt(3)[0].addedLines, QStringList{QStringLiteral("E")});
    QCOMPARE(model.changesAt(3)[0].oldStartLine, 4);
    QCOMPARE(model.changesAt(0)[0].oldStartLine, 1);
}

void GitAnnotationModelTest::noNewlineMarkerAndCrlf()
{
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -1,2 +1,2 @@\n"
                                   " a\r\n"
                                   "-b\r\n"
                                   "\\ No newline at end of file\n"
                                   "+B\r\n"
                                   "\\ No newline at end of file\n"));

    const auto changes = model.changesAt(1);
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes[0].removedLines, QStringList{QStringLiteral("b")});
    QCOMPARE(changes[0].addedLines, QStringList{QStringLiteral("B")});
}

void GitAnnotationModelTest::lineWithTwoDeletions()
{
    // "a" and "c" were removed around "b": both markers end up on "b"
    GitAnnotationModel model(nullptr);
    model.setDiff(header()
                  + QStringLiteral("@@ -1,3 +1,1 @@\n"
                                   "-a\n"
                                   " b\n"
                                   "-c\n"));

    QCOMPARE(flagsAt(model, 0), ChangeTypes(ChangeType::RemovedBefore) | ChangeType::RemovedAfter);
    const auto changes = model.changesAt(0);
    QCOMPARE(changes.size(), 2);
    QCOMPARE(changes[0].removedLines, QStringList{QStringLiteral("a")});
    QCOMPARE(changes[1].removedLines, QStringList{QStringLiteral("c")});
}

void GitAnnotationModelTest::emptyDiffClearsChanges()
{
    GitAnnotationModel model(nullptr);
    model.setDiff(header() + QStringLiteral("@@ -1 +1 @@\n-a\n+A\n"));
    QCOMPARE(model.changesAt(0).size(), 1);

    model.setDiff(QString());
    QVERIFY(model.changesAt(0).isEmpty());
    QCOMPARE(flagsAt(model, 0), ChangeTypes());
}

void GitAnnotationModelTest::popupShowsChange()
{
    std::unique_ptr<KTextEditor::Document> doc(KTextEditor::Editor::instance()->createDocument(nullptr));
    doc->setText(QStringLiteral("a\nB\nd\n"));
    std::unique_ptr<KTextEditor::View> view(doc->createView(nullptr));
    view->resize(600, 400);
    view->show();
    QVERIFY(QTest::qWaitForWindowExposed(view.get()));

    GitAnnotationModel model(nullptr);
    model.setDiff(header() + QStringLiteral("@@ -1,4 +1,3 @@\n a\n-b\n-c\n+B\n d\n"));
    showGitChangePopup(view.get(), 1, model.changesAt(1));

    QFrame *popup = nullptr;
    const auto frames = view->findChildren<QFrame *>(QString(), Qt::FindDirectChildrenOnly);
    for (auto *frame : frames) {
        if (frame->windowType() == Qt::Popup) {
            popup = frame;
        }
    }
    QVERIFY(popup);
    QVERIFY(popup->isVisible());
    auto *edit = popup->findChild<QPlainTextEdit *>();
    QVERIFY(edit);
    // The signs are in the gutter, not in the text
    QCOMPARE(edit->toPlainText(), QStringLiteral("b\nc\nB"));
    auto *title = popup->findChild<QLabel *>();
    QVERIFY(title);
    QCOMPARE(title->text(), QStringLiteral("Line 2: 2 lines removed, 1 line added"));
    // As wide as the view's text, not as narrow as the change
    QVERIFY(popup->width() > view->width() / 2);
    QVERIFY(popup->width() <= view->width());

    // Escape closes and deletes it
    QPointer<QFrame> guard(popup);
    QTest::keyClick(edit, Qt::Key_Escape);
    QTRY_VERIFY(!guard);
}

QTEST_MAIN(GitAnnotationModelTest)

#include "gitannotationmodeltest.moc"
