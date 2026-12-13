/*
    SPDX-FileCopyrightText: 2019 Mark Nauwelaerts <mark.nauwelaerts@gmail.com>

    SPDX-License-Identifier: MIT
*/

#pragma once

#include "lspclientprotocol.h"

#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include <functional>
#include <optional>

#include <exec_utils.h>

namespace utils
{
// template helper
// function bind helpers
template<typename R, typename T, typename Tp, typename... Args>
inline std::function<R(Args...)> mem_fun(R (T::*pm)(Args...), Tp object)
{
    return [object, pm](Args... args) {
        return (object->*pm)(std::forward<Args>(args)...);
    };
}

template<typename R, typename T, typename Tp, typename... Args>
inline std::function<R(Args...)> mem_fun(R (T::*pm)(Args...) const, Tp object)
{
    return [object, pm](Args... args) {
        return (object->*pm)(std::forward<Args>(args)...);
    };
}

// prevent argument deduction
template<typename T>
struct identity {
    typedef T type;
};

} // namespace utils

static const int TIMEOUT_SHUTDOWN = 200;

template<typename T>
using ReplyHandler = std::function<void(const T &)>;

using ErrorReplyHandler = ReplyHandler<LSPResponseError>;
using DocumentSymbolsReplyHandler = ReplyHandler<std::list<LSPSymbolInformation>>;
using DocumentDefinitionReplyHandler = ReplyHandler<QList<LSPLocation>>;
using DocumentHighlightReplyHandler = ReplyHandler<QList<LSPDocumentHighlight>>;
using DocumentHoverReplyHandler = ReplyHandler<LSPHover>;
// 0: items, 1: associated req id or -1
using DocumentCompletionReplyHandler = ReplyHandler<std::pair<LSPCompletionBatch, int>>;
using DocumentCompletionResolveReplyHandler = ReplyHandler<LSPCompletionItem>;
using SignatureHelpReplyHandler = ReplyHandler<LSPSignatureHelp>;
using FormattingReplyHandler = ReplyHandler<QList<LSPTextEdit>>;
using CodeActionReplyHandler = ReplyHandler<QList<LSPCodeAction>>;
using WorkspaceEditReplyHandler = ReplyHandler<LSPWorkspaceEdit>;
using ApplyEditReplyHandler = ReplyHandler<LSPApplyWorkspaceEditResponse>;
using WorkspaceFoldersReplyHandler = ReplyHandler<QList<LSPWorkspaceFolder>>;
using SwitchSourceHeaderHandler = ReplyHandler<QUrl>;
using MemoryUsageHandler = ReplyHandler<QString>;
using ExpandMacroHandler = ReplyHandler<LSPExpandedMacro>;
using SemanticTokensDeltaReplyHandler = ReplyHandler<LSPSemanticTokensDelta>;
using WorkspaceSymbolsReplyHandler = ReplyHandler<std::vector<LSPSymbolInformation>>;
using SelectionRangeReplyHandler = ReplyHandler<QList<std::shared_ptr<LSPSelectionRange>>>;
using InlayHintsReplyHandler = ReplyHandler<std::vector<LSPInlayHint>>;
using ConfigurationReplyHandler = ReplyHandler<QList<QJsonValue>>;
using DiagnosticReplayHandler = ReplyHandler<LSPPullDiagnosticParams>;

class LSPClientPlugin;

struct LSPClientCapabilities {
    bool snippetSupport = false;
};

using FoldersType = std::optional<QList<LSPWorkspaceFolder>>;

// optionally adjust server provided/suggest trigger characters
struct TriggerCharactersOverride {
    QList<QChar> exclude;
    QList<QChar> include;
};

using PathMappingPtr = Utils::PathMappingPtr;

// collect additional tweaks into a helper struct to avoid ever growing parameter list
// (which then also needs to be duplicated in a few places)
struct ExtraServerConfig {
    FoldersType folders;
    LSPClientCapabilities caps;
    TriggerCharactersOverride completion;
    TriggerCharactersOverride signature;
    PathMappingPtr map;
    bool allowExperimental = false;
    QHash<QString, QString> environment;
};

