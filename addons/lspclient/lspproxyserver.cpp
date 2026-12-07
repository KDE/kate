/**
 * Description: LSP server group
 *
 * SPDX-FileCopyrightText: 2026 Héctor Mesa Jiménez <wmj.py@gmx.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include "lspclient_debug.h"
#include "lspclientprotocol.h"

#include <utility>
#include <vector>

#include "lspproxyserver.h"

static constexpr char PARCEL_PROVIDER[] = "_parcel_provider";

struct ReqInfo {
    int request;
    int order;
};

const ErrorReplyHandler make_error_handler(const ErrorReplyHandler &eh, std::function<ReqInfo(bool)> removeHandler)
{
    return [removeHandler, eh](const auto &response) {
        /* ReqInfo = */ removeHandler(false);
        if (eh) {
            eh(response);
        }
    };
}

template<typename Collection>
bool updateParcel(const LSPServerId &gid, int order, const Collection &items)
{
    bool validOrder = order >= 0;
    if (validOrder) {
        std::for_each(items.begin(), items.end(), [gid, order](auto &item) {
            item._parcel.providerId = gid;
            item._parcel.batch = order;
        });
    }
    return validOrder;
}

qsizetype docLastLineLen(const KTextEditor::Document *doc)
{
    qsizetype ret = 0;
    if (doc->lines() > 0) {
        ret = doc->line(doc->lines() - 1).length();
    }
    return ret;
}

class LSPProxyServerImpl : public LSPProxyServer
{
    using RH = ILSPClientServer::RequestHandle;
    using State = LSPClientServer::State;

public:
    LSPProxyServerImpl(KTextEditor::Document *doc)
        : LSPProxyServer(doc)
    {
    }

    bool empty() const override
    {
        return m_servers.empty() || std::none_of(m_servers.begin(), m_servers.end(), [](const auto &s) {
                   return s.server;
               });
    }

    std::optional<LSPServerId> find(const LSPClientServer *server) const override
    {
        const auto it_info = _find(server);
        if (it_info != m_servers.end()) {
            return it_info->gid;
        }
        return std::nullopt;
    }

    std::shared_ptr<LSPClientServer> findRunning(const std::optional<LSPServerId> &groupId) const override
    {
        const auto it = _find(groupId);
        if ((it != m_servers.end()) && it->server && (it->server->state() == State::Running)) {
            return it->server;
        }
        return nullptr;
    }

    void forEach(std::function<bool(ServerInfo &)> action) override
    {
        bool next = true;
        for (auto it = m_servers.begin(); next && it != m_servers.end(); ++it) {
            if (it->server) {
                next = action(*it);
            }
        }
    }

    void attach(std::shared_ptr<LSPClientServer> server, QJsonObject config) override
    {
        if (!server || find(server.get()).has_value()) {
            qCDebug(LSPCLIENT) << debugGroup() << "attachment rejection";
            return;
        }

        qCDebug(LSPCLIENT) << debugGroup() << "attach server " << server->toolId();

        const auto gid = server->instanceId();
        // merge capabilites
        updateServerCapabilities(server, gid);

        // relay signals
        connect(server.get(), &ILSPClientServer::publishDiagnostics, this, &LSPProxyServerImpl::onDiagnostics, Qt::UniqueConnection);
        connect(server.get(), &ILSPClientServer::applyEdit, this, &ILSPClientServer::applyEdit, Qt::UniqueConnection);
        // add server
        m_servers.push_back({.gid = gid, .server = std::move(server), .config = std::move(config), .open = false, .modified = false, .diagnosticsVersion = -1});
        if (m_servers.size() > 1) {
            std::stable_sort(m_servers.begin(), m_servers.end(), [](const auto &a, const auto &b) {
                return a.gid < b.gid;
            });
        }
    }

    int cancel(int id) override
    {
        auto pending = m_handles.extract(id);
        if (pending) {
            for (auto &entry : pending.mapped().handles) {
                if (!entry.second.empty()) {
                    entry.second.cancel();
                }
            }
        }
        return -1;
    }

