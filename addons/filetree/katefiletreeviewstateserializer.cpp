/* This file is part of the KDE project
   SPDX-FileCopyrightText: 2026 Asit Raj

   SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "katefiletreeviewstateserializer.h"
#include "katefiletreemodel.h"

#include <QAbstractItemModel>
#include <QModelIndex>
#include <QString>

KateFileTreeViewStateSerializer::KateFileTreeViewStateSerializer(QObject *parent)
    : KViewStateSerializer(parent)
{
}

QModelIndex KateFileTreeViewStateSerializer::indexFromConfigString(const QAbstractItemModel *model, const QString &key) const
{
    if (!model || key.isEmpty() || model->rowCount() == 0) {
        return {};
    }

    const QModelIndexList matches =
        model->match(model->index(0, 0), KateFileTreeModel::PathRole, key, 1, Qt::MatchExactly | Qt::MatchCaseSensitive | Qt::MatchRecursive);
    return matches.isEmpty() ? QModelIndex() : matches.constFirst();
}

QString KateFileTreeViewStateSerializer::indexToConfigString(const QModelIndex &index) const
{
    if (!index.isValid()) {
        return {};
    }

    return index.data(KateFileTreeModel::PathRole).toString();
}
#include "moc_katefiletreeviewstateserializer.cpp"