class ILSPClientServer : public QObject
{
    Q_OBJECT
public:
    class RequestHandle
    {
        friend class ILSPClientServer;
        QPointer<ILSPClientServer> m_server;
        int m_id = -1;

    public:
        RequestHandle &cancel()
        {
            if (m_server) {
                m_server->cancel(m_id);
            }
            return *this;
        }

        bool empty() const
        {
            return m_id == -1;
        }
    };

    virtual int cancel(int id) = 0;

    virtual const LSPServerCapabilities &capabilities() const = 0;

    /**
     * Document Symbols request
     *
     * LSP: textDocument/documentSymbol
     *
     * ServerCapabilities:
     *
     * - documentSymbolProvider?: boolean
     */
    virtual RequestHandle
    documentSymbols(const QUrl &document, const QObject *context, const DocumentSymbolsReplyHandler &h, const ErrorReplyHandler &eh = nullptr) = 0;
    /**
     * Goto Definition request
     *
     * LSP: textDocument/definition
     *
     * ServerCapabilities:
     *
     * - definitionProvider?: boolean
     */
    virtual RequestHandle documentDefinition(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) = 0;
    /**
     * Goto Declaration request
     *
     * LSP: textDocument/declaration
     *
     * ServerCapabilities:
     *
     * - declarationProvider?: boolean
     */
    virtual RequestHandle
    documentDeclaration(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) = 0;
    /**
     * Goto Implementation request
     *
     * LSP: textDocument/implementation
     *
     * ServerCapabilities:
     *
     * - implementationProvider?: boolean
     */
    virtual RequestHandle
    documentImplementation(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) = 0;
    /**
     * Goto Type Definition request
     *
     * LSP: textDocument/typeDefinition
     *
     * ServerCapabilities:
     *
     * - typeDefinitionProvider?: boolean
     */
    virtual RequestHandle
    documentTypeDefinition(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) = 0;
    /**
     * Document Highlights request
     *
     * LSP: textDocument/documentHighlight
     *
     * ServerCapabilities:
     *
     * - documentHighlightProvider?: boolean
     */
    virtual RequestHandle documentHighlight(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentHighlightReplyHandler &h) = 0;
    /**
     * Hover request
     *
     * LSP: textDocument/hover
     *
     * ServerCapabilities:
     *
     * - hoverProvider?: boolean
     */
    virtual RequestHandle documentHover(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentHoverReplyHandler &h) = 0;
    /**
     * Find References request
     *
     * LSP: textDocument/references
     *
     * ServerCapabilities:
     *
     * - referencesProvider?: boolean
     */
    virtual RequestHandle
    documentReferences(const QUrl &document, const LSPPosition &pos, bool decl, const QObject *context, const DocumentDefinitionReplyHandler &h) = 0;
    /**
     * Signature Help request
     *
     * LSP: textDocument/signatureHelp
     *
     * ServerCapabilities:
     *
     * - signatureHelpProvider?: SignatureHelpOptions
     */
    virtual RequestHandle signatureHelp(const QUrl &document, const LSPPosition &pos, const QObject *context, const SignatureHelpReplyHandler &h) = 0;
    /**
     * Selection Range request
     *
     * LSP: textDocument/selectionRange
     *
     * ServerCapabilities:
     *
     * - selectionRangeProvider?: boolean
     */
    virtual RequestHandle
    selectionRange(const QUrl &document, const QList<LSPPosition> &positions, const QObject *context, const SelectionRangeReplyHandler &h) = 0;

    /**
     * Workspace Symbols request
     *
     * LSP: workspace/symbol
     *
     * ServerCapabilities:
     *
     * - workspaceSymbolProvider?: boolean
     */
    virtual RequestHandle workspaceSymbol(const QString &symbol, const QObject *context, const WorkspaceSymbolsReplyHandler &h) = 0;

