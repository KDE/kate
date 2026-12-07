/**
 * Description: LSP server group
 *
 * SPDX-FileCopyrightText: 2026 Héctor Mesa Jiménez <wmj.py@gmx.com>
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <functional>
#include <memory>

#include <KTextEditor/Document>

#include <QJsonObject>
#include <QObject>

#include "lspclientprotocol.h"
#include "lspclientserver.h"

/**
 * Return the length of the document's last line.
 */
qsizetype docLastLineLen(const KTextEditor::Document *doc);

/**
 * A server group
 */
class LSPProxyServer : public ILSPClientServer
{
    Q_OBJECT
public:
    KTextEditor::Document *doc;
    QUrl url;
    qint64 version;
    qsizetype lastLineLen;
    // used for incremental update (if not-empty)
    QList<LSPTextDocumentContentChangeEvent> changes;

    struct ServerInfo {
        LSPServerId gid;
        std::shared_ptr<LSPClientServer> server;
        QJsonObject config;
        bool open : 1;
        bool modified : 1;
        qint64 diagnosticsVersion;
    };

    static LSPProxyServer *make(KTextEditor::Document *doc);

    /**
     * Return true if there is no valid server attached.
     */
    virtual bool empty() const = 0;
    /**
     * Apply action to each attached server.
     *
     * If action returns false, the iteration stops.
     */
    virtual void forEach(std::function<bool(ServerInfo &)> action) = 0;
    /**
     * Apply action to all running servers
     */
    virtual void forEachRunning(std::function<void(ServerInfo &)> action, std::function<bool(const LSPServerCapabilities &)> isValid = nullptr) = 0;
    /**
     * Add a server to the group. The priority will be determined by the attachment order.
     */
    virtual void attach(std::shared_ptr<LSPClientServer> server, QJsonObject config) = 0;
    /**
     * Find a server by its offset or return nullptr
     */
    virtual std::shared_ptr<LSPClientServer> findRunning(const std::optional<LSPServerId> &gid) const = 0;
    /**
     * Find an attached server and return its instance id
     */
    virtual std::optional<LSPServerId> find(const LSPClientServer *server) const = 0;
    /**
     * Return the current semantic token legend.
     */
    virtual const SemanticTokensLegend &semanticTokenLegend() const = 0;
    /**
     * Set document open
     */
    virtual void setDocumentOpen(const LSPServerId &gid, bool value) = 0;
    /**
     * Notify that the document has been closed.
     */
    virtual void didClose() = 0;
    /**
     * Update sync status
     */
    virtual void updateSync(bool incrementalEnabled, const QString &languageId, bool force) = 0;
    /**
     * Update modified flag
     */
    virtual void setTextChanged() = 0;

protected:
    LSPProxyServer(KTextEditor::Document *doc)
        : doc(doc)
        , url(doc->url())
        , version(0)
        , lastLineLen(docLastLineLen(doc))
    {
    }
};
