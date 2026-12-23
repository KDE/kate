/*
    SPDX-FileCopyrightText: 2021 Waqar Ahmed <waqar.17a@gmail.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/
#pragma once

#include "ce_endpoints.h"
#include <QObject>

class QNetworkAccessManager;
class QNetworkReply;

class CompilerExplorerSvc : public QObject
{
    Q_OBJECT
public:
    static CompilerExplorerSvc *instance();
    void sendRequest(CompilerExplorer::Endpoints endpoint, const QString &additional = QString());
    void compileRequest(const QString &endpoint, const QByteArray &obj);
    QNetworkReply *tooltipRequest(const QString &asmWord);

    ~CompilerExplorerSvc() override;

    static QJsonDocument getCompilationOptions(const QString &source,
                                               const QString &userArgs,
                                               bool isIntel,
                                               bool demangle,
                                               bool stripUnusedLabels,
                                               bool stripComments,
                                               bool stripLibFuncs);

    void changeUrl(const QString &newUrl);

private Q_SLOTS:
    void slotNetworkReply(QNetworkReply *reply);

Q_SIGNALS:
    void languages(const QByteArray &data);
    void compilers(const QByteArray &data);
    void asmResult(const QByteArray &data);

private:
    explicit CompilerExplorerSvc(QObject *parent = nullptr);
    QNetworkAccessManager *mgr;
    QString url;
};