    /**
     * Rename request
     *
     * LSP: textDocument/rename
     *
     * ServerCapabilities:
     *
     * - renameProvider?: boolean
     */
    virtual RequestHandle
    documentRename(const QUrl &document, const LSPPosition &pos, const QString &newName, const QObject *context, const WorkspaceEditReplyHandler &h) = 0;
    /**
     * Semantic Tokens (Full) request
     *
     * LSP:
     *
     * - textDocument/semanticTokens/full
     * - textDocument/semanticTokens/full/delta
     * - textDocument/semanticTokens/range
     *
     * ServerCapabilities:
     *
     * - semanticTokensProvider?.full?: boolean
     * - semanticTokensProvider?.fullDelta?: boolean
     * - semanticTokensProvider?.range?: boolean
     */
    virtual RequestHandle
    documentSemanticTokensFull(const QUrl &document, const QString &requestId, const QObject *context, const SemanticTokensDeltaReplyHandler &h) = 0;

    /**
     * Semantic Tokens (Full Delta) request
     *
     * LSP:
     *
     * - textDocument/semanticTokens/full
     * - textDocument/semanticTokens/full/delta
     * - textDocument/semanticTokens/range
     *
     * ServerCapabilities:
     *
     * - semanticTokensProvider?.full?: boolean
     * - semanticTokensProvider?.fullDelta?: boolean
     * - semanticTokensProvider?.range?: boolean
     */
    virtual RequestHandle
    documentSemanticTokensFullDelta(const QUrl &document, const QString &requestId, const QObject *context, const SemanticTokensDeltaReplyHandler &h) = 0;
    /**
     * Semantic Tokens (Range) request
     *
     * LSP:
     *
     * - textDocument/semanticTokens/full
     * - textDocument/semanticTokens/full/delta
     * - textDocument/semanticTokens/range
     *
     * ServerCapabilities:
     *
     * - semanticTokensProvider?.full?: boolean
     * - semanticTokensProvider?.fullDelta?: boolean
     * - semanticTokensProvider?.range?: boolean
     */
    virtual RequestHandle
    documentSemanticTokensRange(const QUrl &document, const LSPRange &range, const QObject *context, const SemanticTokensDeltaReplyHandler &h) = 0;
    /**
     * Completion request
     *
     * LSP: textDocument/completion
     *
     * ServerCapabilities: completionProvider
     *
     * Handlers may be called more than once.
     */
    virtual RequestHandle documentCompletion(const QUrl &document,
                                             const LSPPosition &pos,
                                             const QObject *context,
                                             const DocumentCompletionReplyHandler &h,
                                             const ErrorReplyHandler &eh = nullptr) = 0;
    /**
     * Completion Item Resolve request
     *
     * LSP: completionItem/resolve
     *
     * ServerCapabilities: completionProvider
     *
     * Handlers may be called more than once.
     */
    virtual RequestHandle documentCompletionResolve(const LSPCompletionItem &c, const QObject *context, const DocumentCompletionResolveReplyHandler &h) = 0;
    /**
     * Code Action request
     *
     * LSP: textDocument/codeAction
     *
     * ServerCapabilities: codeActionProvider
     *
     * Handlers may be called more than once.
     */
    virtual RequestHandle documentCodeAction(const QUrl &document,
                                             const LSPRange &range,
                                             const QList<QString> &kinds,
                                             QList<LSPDiagnostic> diagnostics,
                                             const QObject *context,
                                             const CodeActionReplyHandler &h,
                                             const ErrorReplyHandler &eh = nullptr) = 0;

