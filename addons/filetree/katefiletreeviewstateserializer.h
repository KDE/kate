/* This file is part of the KDE project
   SPDX-FileCopyrightText: 2026 Asit Raj

   SPDX-License-Identifier: LGPL-2.0-or-later
*/

#pragma once

#include <KViewStateSerializer>

class KateFileTreeViewStateSerializer : public KViewStateSerializer
{
    Q_OBJECT
public:
    explicit KateFileTreeViewStateSerializer(QObject *parent = nullptr);

protected:
    QModelIndex indexFromConfigString(const QAbstractItemModel *model, const QString &key) const override;
    QString indexToConfigString(const QModelIndex &index) const override;
};