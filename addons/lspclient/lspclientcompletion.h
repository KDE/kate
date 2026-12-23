/*
    SPDX-FileCopyrightText: 2019 Mark Nauwelaerts <mark.nauwelaerts@gmail.com>

    SPDX-License-Identifier: MIT
*/

#pragma once

#include <KTextEditor/CodeCompletionModel>
#include <KTextEditor/CodeCompletionModelControllerInterface>

class LSPClientServerManager;
class LSPProxyServer;

class LSPClientCompletion : public KTextEditor::CodeCompletionModel, public KTextEditor::CodeCompletionModelControllerInterface
{
    Q_OBJECT

    Q_INTERFACES(KTextEditor::CodeCompletionModelControllerInterface)

public:
    // implementation factory method
    static LSPClientCompletion *new_(std::shared_ptr<LSPClientServerManager> manager);

    LSPClientCompletion(QObject *parent)
        : KTextEditor::CodeCompletionModel(parent)
    {
    }

    virtual void setServer(std::shared_ptr<LSPProxyServer> server) = 0;
    virtual void setSelectedDocumentation(bool) = 0;
    virtual void setSignatureHelp(bool) = 0;
    virtual void setCompleteParens(bool) = 0;
    virtual void setAutoImport(bool) = 0;
    virtual void setShowCompletion(bool) = 0;
};