    /**
     * Document Formatting request
     *
     * LSP: textDocument/formatting
     *
     * ServerCapabilities:
     *
     * - documentFormattingProvider?: boolean
     */
    virtual RequestHandle
    documentFormatting(const QUrl &document, const LSPFormattingOptions &options, const QObject *context, const FormattingReplyHandler &h) = 0;
    /**
     * Document Range Formatting request
     *
     * LSP: textDocument/rangeFormatting
     *
     * ServerCapabilities:
     *
     * - documentRangeFormattingProvider?: boolean
     */
    virtual RequestHandle documentRangeFormatting(const QUrl &document,
                                                  const LSPRange &range,
                                                  const LSPFormattingOptions &options,
                                                  const QObject *context,
                                                  const FormattingReplyHandler &h) = 0;
    /**
     * Document on Type Formatting request
     *
     * LSP: textDocument/onTypeFormatting
     *
     * ServerCapabilities:
     *
     * - documentOnTypeFormattingProvider?: boolean
     */
    virtual RequestHandle documentOnTypeFormatting(const QUrl &document,
                                                   const LSPPosition &pos,
                                                   QChar lastChar,
                                                   const LSPFormattingOptions &options,
                                                   const QObject *context,
                                                   const FormattingReplyHandler &h) = 0;
    /**
     * Document Diagnostics request
     *
     * LSP: textDocument/diagnostic
     *
     * ServerCapabilities:
     *
     * - diagnosticProvider?
     *
     * Handlers may be called more than once.
     */
    virtual RequestHandle
    documentDiagnostic(const QUrl &document, const QObject *context, const DiagnosticReplayHandler &h, const ErrorReplyHandler &eh = nullptr) = 0;
    /**
     * Inlay Hints request
     *
     * LSP: textDocument/inlayHint
     *
     * ServerCapabilities:
     *
     * - inlayHintProvider?
     *
     * Handlers may be called more than once.
     */
    virtual RequestHandle documentInlayHint(const QUrl &document,
                                            const LSPRange &range,
                                            const QObject *context,
                                            const InlayHintsReplyHandler &h,
                                            const ErrorReplyHandler &eh = nullptr) = 0;

    // clangd specific
    /**
     * Lets editors switch between the main source file (*.cpp) and header (*.h).
     *
     * LSP: textDocument/switchSourceHeader
     *
     * ServerCapabilities: None
     *
     * If the corresponding file can’t be determined, "" is returned.
     */
    virtual RequestHandle clangdSwitchSourceHeader(const QUrl &document, const QObject *context, const SwitchSourceHeaderHandler &h) = 0;
    /**
     * Get clangd memory usage
     *
     * LSP: $/memoryUsage
     *
     * ServerCapabilities: memoryUsageProvider : bool
     */
    virtual RequestHandle clangdMemoryUsage(const QObject *context, const MemoryUsageHandler &h) = 0;

    // rust-analyzer specific
    /**
     * Expands macro call at a given position.
     *
     * LSP: rust-analyzer/expandMacro
     *
     * ServerCapabilities: None
     */
    virtual RequestHandle rustAnalyzerExpandMacro(const QObject *context, const QUrl &document, const LSPPosition &pos, const ExpandMacroHandler &h) = 0;

    // sync
    /**
     * DidOpenTextDocument notification
     *
     * LSP: textDocument/didOpen
     *
     * ServerCapabilities: mandatory
     */
    virtual void didOpen(const QUrl &document, int version, const QString &langId, const QString &text) = 0;
    /**
     * DidChangeTextDocument notification
     *
     * LSP: textDocument/didChange
     *
     * ServerCapabilities: mandatory
     *
     * Only 1 of text or changes should be non-empty and is considered
     */
    virtual void didChange(const QUrl &document, int version, const QString &text, const QList<LSPTextDocumentContentChangeEvent> &changes = {}) = 0;
    /**
     * DidSaveTextDocument notification
     *
     * LSP: textDocument/didSave
     *
     * ServerCapabilities: textDocumentSync?.willSave?: bool
     *
     * If the server do not require to include text, pass an empty object.
     */
    virtual void didSave(const QUrl &document, const QString &text) = 0;
    /**
     * Execute a command
     *
     * LSP: workspace/executeCommand
     *
     * ServerCapabilities: executeCommandProvider?: ExecuteCommandOptions
     */
    virtual void executeCommand(const LSPCommand &command) = 0;

Q_SIGNALS:
    // void showMessage(const LSPShowMessageParams &);
    // void logMessage(const LSPLogMessageParams &);
    void publishDiagnostics(const LSPPublishDiagnosticsParams &);
    // void workDoneProgress(const LSPWorkDoneProgressParams &);

