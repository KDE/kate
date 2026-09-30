/* This file is part of the KDE project
 *
 *  SPDX-License-Identifier: LGPL-2.0-or-later
 */

#pragma once

#include <QObject>

class KateFileTreeModel;
class ResultNode;

class FileTreeModelTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init();
    void cleanup();
    void initTestCase();
    void cleanupTestCase();

    void basic();

    void buildTree_data();
    void buildTree();
    void buildTreeFullPath_data();
    void buildTreeFullPath();
    void buildTreeBatch_data();
    void buildTreeBatch();
    void buildTreeBatchPrefill_data();
    void buildTreeBatchPrefill();

    void listMode_data();
    void listMode();

    void deleteDocument_data();
    void deleteDocument();
    void deleteDocumentBatch_data();
    void deleteDocumentBatch();

    void rename_data();
    void rename();

    void contextMenuEntriesDescribed();

private:
    void walkTree(KateFileTreeModel &model, const QModelIndex &i, ResultNode &node);
};