    /**
     * Return a combined server capabilities object.
     *
     * For semanticTokenProvider.legend use semanticTokenLegend
     */
    const LSPServerCapabilities &capabilities() const override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "merged capabilities";
        return m_capabilities;
    }

    /**
     * Return the current semantic token legend.
     */
    const SemanticTokensLegend &semanticTokenLegend() const override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "semantic token legend";
        if (auto sp = m_semanticProvider.first.lock(); sp) {
            return sp->capabilities().semanticTokenProvider.legend;
        }
        return m_capabilities.semanticTokenProvider.legend;
    }

    RH documentSymbols(const QUrl &document, const QObject *context, const DocumentSymbolsReplyHandler &h, const ErrorReplyHandler &eh) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentSymbols";
        return requestFirstCapableServer(
            [document, context, h, eh](auto &server) {
                return server.documentSymbols(document, context, h, eh);
            },
            [](const auto &cap) {
                return cap.documentSymbolProvider;
            });
    }

    RH documentDefinition(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentDefinition";
        return requestFirstCapableServer(
            [document, pos, context, h](auto &server) {
                return server.documentDefinition(document, pos, context, h);
            },
            [](const auto &cap) {
                return cap.definitionProvider;
            });
    }

    RH documentDeclaration(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentDeclaration";
        return requestFirstCapableServer(
            [document, pos, context, h](auto &server) {
                return server.documentDeclaration(document, pos, context, h);
            },
            [](const auto &cap) {
                return cap.declarationProvider;
            });
    }

    RH documentImplementation(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentImplementation";
        return requestFirstCapableServer(
            [document, pos, context, h](auto &server) {
                return server.documentImplementation(document, pos, context, h);
            },
            [](const auto &cap) {
                return cap.implementationProvider;
            });
    }

    RH documentTypeDefinition(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentDefinitionReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentTypeDefinition";
        return requestFirstCapableServer(
            [document, pos, context, h](auto &server) {
                return server.documentTypeDefinition(document, pos, context, h);
            },
            [](const auto &cap) {
                return cap.typeDefinitionProvider;
            });
    }

    RH documentHighlight(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentHighlightReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentHighlight";
        return requestFirstCapableServer(
            [document, pos, context, h](auto &server) {
                return server.documentHighlight(document, pos, context, h);
            },
            [](const auto &cap) {
                return cap.documentHighlightProvider;
            });
    }

    RH documentHover(const QUrl &document, const LSPPosition &pos, const QObject *context, const DocumentHoverReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentHover";
        return requestFirstCapableServer(
            [document, pos, context, h](auto &server) {
                return server.documentHover(document, pos, context, h);
            },
            [](const auto &cap) {
                return cap.hoverProvider;
            });
    }

    RH documentReferences(const QUrl &document, const LSPPosition &pos, bool decl, const QObject *context, const DocumentDefinitionReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentReferences";
        return requestFirstCapableServer(
            [document, pos, decl, context, h](auto &server) {
                return server.documentReferences(document, pos, decl, context, h);
            },
            [](const auto &cap) {
                return cap.referencesProvider;
            });
    }

    RH signatureHelp(const QUrl &document, const LSPPosition &pos, const QObject *context, const SignatureHelpReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "signatureHelp";
        return requestFirstCapableServer(
            [document, pos, context, h](auto &server) {
                return server.signatureHelp(document, pos, context, h);
            },
            [](const auto &cap) {
                return cap.signatureHelpProvider.provider;
            });
    }

    RH selectionRange(const QUrl &document, const QList<LSPPosition> &positions, const QObject *context, const SelectionRangeReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "selectionRange";
        return requestFirstCapableServer(
            [document, positions, context, h](auto &server) {
                return server.selectionRange(document, positions, context, h);
            },
            [](const auto &cap) {
                return cap.selectionRangeProvider;
            });
    }

    RH workspaceSymbol(const QString &symbol, const QObject *context, const WorkspaceSymbolsReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "workspaceSymbol";
        return requestFirstCapableServer(
            [symbol, context, h](auto &server) {
                return server.workspaceSymbol(symbol, context, h);
            },
            [](const auto &cap) {
                return cap.workspaceSymbolProvider;
            });
    }

    RH documentRename(const QUrl &document, const LSPPosition &pos, const QString &newName, const QObject *context, const WorkspaceEditReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentRename";
        return requestFirstCapableServer(
            [document, pos, newName, context, h](auto &server) {
                return server.documentRename(document, pos, newName, context, h);
            },
            [](const auto &cap) {
                return cap.renameProvider;
            });
    }

    RH documentFormatting(const QUrl &document, const LSPFormattingOptions &options, const QObject *context, const FormattingReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentFormatting";
        return requestFirstCapableServer(
            [document, options, context, h](auto &server) {
                return server.documentFormatting(document, options, context, h);
            },
            [](const auto &cap) {
                return cap.documentFormattingProvider;
            });
    }

    RH documentRangeFormatting(const QUrl &document,
                               const LSPRange &range,
                               const LSPFormattingOptions &options,
                               const QObject *context,
                               const FormattingReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentRangeFormatting";
        return requestFirstCapableServer(
            [document, range, options, context, h](auto &server) {
                return server.documentRangeFormatting(document, range, options, context, h);
            },
            [](const auto &cap) {
                return cap.documentRangeFormattingProvider;
            });
    }

    RH documentOnTypeFormatting(const QUrl &document,
                                const LSPPosition &pos,
                                QChar lastChar,
                                const LSPFormattingOptions &options,
                                const QObject *context,
                                const FormattingReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentOnTypeFormatting";
        return requestFirstCapableServer(
            [document, pos, lastChar, options, context, h](auto &server) {
                return server.documentOnTypeFormatting(document, pos, lastChar, options, context, h);
            },
            [lastChar](const auto &cap) {
                const auto &prov = cap.documentOnTypeFormattingProvider;
                return prov.provider && (prov.triggerCharacters.empty() || prov.triggerCharacters.contains(lastChar));
            });
    }

    RH documentSemanticTokensFull(const QUrl &document, const QString &requestId, const QObject *context, const SemanticTokensDeltaReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentSemanticTokensFull";
        auto &[wserver, gid] = m_semanticProvider;
        auto server = wserver.lock();
        if (!server || server->state() != State::Running) {
            return {};
        }
        return server->documentSemanticTokensFull(document, requestId, context, [gid, h](const auto &delta) {
            delta._parcel.providerId = gid;
            h(delta);
        });
    }

    RH
    documentSemanticTokensFullDelta(const QUrl &document, const QString &requestId, const QObject *context, const SemanticTokensDeltaReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentSemanticTokensFullDelta";
        auto &[wserver, gid] = m_semanticProvider;
        auto server = wserver.lock();
        if (!server || server->state() != State::Running) {
            return {};
        }
        return server->documentSemanticTokensFullDelta(document, requestId, context, [gid, h](const auto &delta) {
            delta._parcel.providerId = gid;
            h(delta);
        });
    }

    RH documentSemanticTokensRange(const QUrl &document, const LSPRange &range, const QObject *context, const SemanticTokensDeltaReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentSemanticTokensRange";
        auto &[wserver, gid] = m_semanticProvider;
        auto server = wserver.lock();
        if (!server || server->state() != State::Running) {
            return {};
        }
        return server->documentSemanticTokensRange(document, range, context, [gid, h](const auto &delta) {
            delta._parcel.providerId = gid;
            h(delta);
        });
    }

    RH clangdSwitchSourceHeader(const QUrl &document, const QObject *context, const SwitchSourceHeaderHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "clangdSwithcSourceHeader";
        return requestFirstCapableServer(
            [document, context, h](auto &server) {
                return server.clangdSwitchSourceHeader(document, context, h);
            },
            [](const auto &cap) {
                return cap.extensions.testFlag(LSPExtension::Clangd);
            });
    }

    RH clangdMemoryUsage(const QObject *context, const MemoryUsageHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "clangdMemoryUsage";
        return requestFirstCapableServer(
            [context, h](auto &server) {
                return server.clangdMemoryUsage(context, h);
            },
            [](const auto &cap) {
                return cap.extensions.testFlag(LSPExtension::Clangd);
            });
    }

    RH rustAnalyzerExpandMacro(const QObject *context, const QUrl &document, const LSPPosition &pos, const ExpandMacroHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "rustAnalyzerExpandMacro";
        return requestFirstCapableServer(
            [context, document, pos, h](auto &server) {
                return server.rustAnalyzerExpandMacro(context, document, pos, h);
            },
            [](const auto &cap) {
                return cap.extensions.testFlag(LSPExtension::RustAnalyzer);
            });
    }

    void didOpen(const QUrl &document, int version, const QString &langId, const QString &text) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "didOpen";
        forEachRunning([document, version, langId, text](auto &info) {
            info.server->didOpen(document, version, langId, text);
        });
    }

    void didChange(const QUrl &document, int version, const QString &text, const QList<LSPTextDocumentContentChangeEvent> &changes) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "didChange";
        forEach([document, version, text, changes](auto &info) {
            info.modified = false;
            const auto &server = info.server;
            if (server && server->state() == State::Running) {
                const auto &caps = server->capabilities().textDocumentSync;
                if ((caps.change == LSPDocumentSyncKind::Full) || changes.empty()) {
                    // full
                    server->didChange(document, version, text, {});
                } else if (caps.change == LSPDocumentSyncKind::Incremental) {
                    // incremental
                    server->didChange(document, version, {}, changes);
                }
            }
            return true;
        });
    }

    void didSave(const QUrl &document, const QString &text) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "didSave";
        forEachRunning([&document, &text](auto &info) {
            const auto &saveOptions = info.server->capabilities().textDocumentSync.save;
            if (saveOptions) {
                info.server->didSave(document, saveOptions->includeText ? text : QString());
            }
        });
    }

    void didClose() override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "didClose";
        forEachRunning([this](ServerInfo &info) {
            info.server->didClose(url);
            info.open = false;
        });
    }

    void updateSync(bool incrementalEnabled, const QString &languageId, bool force) override
    {
        version = doc->revision();

        qCDebug(LSPCLIENT) << debugGroup() << "updateSync, version" << version;

        const auto &syncCaps = m_capabilities.textDocumentSync;
        if (!incrementalEnabled || !syncCaps.change.testFlag(LSPDocumentSyncKind::Incremental)) {
            changes.clear();
        }
        bool clearChanges = false;
        forEachRunning([this, &clearChanges, languageId, force](auto &info) {
            const auto &server = info.server;
            if (info.open) {
                if (info.modified || force) {
                    auto &changeMode = server->capabilities().textDocumentSync.change;
                    server->didChange(url, version, (changes.empty() || changeMode == LSPDocumentSyncKind::Full) ? doc->text() : QString(), changes);
                    info.modified = false;
                    clearChanges = true;
                }
            } else {
                server->didOpen(url, version, languageId, doc->text());
                info.open = true;
                info.modified = false;
                clearChanges = true;
            }
        });
        if (clearChanges) {
            resetBatchOrder();
            changes.clear();
        }
    }

    RH documentCompletion(const QUrl &document,
                          const LSPPosition &pos,
                          const QObject *context,
                          const DocumentCompletionReplyHandler &h,
                          const ErrorReplyHandler &eh) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentCompletion";
        return requestAllCapableServers(
            [document, pos, context, h, eh](auto &server, const LSPServerId &gid, auto removeHandler) {
                return server.documentCompletion(
                    document,
                    pos,
                    context,
                    [gid, removeHandler, h](const auto &data) {
                        const auto [req, order] = removeHandler(true);
                        if (updateParcel(gid, order, data.first)) {
                            h(std::make_pair(data.first, req));
                        }
                    },
                    make_error_handler(eh, removeHandler));
            },
            [](const auto &cap) {
                return cap.completionProvider.provider;
            });
    }

    RH documentCompletionResolve(const LSPCompletionItem &c, const QObject *context, const DocumentCompletionResolveReplyHandler &h) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentCompletionResolve";
        auto server = findRunning(c._parcel.providerId);
        if (!server) {
            qCDebug(LSPCLIENT) << debugGroup() << "documentCompletionResolve: server gid" << c._parcel.providerId << " not found";
            return {};
        }
        return server->documentCompletionResolve(c, context, h);
    }

    RH documentInlayHint(const QUrl &document,
                         const LSPRange &range,
                         const QObject *context,
                         const InlayHintsReplyHandler &h,
                         const ErrorReplyHandler &eh) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentInlayHint";
        return requestFirstCapableServer(
            [document, range, context, h, eh](auto &server) {
                return server.documentInlayHint(document, range, context, h, eh);
            },
            [](const auto &cap) {
                return cap.inlayHintProvider;
            });
    }

    RH documentDiagnostic(const QUrl &document, const QObject *context, const DiagnosticReplayHandler &h, const ErrorReplyHandler &eh = nullptr) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentDiagnostic";
        resetBatchOrder();
        return requestAllCapableServers(
            [this, document, context, h, eh](auto &server, const LSPServerId &gid, auto removeHandler) {
                return server.documentDiagnostic(
                    document,
                    context,
                    [this, gid, removeHandler, h](const LSPPullDiagnosticParams &data) {
                        const auto [req, order] = removeHandler(true);
                        const auto &it_info = _find(gid);
                        if (it_info == m_servers.end()) {
                            qCDebug(LSPCLIENT) << debugGroup() << "pull diagnostics from unregistered server: " << gid;
                            return;
                        }
                        qCDebug(LSPCLIENT) << debugGroup(gid, it_info->server->toolId()) << "pull diagnostics (last" << it_info->diagnosticsVersion
                                           << ", current" << version << ") nextBatch" << m_nextBatch;
                        if ((it_info->diagnosticsVersion >= version) || (data.kind == LSPPullDiagnosticKind::Unchanged)) {
                            return;
                        }
                        it_info->diagnosticsVersion = version;
                        data._batch = m_nextBatch++;
                        if (order >= 0) {
                            QVariantMap parcel;
                            parcel[QLatin1String(PARCEL_PROVIDER)] = gid;
                            for (auto &item : data.items) {
                                item.metadata = parcel;
                            }
                        }
                        h(data);
                    },
                    make_error_handler(eh, removeHandler));
            },
            [](const auto &cap) {
                return cap.diagnosticProvider;
            });
    }

    RH documentCodeAction(const QUrl &document,
                          const LSPRange &range,
                          const QList<QString> &kinds,
                          QList<LSPDiagnostic> diagnostics,
                          const QObject *context,
                          const CodeActionReplyHandler &h,
                          const ErrorReplyHandler &eh = nullptr) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "documentCodeAction";
        /*
         * mode 1: bound to a diagnostic provider (fixDiagnostic)
         * assumption: all diagnostics are provided by the same server
         * action: request to the server that understands the diagnostics
         */
        if (!diagnostics.empty()) {
            bool ok = false;
            const LSPServerId gid = diagnostics.first().metadata.value(QLatin1String(PARCEL_PROVIDER)).toULongLong(&ok);
            if (ok) {
                qCDebug(LSPCLIENT) << debugGroup() << "documentCodeAction (single request)";
                auto server = findRunning(gid);
                if (server && server->state() == State::Running && server->capabilities().codeActionProvider) {
                    return server->documentCodeAction(
                        document,
                        range,
                        kinds,
                        diagnostics,
                        context,
                        [gid, h](const QList<LSPCodeAction> &actions) {
                            // bind actions
                            std::for_each(actions.begin(), actions.end(), [gid](auto &action) {
                                action.command._parcel.providerId = gid;
                            });
                            h(actions);
                        },
                        eh);
                }
                return {};
            }
            // if not ok, fallback to mode 2
        }
        qCDebug(LSPCLIENT) << debugGroup() << "documentCodeAction (broadcasting)";
        /*
         * mode 2: no bound diagnostics
         * action: request to all servers
         */
        return requestAllCapableServers(
            [document, range, kinds, diagnostics, context, h, eh](auto &server, const LSPServerId &gid, auto removeHandler) {
                return server.documentCodeAction(
                    document,
                    range,
                    kinds,
                    diagnostics,
                    context,
                    [gid, removeHandler, h](const QList<LSPCodeAction> &actions) {
                        const auto [req, order] = removeHandler(true);
                        if (order >= 0) {
                            Parcel parcel = {.providerId = gid, .batch = order};
                            std::for_each(actions.begin(), actions.end(), [&parcel](auto &action) {
                                action.command._parcel = parcel;
                            });
                            h(actions);
                        }
                    },
                    make_error_handler(eh, removeHandler));
            },
            [](const auto &cap) {
                return cap.codeActionProvider;
            });
    }

    void executeCommand(const LSPCommand &command) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "executeCommand";
        auto server = findRunning(command._parcel.providerId);
        if (server) {
            server->executeCommand(command);
        } else {
            qCDebug(LSPCLIENT) << debugGroup() << "executeCommand: no server found for groupId" << command._parcel.providerId;
        }
    }

    void setDocumentOpen(const LSPServerId &gid, bool value) override
    {
        auto it_server = _find(gid);
        if (it_server != m_servers.end()) {
            it_server->open = value;
        }
    }

    void setTextChanged() override
    {
        lastLineLen = docLastLineLen(doc);
        forEachRunning([](auto &info) {
            info.modified = true;
        });
    }