    // request = signal
    void applyEdit(const LSPApplyWorkspaceEditParams &req, const ApplyEditReplyHandler &h, bool &handled);
    // void workspaceFolders(const WorkspaceFoldersReplyHandler &h, bool &handled);
    // void configuration(const LSPConfigurationParams &params, const ConfigurationReplyHandler &h, bool &handled);
    // void showDocument(const LSPLocation &location, bool &handled);
    // void showMessageRequest(const LSPShowMessageParams &message,
    //                         const QList<LSPMessageRequestAction> &actions,
    //                         const std::function<void()> chooseNothing,
    //                         bool &handled);

protected:
    static void setRequestHandleServer(RequestHandle &handle, ILSPClientServer *server)
    {
        handle.m_server = server;
    }

    static void setRequestHandleId(RequestHandle &handle, int id)
    {
        handle.m_id = id;
    }
};

class LSPClientServer : public ILSPClientServer
{
    Q_OBJECT

public:
    enum class State {
        None,
        Started,
        Running,
        Shutdown
    };

    class LSPClientServerPrivate;

    LSPClientServer(const QStringList &server,
                    const QUrl &root,
                    const QString &langId = QString(),
                    const QString &toolId = QString(),
                    const QJsonValue &init = QJsonValue(),
                    const ExtraServerConfig = {});
    ~LSPClientServer() override;

    // server management
    // request start
    bool start(bool forwardStdError);
    // request shutdown/stop
    // if to_xxx >= 0 -> send signal if not exit'ed after timeout
    void stop(int to_term_ms, int to_kill_ms);
    int cancel(int id) override;

    // properties
    const QStringList &cmdline() const;
    const QUrl &root() const;
    const QString &langId() const;
    const QString &toolId() const;
    const LSPServerId &instanceId() const;
    State state() const;
    Q_SIGNAL void stateChanged(LSPClientServer *server);

    // extra out-of-band data
    Q_SIGNAL void extraData(LSPClientServer *server, QByteArray payload);

    const LSPServerCapabilities &capabilities() const override;

    PathMappingPtr pathMapping() const;
    QUrl mapPath(const QUrl &url, bool fromLocal) const;

