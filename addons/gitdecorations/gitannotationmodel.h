/*
    SPDX-FileCopyrightText: 2026 Leo Ruggeri <leo5t@yahoo.it>
    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#pragma once

#include <KTextEditor/AnnotationInterface>

#include <QHash>
#include <QList>
#include <QStringList>

class GitAnnotationModel : public KTextEditor::AnnotationModel
{
    Q_OBJECT

public:
    enum class ChangeType {
        None = 0,
        Modified = 1 << 0,
        RemovedAfter = 1 << 1,
        RemovedBefore = 1 << 2
    };

    Q_DECLARE_FLAGS(ChangeTypes, ChangeType)

    /**
     * One run of removed and/or added lines from the diff.
     * startLine..endLine (0-based, inclusive) are the document lines it covers: the added lines,
     * or for a pure deletion the single line that carries the removed marker.
     * oldStartLine is the 0-based line of the first removed line in the old version, -1 if nothing was removed.
     */
    struct Change {
        int startLine = -1;
        int endLine = -1;
        int oldStartLine = -1;
        QStringList removedLines;
        QStringList addedLines;
    };

    static constexpr Qt::ItemDataRole ChangeRole = static_cast<Qt::ItemDataRole>(Qt::UserRole + 1);

    explicit GitAnnotationModel(QObject *parent);

    /** Set the output of "git diff" for a single file */
    void setDiff(const QString &diff);
    QVariant data(int line, Qt::ItemDataRole role) const override;

    /** The changes whose markers are drawn on @p line */
    [[nodiscard]] QList<Change> changesAt(int line) const;

private:
    QHash<int, ChangeTypes> m_lineChanges;
    QList<Change> m_changes;
};

Q_DECLARE_OPERATORS_FOR_FLAGS(GitAnnotationModel::ChangeTypes)
