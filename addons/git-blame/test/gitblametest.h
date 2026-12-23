#pragma once

#include <QObject>

class GitBlameTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testBlameFiles();
};