    // language
    RequestHandle
    documentSymbols(const QUrl &document, const QObject *context, const DocumentSymbolsReplyHandler &h, const ErrorReplyHandler &eh = nullptr) override;
    RequestHandle documentDefinition(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override;
    RequestHandle documentDeclaration(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override;
    RequestHandle
    documentTypeDefinition(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override;
    RequestHandle
    documentImplementation(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override;
    RequestHandle documentHighlight(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentHighlightReplyHandler &h) override;
    RequestHandle documentHover(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentHoverReplyHandler &h) override;
    RequestHandle
    documentReferences(const QUrl &document, const LSPPosition &pos, bool decl, const QObject *context, const DocumentDefinitionReplyHandler &h) override;
    RequestHandle documentCompletion(const QUrl &document,
                                     const LSPPosition &pos,
                                     const QObject *context,
                                     const DocumentCompletionReplyHandler &h,
                                     const ErrorReplyHandler &eh = nullptr) override;
    RequestHandle documentCompletionResolve(const LSPCompletionItem &c, const QObject *context, const DocumentCompletionResolveReplyHandler &h) override;
    RequestHandle signatureHelp(const QUrl &document, const LSPPosition &pos, const QObject *context, const SignatureHelpReplyHandler &h) override;
    RequestHandle
    selectionRange(const QUrl &document, const QList<LSPPosition> &positions, const QObject *context, const SelectionRangeReplyHandler &h) override;
    // clangd specific
    RequestHandle clangdSwitchSourceHeader(const QUrl &document, const QObject *context, const SwitchSourceHeaderHandler &h) override;
    RequestHandle clangdMemoryUsage(const QObject *context, const MemoryUsageHandler &h) override;

    RequestHandle
    documentFormatting(const QUrl &document, const LSPFormattingOptions &options, const QObject *context, const FormattingReplyHandler &h) override;
    RequestHandle documentRangeFormatting(const QUrl &document,
                                          const LSPRange &range,
                                          const LSPFormattingOptions &options,
                                          const QObject *context,
                                          const FormattingReplyHandler &h) override;
    RequestHandle documentOnTypeFormatting(const QUrl &document,
                                           const LSPPosition &pos,
                                           QChar lastChar,
                                           const LSPFormattingOptions &options,
                                           const QObject *context,
                                           const FormattingReplyHandler &h) override;
    RequestHandle
    documentRename(const QUrl &document, const LSPPosition &pos, const QString &newName, const QObject *context, const WorkspaceEditReplyHandler &h) override;

    RequestHandle documentCodeAction(const QUrl &document,
                                     const LSPRange &range,
                                     const QList<QString> &kinds,
                                     QList<LSPDiagnostic> diagnostics,
                                     const QObject *context,
                                     const CodeActionReplyHandler &h,
                                     const ErrorReplyHandler &eh = nullptr) override;

    RequestHandle
    documentSemanticTokensFull(const QUrl &document, const QString &requestId, const QObject *context, const SemanticTokensDeltaReplyHandler &h) override;

    RequestHandle
    documentSemanticTokensFullDelta(const QUrl &document, const QString &requestId, const QObject *context, const SemanticTokensDeltaReplyHandler &h) override;

    RequestHandle
    documentSemanticTokensRange(const QUrl &document, const LSPRange &range, const QObject *context, const SemanticTokensDeltaReplyHandler &h) override;

    RequestHandle documentInlayHint(const QUrl &document,
                                    const LSPRange &range,
                                    const QObject *context,
                                    const InlayHintsReplyHandler &h,
                                    const ErrorReplyHandler &eh = nullptr) override;

    RequestHandle
    documentDiagnostic(const QUrl &document, const QObject *context, const DiagnosticReplayHandler &h, const ErrorReplyHandler &eh = nullptr) override;

    void executeCommand(const LSPCommand &command) override;

    // rust-analyzer specific
    RequestHandle rustAnalyzerExpandMacro(const QObject *context, const QUrl &document, const LSPPosition &pos, const ExpandMacroHandler &h) override;

    // sync
    void didOpen(const QUrl &document, int version, const QString &langId, const QString &text) override;
    // only 1 of text or changes should be non-empty and is considered
    void didChange(const QUrl &document, int version, const QString &text, const QList<LSPTextDocumentContentChangeEvent> &changes = {}) override;
    void didSave(const QUrl &document, const QString &text) override;
    /**
     * DidCloseTextDocument notification
     *
     * LSP: textDocument/didClose
     *
     * ServerCapabilities: mandatory
     */
    void didClose(const QUrl &document);

    // workspace
    void didChangeConfiguration(const QJsonValue &settings);
    void didChangeWorkspaceFolders(const QList<LSPWorkspaceFolder> &added, const QList<LSPWorkspaceFolder> &removed);
    RequestHandle workspaceSymbol(const QString &symbol, const QObject *context, const WorkspaceSymbolsReplyHandler &h) override;

    // notification = signal
Q_SIGNALS:
    void showMessage(const LSPShowMessageParams &);
    void logMessage(const LSPLogMessageParams &);
    void workDoneProgress(const LSPWorkDoneProgressParams &);

    // request = signal
    void workspaceFolders(const WorkspaceFoldersReplyHandler &h, bool &handled);
    void configuration(const LSPConfigurationParams &params, const ConfigurationReplyHandler &h, bool &handled);
    void showDocument(const LSPLocation &location, bool &handled);
    void showMessageRequest(const LSPShowMessageParams &message,
                            const QList<LSPMessageRequestAction> &actions,
                            const std::function<void()> chooseNothing,
                            bool &handled);

private:
    // pimpl data holder
    LSPClientServerPrivate *const d;
};