private:
    std::vector<ServerInfo> m_servers;
    LSPServerCapabilities m_capabilities;
    int m_seqId = 0;
    int m_nextBatch = 0;
    struct PendingRequest {
        std::unordered_map<LSPServerId, RequestHandle> handles;
        int dispatched = -1;
    };
    std::unordered_map<int, PendingRequest> m_handles;

    // 1: server, 2: gid
    std::pair<std::weak_ptr<LSPClientServer>, std::optional<LSPServerId>> m_semanticProvider = {{}, std::nullopt};

    inline void resetBatchOrder()
    {
        m_nextBatch = 0;
    }

    decltype(m_servers)::const_iterator _find(std::optional<LSPServerId> groupId) const
    {
        if (!groupId) {
            return m_servers.cend();
        }
        return std::find_if(m_servers.cbegin(), m_servers.cend(), [&groupId](const auto &x) {
            return x.gid == *groupId;
        });
    }

    decltype(m_servers)::iterator _find(std::optional<LSPServerId> groupId)
    {
        if (!groupId) {
            return m_servers.end();
        }
        return std::find_if(m_servers.begin(), m_servers.end(), [&groupId](const auto &x) {
            return x.gid == *groupId;
        });
    }

    decltype(m_servers)::iterator _find(const LSPClientServer *server)
    {
        if (!server) {
            return m_servers.end();
        }
        return std::find_if(m_servers.begin(), m_servers.end(), [server](const auto &x) {
            return x.server.get() == server;
        });
    }

    decltype(m_servers)::const_iterator _find(const LSPClientServer *server) const
    {
        if (!server) {
            return m_servers.cend();
        }
        return std::find_if(m_servers.cbegin(), m_servers.cend(), [server](const auto &x) {
            return x.server.get() == server;
        });
    }

    /**
     * Make request to the first capable server (servers ordered by priority)
     *
     * * testServer - check that the server is apt
     * * doRequest - make a request to a single server
     */
    RH requestFirstCapableServer(std::function<RH(LSPClientServer &)> request, std::function<bool(const LSPServerCapabilities &)> isValid)
    {
        // strategy: relay to the first capable server

        qCDebug(LSPCLIENT) << debugGroup() << "request to first capable server";
        for (auto &member : m_servers) {
            auto &server = member.server;
            if (server && (server->state() == State::Running) && isValid(server->capabilities())) {
                qCDebug(LSPCLIENT) << debugGroup(member.gid, server->toolId()) << "capable server selected";
                auto req = request(*member.server);
                if (!req.empty()) {
                    return req;
                }
            }
        }

        qCDebug(LSPCLIENT) << debugGroup() << "no capable server found";
        return {};
    }

    /**
     * Make requests to all capable servers.
     *
     * * testServer - check thatthe server is apt
     * * doRequest - make a request to a single server. Args:
     *      - server
     *      - server id in the server group
     *      - removeHandler function: remove handler for the server and return the request id and the order in which the response has been dispatched (-1 if gid
     * not found).
     */
    RH requestAllCapableServers(std::function<RH(LSPClientServer &, int, std::function<ReqInfo(bool)>)> request,
                                std::function<bool(const LSPServerCapabilities &)> isValid)
    {
        const int reqId = ++m_seqId;
        RequestHandle handle;
        setRequestHandleId(handle, reqId);
        setRequestHandleServer(handle, this);

        // after removing a handler, the dispatch order is returned
        const auto removeHandler = [this](int req, const LSPServerId &gid, bool success) -> ReqInfo {
            auto it = m_handles.find(req);
            if (it == m_handles.end()) {
                return {.request = req, .order = -1};
            }
            int dispatched = success && it->second.handles.erase(gid) ? ++it->second.dispatched : -1;
            if (it->second.handles.empty()) {
                m_handles.erase(it);
            }
            return {.request = req, .order = dispatched};
        };

        qCDebug(LSPCLIENT) << debugGroup() << "request to all capable servers";
        PendingRequest pending;
        for (auto &member : m_servers) {
            auto &server = member.server;
            if (server && server->state() == State::Running && isValid(server->capabilities())) {
                qCDebug(LSPCLIENT) << debugGroup(member.gid, server->toolId()) << "capable server selected";
                pending.handles[member.gid] = request(*member.server, member.gid, [removeHandler, reqId, gid = member.gid](bool success) {
                    return removeHandler(reqId, gid, success);
                });
            }
        }
        if (pending.handles.empty()) {
            qCDebug(LSPCLIENT) << debugGroup() << "no capable server found";
            return {};
        }
        m_handles[reqId] = std::move(pending);
        return handle;
    }

    /**
     * Notify to all running servers
     *
     * No request handle is returned
     */
    void forEachRunning(std::function<void(ServerInfo &)> action, std::function<bool(const LSPServerCapabilities &)> isValid = nullptr) override
    {
        qCDebug(LSPCLIENT) << debugGroup() << "for each running server";
        for (auto &member : m_servers) {
            const auto &server = member.server;
            if (server && server->state() == State::Running && (!isValid || isValid(server->capabilities()))) {
                qCDebug(LSPCLIENT) << debugGroup(member.gid, server->toolId()) << "action invoked";
                action(member);
            }
        }
    }

    /**
     * Update server capabilities for a multi-server proxy
     */
    void updateServerCapabilities(const std::shared_ptr<LSPClientServer> &server, const LSPServerId &gid)
    {
        qCDebug(LSPCLIENT) << debugGroup(gid, server->toolId()) << "update merged capabilities";
        auto &base = m_capabilities;
        const auto &other = server->capabilities();

        // XXX perhaps better in LSPServerCapabilities for atomiticy
        base.hoverProvider |= other.hoverProvider;
        base.definitionProvider |= other.definitionProvider;
        base.declarationProvider |= other.declarationProvider;
        base.typeDefinitionProvider |= other.typeDefinitionProvider;
        base.referencesProvider |= other.referencesProvider;
        base.implementationProvider |= other.implementationProvider;
        base.documentSymbolProvider |= other.documentSymbolProvider;
        base.documentHighlightProvider |= other.documentHighlightProvider;
        base.documentFormattingProvider |= other.documentFormattingProvider;
        base.documentRangeFormattingProvider |= other.documentRangeFormattingProvider;
        base.renameProvider |= other.renameProvider;
        base.codeActionProvider |= other.codeActionProvider;
        base.selectionRangeProvider |= other.selectionRangeProvider;
        base.inlayHintProvider |= other.inlayHintProvider;
        base.diagnosticProvider |= other.diagnosticProvider;
        base.workspaceSymbolProvider |= other.workspaceSymbolProvider;
        base.extensions |= other.extensions;

        const auto updateChars = [](QList<QChar> &dest, const QList<QChar> &more) {
            for (const auto &ch : more) {
                if (!dest.contains(ch)) {
                    dest.push_back(ch);
                }
            }
        };

        base.completionProvider.provider |= other.completionProvider.provider;
        base.completionProvider.resolveProvider |= other.completionProvider.resolveProvider;
        updateChars(base.completionProvider.triggerCharacters, other.completionProvider.triggerCharacters);

        // LSPSignatureHelpOptions
        base.signatureHelpProvider.provider |= other.signatureHelpProvider.provider;
        updateChars(base.signatureHelpProvider.triggerCharacters, other.signatureHelpProvider.triggerCharacters);

        // LSPSemanticTokensOptions
        // use the first provider
        if (const auto &sc = other.semanticTokenProvider; m_semanticProvider.first.expired() && (sc.full || sc.fullDelta || sc.range)) {
            base.semanticTokenProvider.full = sc.full;
            base.semanticTokenProvider.fullDelta = sc.fullDelta;
            base.semanticTokenProvider.range = sc.range;
            // XXX legend is not updated
            m_semanticProvider.first = server;
            m_semanticProvider.second = gid;
        }

        // LSPTextDocumentSyncOptions
        if (!base.textDocumentSync.save) {
            // includeText
            base.textDocumentSync.save = other.textDocumentSync.save;
        } else if (other.textDocumentSync.save) {
            base.textDocumentSync.save->includeText |= other.textDocumentSync.save->includeText;
        }
        base.textDocumentSync.change |= other.textDocumentSync.change;

        // LSPDocumentOnTypeFormattingOptions
        base.documentOnTypeFormattingProvider.provider |= other.documentOnTypeFormattingProvider.provider;
        updateChars(base.documentOnTypeFormattingProvider.triggerCharacters, other.documentOnTypeFormattingProvider.triggerCharacters);

        // LSPWorkspaceFoldersServerCapabilities
        base.workspaceFolders.supported |= other.workspaceFolders.supported;
        base.workspaceFolders.changeNotifications |= other.workspaceFolders.changeNotifications;
    }

    // slot: bind diagnostics to gid and resend
    void onDiagnostics(const LSPPublishDiagnosticsParams &data)
    {
        if (data.uri != url) {
            // not this document
            qCDebug(LSPCLIENT) << debugGroup() << "reject diagnostics for " << data.uri.toString();
            return;
        }

        if (const auto it_info = _find(qobject_cast<LSPClientServer *>(sender())); it_info != m_servers.end()) {
            qCDebug(LSPCLIENT) << debugGroup(it_info->gid, QString()) << "onDiagnostics";
            const int dataVersion = data.version >= 0 ? data.version : version;
            qCDebug(LSPCLIENT) << debugGroup(it_info->gid, it_info->server->toolId()) << "last diagnostic:" << it_info->diagnosticsVersion << ", current"
                               << dataVersion << ", nextBatch" << m_nextBatch;
            if ((it_info->diagnosticsVersion >= dataVersion) || (dataVersion < version)) {
                // avoid duplicates
                return;
            }
            it_info->diagnosticsVersion = version;
            data.batch = m_nextBatch++;
            QVariantMap metadata = {{QLatin1String(PARCEL_PROVIDER), it_info->gid}};
            for (auto &item : data.diagnostics) {
                item.metadata = metadata;
            }
        } else {
            qCDebug(LSPCLIENT) << debugGroup(std::nullopt, QString()) << "onDiagnostics";
        }
        // add parcel
        Q_EMIT publishDiagnostics(data);
    }

    const char *debugGroup() const
    {
        return qPrintable(QLatin1String("group[%1]").arg(url.toString()));
    }

    const char *debugGroup(const std::optional<LSPServerId> gid, const QString &tool) const
    {
        return qPrintable(QLatin1String("group[%1](%2:%3)").arg(url.toString()).arg(gid.value_or(-1)).arg(tool));
    }
};

LSPProxyServer *LSPProxyServer::make(KTextEditor::Document *doc)
{
    return new LSPProxyServerImpl(doc);
}

#include "moc_lspproxyserver.cpp"
