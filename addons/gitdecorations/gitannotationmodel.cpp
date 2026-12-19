/*
    SPDX-FileCopyrightText: 2026 Leo Ruggeri <leo5t@yahoo.it>
    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "gitannotationmodel.h"

#include <QRegularExpression>
#include <QStringTokenizer>
#include <QVariant>

namespace
{
QString lineContent(QStringView diffLine)
{
    // Drop the +/- prefix, and the CR of files with CRLF line endings
    QStringView content = diffLine.mid(1);
    if (content.endsWith(u'\r')) {
        content.chop(1);
    }
    return content.toString();
}
}

GitAnnotationModel::GitAnnotationModel(QObject *parent)
    : KTextEditor::AnnotationModel()
{
    setParent(parent);
}

void GitAnnotationModel::setDiff(const QString &diff)
{
    m_lineChanges.clear();
    m_changes.clear();

    // @@ -oldStart[,oldCount] +newStart[,newCount] @@
    static const QRegularExpression hunkHeader(QStringLiteral(R"(^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@)"));

    // Lines of the current hunk not seen yet; the hunk ends when both reach 0. Counting them
    // (instead of looking at prefixes) keeps a removed "-- comment" line from passing as a "--- file" header.
    int oldRemaining = 0;
    int newRemaining = 0;
    // 0-based document line of the next added or context line, and the same in the old version
    int newLine = 0;
    int oldLine = 0;
    // The run of removed/added lines being collected
    Change current;

    auto flush = [this, &current, &newLine](bool followedByContext) {
        if (current.removedLines.isEmpty() && current.addedLines.isEmpty()) {
            return;
        }

        if (current.addedLines.isEmpty()) {
            // Pure deletion: mark the line after it, or at the end of a hunk the line before it
            if (followedByContext || newLine == 0) {
                current.startLine = newLine;
                m_lineChanges[newLine] |= ChangeType::RemovedBefore;
            } else {
                current.startLine = newLine - 1;
                m_lineChanges[newLine - 1] |= ChangeType::RemovedAfter;
            }
            current.endLine = current.startLine;
        } else {
            current.endLine = newLine - 1;
            if (current.removedLines.size() > current.addedLines.size()) {
                m_lineChanges[current.startLine] |= ChangeType::RemovedBefore;
            }
        }

        m_changes.push_back(std::move(current));
        current = {};
    };

    for (const QStringView line : QStringTokenizer{diff, u'\n'}) {
        if (oldRemaining == 0 && newRemaining == 0) {
            // Outside a hunk: file headers, or the next hunk's header
            const auto match = hunkHeader.matchView(line);
            if (match.hasMatch()) {
                const int oldStart = match.capturedView(1).toInt();
                oldRemaining = match.hasCaptured(2) ? match.capturedView(2).toInt() : 1;
                const int newStart = match.capturedView(3).toInt();
                newRemaining = match.hasCaptured(4) ? match.capturedView(4).toInt() : 1;
                // For an empty range git gives the line before it
                oldLine = oldRemaining == 0 ? oldStart : oldStart - 1;
                newLine = newRemaining == 0 ? newStart : newStart - 1;
            }
            continue;
        }

        // TODO: handle conflict markers

        if (line.startsWith(u'\\')) {
            // "\ No newline at end of file"
            continue;
        }

        if (line.startsWith(u'-')) {
            if (current.removedLines.isEmpty()) {
                current.oldStartLine = oldLine;
            }
            current.removedLines.push_back(lineContent(line));
            ++oldLine;
            --oldRemaining;
        } else if (line.startsWith(u'+')) {
            if (current.addedLines.isEmpty()) {
                current.startLine = newLine;
            }
            current.addedLines.push_back(lineContent(line));
            m_lineChanges[newLine] |= ChangeType::Modified;
            ++newLine;
            --newRemaining;
        } else {
            // Context line
            flush(true);
            ++newLine;
            ++oldLine;
            --oldRemaining;
            --newRemaining;
        }

        if (oldRemaining <= 0 && newRemaining <= 0) {
            flush(false);
            oldRemaining = newRemaining = 0;
        }
    }

    // A truncated diff
    flush(false);

    Q_EMIT reset();
}

QVariant GitAnnotationModel::data(int line, Qt::ItemDataRole role) const
{
    const auto it = m_lineChanges.constFind(line);
    if (it == m_lineChanges.constEnd()) {
        return {};
    }

    if (role == Qt::DisplayRole) {
        return QStringLiteral("M");
    }

    if (role == ChangeRole) {
        return static_cast<int>(it.value());
    }

    return {};
}

QList<GitAnnotationModel::Change> GitAnnotationModel::changesAt(int line) const
{
    QList<Change> changes;
    for (const auto &change : m_changes) {
        if (change.startLine <= line && line <= change.endLine) {
            changes.push_back(change);
        }
    }
    return changes;
}

#include "moc_gitannotationmodel.cpp"
