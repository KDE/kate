/*
    SPDX-FileCopyrightText: 2019 Mark Nauwelaerts <mark.nauwelaerts@gmail.com>

    SPDX-License-Identifier: MIT
*/

/* see plugins.docbook lspclient-configuration
 * for client configuration documentation
 */

#include "lspclientservermanager.h"

#include "hostprocess.h"
#include "ktexteditor_utils.h"
#include "lspclient_debug.h"
#include "lspclientplugin.h"
#include "lspproxyserver.h"

#include <KLocalizedString>
#include <KTextEditor/Application>
#include <KTextEditor/Document>
#include <KTextEditor/Editor>
#include <KTextEditor/MainWindow>
#include <KTextEditor/Message>
#include <KTextEditor/Plugin>
#include <KTextEditor/View>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QThread>
#include <QTime>
#include <QTimer>

#include <json_utils.h>

// helper to find a proper root dir for the given document & file name/pattern that indicates the root dir
static QString findRootForDocument(KTextEditor::Document *document, const QStringList &rootIndicationFileNames, const QStringList &rootIndicationFilePatterns)
{
    // skip search if nothing there to look at
    if (rootIndicationFileNames.isEmpty() && rootIndicationFilePatterns.isEmpty()) {
        return {};
    }

    // search only feasible if document is local file
    if (!document->url().isLocalFile()) {
        return {};
    }

    // search root upwards
    QDir dir(QFileInfo(document->url().toLocalFile()).absolutePath());
    QSet<QString> seenDirectories;
    while (!seenDirectories.contains(dir.absolutePath())) {
        // update guard
        seenDirectories.insert(dir.absolutePath());

        // the file that indicates the root dir is there => all fine
        for (const auto &fileName : rootIndicationFileNames) {
            if (dir.exists(fileName)) {
                return dir.absolutePath();
            }
        }

        // look for matching file patterns, if any
        if (!rootIndicationFilePatterns.isEmpty()) {
            dir.setNameFilters(rootIndicationFilePatterns);
            if (!dir.entryList().isEmpty()) {
                return dir.absolutePath();
            }
        }

        // else: cd up, if possible or abort
        if (!dir.cdUp()) {
            break;
        }
    }

    // no root found, bad luck
    return {};
}

static QStringList indicationDataToStringList(const QJsonValue &indicationData)
{
    if (indicationData.isArray()) {
        QStringList indications;
        const auto indicationArray = indicationData.toArray();
        for (auto indication : indicationArray) {
            if (indication.isString()) {
                indications << indication.toString();
            }
        }

        return indications;
    }

    return {};
}

// expand variables like %{ENV:HOME} in all strings of the settings
static QJsonValue expandSettings(const QJsonValue &value, KTextEditor::View *view)
{
    if (value.isString()) {
        return KTextEditor::Editor::instance()->expandText(value.toString(), view);
    }
    if (value.isArray()) {
        QJsonArray array;
        const auto values = value.toArray();
        for (const auto &v : values) {
            array.append(expandSettings(v, view));
        }
        return array;
    }
    if (value.isObject()) {
        QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            it.value() = expandSettings(it.value(), view);
        }
        return object;
    }
    return value;
}

static TriggerCharactersOverride parseTriggerOverride(const QJsonValue &json)
{
    TriggerCharactersOverride adjust;
    if (json.isObject()) {
        const auto ob = json.toObject();
        const auto excluedChars = ob.value(QLatin1String("exclude")).toString();
        for (QChar c : excluedChars) {
            adjust.exclude.push_back(c);
        }
        const auto includeChars = ob.value(QLatin1String("include")).toString();
        for (QChar c : includeChars) {
            adjust.include.push_back(c);
        }
    }
    return adjust;
}

#include <utility>

// helper guard to handle revision (un)lock
struct RevisionGuard {
    QPointer<KTextEditor::Document> m_doc;
    qint64 m_revision = -1;

    RevisionGuard(KTextEditor::Document *doc = nullptr)
        : m_doc(doc)
    {
        m_revision = doc->revision();
        doc->lockRevision(m_revision);
    }

    // really only need/allow this one (out of 5)
    RevisionGuard(RevisionGuard &&other)
        : RevisionGuard(nullptr)
    {
        std::swap(m_doc, other.m_doc);
        std::swap(m_revision, other.m_revision);
    }

    void release()
    {
        m_revision = -1;
    }

    ~RevisionGuard()
    {
        // NOTE: hopefully the revision is still valid at this time
        if (m_doc && m_revision >= 0) {
            m_doc->unlockRevision(m_revision);
        }
    }
};

class LSPClientRevisionSnapshotImpl : public LSPClientRevisionSnapshot
{
    Q_OBJECT

    typedef LSPClientRevisionSnapshotImpl self_type;

    // std::map has more relaxed constraints on value_type
    std::map<QUrl, RevisionGuard> m_guards;

    Q_SLOT
    void clearRevisions(KTextEditor::Document *doc)
    {
        for (auto &item : m_guards) {
            if (item.second.m_doc == doc) {
                item.second.release();
            }
        }
    }

public:
    void add(KTextEditor::Document *doc)
    {
        Q_ASSERT(doc);

        // make sure revision is cleared when needed and no longer used (to unlock or otherwise)
        // see e.g. implementation in katetexthistory.cpp and assert's in place there
        connect(doc, &KTextEditor::Document::aboutToInvalidateMovingInterfaceContent, this, &self_type::clearRevisions);
#if KTEXTEDITOR_VERSION < QT_VERSION_CHECK(6, 9, 0)
        connect(doc, &KTextEditor::Document::aboutToDeleteMovingInterfaceContent, this, &self_type::clearRevisions);
#endif
        m_guards.emplace(doc->url(), doc);
    }

    void find(const QUrl &url, KTextEditor::Document *&doc, qint64 &revision) const override
    {
        auto it = m_guards.find(url);
        if (it != m_guards.end()) {
            doc = it->second.m_doc;
            revision = it->second.m_revision;
        } else {
            doc = nullptr;
            revision = -1;
        }
    }
};

QString projectPluginName()
{
    return QStringLiteral("kateprojectplugin");
}

// helper class to sync document changes to LSP server
class LSPClientServerManagerImpl : public LSPClientServerManager
{
    Q_OBJECT

    typedef LSPClientServerManagerImpl self_type;

    struct ServerInfo {
        std::shared_ptr<LSPClientServer> server;
        // config specified server url
        QString url;
        QTime started;
        int failcount = 0;
        // pending settings to be submitted
        QJsonValue settings;
        // use of workspace folders allowed
        bool useWorkspace = false;
        // execPrefix started with, if any
        QStringList execPrefix;
    };

    LSPClientPlugin *m_plugin;
    QPointer<QObject> m_projectPlugin;
    // merged default and user config
    QJsonObject m_serverConfig;
    // root -> (server id -> server)
    QMap<QUrl, QMap<QString, ServerInfo>> m_servers;
    QHash<KTextEditor::Document *, std::shared_ptr<LSPProxyServer>> m_docs;
    bool m_incrementalSync = false;
    LSPClientCapabilities m_clientCapabilities;

    // highlightingModeRegex => language id
    std::vector<std::pair<QRegularExpression, QString>> m_highlightingModeRegexToLanguageId;
    // cache of highlighting mode => language id, to avoid massive regex matching
    QHash<QString, QString> m_highlightingModeToLanguageIdCache;
    // whether to pass the language id (key) to server when opening document
    // most either do not care about the id, or can find out themselves
    // (and might get confused if we pass a not so accurate one)
    QHash<QString, bool> m_documentLanguageId;
    typedef QList<std::shared_ptr<LSPClientServer>> ServerList;

    // Servers which were not found to be installed. We use this
    // variable to avoid warning more than once
    QSet<QString> m_failedToFindServers;

    bool m_suspendEnabled = false;

public:
    LSPClientServerManagerImpl(LSPClientPlugin *lspClientPlugin)
        : m_plugin(lspClientPlugin)
    {
        connect(lspClientPlugin, &LSPClientPlugin::update, this, &self_type::updateServerConfig);
        QTimer::singleShot(100, this, &self_type::updateServerConfig);

        // stay tuned on project situation
        auto app = KTextEditor::Editor::instance()->application();
        auto h = [this](const QString &name, KTextEditor::Plugin *plugin) {
            if (name == projectPluginName()) {
                m_projectPlugin = plugin;
                monitorProjects(plugin);
            }
        };
        connect(app, &KTextEditor::Application::pluginCreated, this, h);
        auto projectPlugin = app->plugin(projectPluginName());
        m_projectPlugin = projectPlugin;
        monitorProjects(projectPlugin);
    }

    ~LSPClientServerManagerImpl() override
    {
        // stop everything as we go down
        // several stages;
        // stage 1; request shutdown of all servers (in parallel)
        // (give that some time)
        // stage 2; send TERM
        // stage 3; send KILL

        // stage 1

        /* some msleep are used below which is somewhat BAD as it blocks/hangs
         * the mainloop, however there is not much alternative:
         * + running an inner mainloop leads to event processing,
         *   which could trigger an unexpected sequence of 'events'
         *   such as (re)loading plugin that is currently still unloading
         *   (consider scenario of fast-clicking enable/disable of LSP plugin)
         * + could reduce or forego the sleep, but that increases chances
         *   on an unclean shutdown of LSP server, which may or may not
         *   be able to handle that properly (so let's try and be a polite
         *   client and try to avoid that to some degree)
         * So we are left with a minor sleep compromise ...
         */

        int runningCount = 0;
        for (const auto &el : std::as_const(m_servers)) {
            for (const auto &si : el) {
                auto &s = si.server;
                if (!s) {
                    continue;
                }
                disconnect(s.get(), nullptr, this, nullptr);
                if (s->state() != LSPClientServer::State::None) {
                    ++runningCount;
                    s->stop(-1, -1);
                }
            }
        }
        if (runningCount > 0) {
            QThread::msleep(500);
        } else {
            return;
        }

        // stage 2 and 3
        for (int count = 0; count < 2; ++count) {
            bool wait = false;
            for (const auto &el : std::as_const(m_servers)) {
                for (const auto &si : el) {
                    auto &s = si.server;
                    if (!s) {
                        continue;
                    }
                    wait = true;
                    s->stop(count == 0 ? 1 : -1, count == 0 ? -1 : 1);
                }
            }
            if (wait && count == 0) {
                QThread::msleep(100);
            }
        }
    }

    // map (highlight)mode to lsp languageId
    QString _languageId(const QString &mode)
    {
        // query cache first
        const auto cacheIt = m_highlightingModeToLanguageIdCache.find(mode);
        if (cacheIt != m_highlightingModeToLanguageIdCache.end()) {
            return cacheIt.value();
        }

        // match via regexes + cache result
        for (const auto &it : m_highlightingModeRegexToLanguageId) {
            if (it.first.match(mode).hasMatch()) {
                m_highlightingModeToLanguageIdCache[mode] = it.second;
                return it.second;
            }
        }

        // else: we have no matching server!
        m_highlightingModeToLanguageIdCache[mode] = QString();
        return {};
    }

    QString languageId(KTextEditor::Document *doc)
    {
        if (!doc) {
            return {};
        }

        // prefer the mode over the highlighting to allow to
        // use known a highlighting with existing LSP
        // for a mode for a new language and own LSP
        // see bug 474887
        if (const auto langId = _languageId(doc->mode()); !langId.isEmpty()) {
            return langId;
        }

        return _languageId(doc->highlightingMode());
    }

    QObject *projectPluginView(KTextEditor::MainWindow *mainWindow)
    {
        return mainWindow->pluginView(projectPluginName());
    }

    QString documentLanguageId(KTextEditor::Document *doc)
    {
        auto langId = languageId(doc);
        const auto it = m_documentLanguageId.find(langId);
        // FIXME ?? perhaps use default false
        // most servers can find out much better on their own
        // (though it would actually have to be confirmed as such)
        bool useId = true;
        if (it != m_documentLanguageId.end()) {
            useId = it.value();
        }

        return useId ? langId : QString();
    }

    void setIncrementalSync(bool inc) override
    {
        m_incrementalSync = inc;
    }

    LSPClientCapabilities &clientCapabilities() override
    {
        return m_clientCapabilities;
    }

    /**
     * Find servers for a view's document.
     *
     * If the document is not tracked yet, it will create a server group and it will track the document.
     */
    std::shared_ptr<LSPProxyServer> findServer(KTextEditor::View *view, bool updatedoc = true) override
    {
        if (m_suspendEnabled) {
            return nullptr;
        }

        if (!view) {
            return nullptr;
        }

        auto document = view->document();
        if (!document || document->url().isEmpty()) {
            return nullptr;
        }

        auto server = findServerGroup(document);

        if (!server) {
            if ((server = _findServer(view, document))) {
                trackDocument(document, server);
            } else {
                _close(document, true);
            }
        }

        if (server && updatedoc) {
            update(server.get(), false);
        }
        return server;
    }

    /**
     * Find a document's server group or return nullptr
     */
    std::shared_ptr<LSPProxyServer> findServerGroup(KTextEditor::Document *document) override
    {
        // check if document has been seen/processed by now
        auto it = m_docs.find(document);
        if (it == m_docs.end()) {
            return nullptr;
        }
        return *it;
    }

    // restart a specific server or all servers if server == nullptr
    void restart(LSPProxyServer *group) override
    {
        ServerList servers;
        // avoid repetitions
        std::unordered_set<LSPClientServer *> parallel;
        if (group) {
            group->forEach([&parallel](const auto &info) {
                if (info.server) {
                    parallel.insert(info.server.get());
                }
                return true;
            });
        }
        // find entry for server(s) and move out
        for (auto &m : m_servers) {
            for (auto it = m.begin(); it != m.end();) {
                if (!group || parallel.contains(it->server.get())) {
                    parallel.erase(it->server.get());
                    servers.push_back(it->server);
                    it = m.erase(it);
                } else {
                    ++it;
                }
            }
        }
        restart(servers, group == nullptr);
    }

    qint64 revision(KTextEditor::Document *doc) override
    {
        auto group = findServerGroup(doc);
        return group ? group->version : -1;
    }

    LSPClientRevisionSnapshot *snapshot(LSPProxyServer *server) override
    {
        auto result = new LSPClientRevisionSnapshotImpl;
        for (auto it = m_docs.begin(); it != m_docs.end(); ++it) {
            if (it->get() == server) {
                // sync server to latest revision that will be recorded
                update(it.key(), false);
                result->add(it.key());
            }
        }
        return result;
    }

    void setSuspendEnabled(bool suspendEnabled) override
    {
        m_suspendEnabled = suspendEnabled;
    }

private:
    void showMessage(const QString &msg, KTextEditor::Message::MessageType level)
    {
        // inform interested view(er) which will decide how/where to show
        Q_EMIT m_plugin->showMessage(level, msg);
    }

    // caller ensures that servers are no longer present in m_servers
    void restart(const ServerList &servers, bool reload = false)
    {
        // close docs
        for (const auto &server : servers) {
            if (!server) {
                continue;
            }
            // controlling server here, so disable usual state tracking response
            disconnect(server.get(), nullptr, this, nullptr);
            for (auto it = m_docs.begin(); it != m_docs.end();) {
                auto &group = it.value();
                if (auto gid = group ? group->find(server.get()) : std::nullopt; gid) {
                    // no need to close if server not in proper state
                    if (server->state() != LSPClientServer::State::Running) {
                        group->setDocumentOpen(*gid, false);
                    }
                    it = _close(it, true);
                } else {
                    ++it;
                }
            }
        }

        // helper captures servers
        auto stopservers = [servers](int t, int k) {
            for (const auto &server : servers) {
                if (server) {
                    server->stop(t, k);
                }
            }
        };

        // trigger server shutdown now
        stopservers(-1, -1);

        // initiate delayed stages (TERM and KILL)
        // async, so give a bit more time
        QTimer::singleShot(2 * TIMEOUT_SHUTDOWN, this, [stopservers]() {
            stopservers(1, -1);
        });
        QTimer::singleShot(4 * TIMEOUT_SHUTDOWN, this, [stopservers]() {
            stopservers(-1, 1);
        });

        // as for the start part
        // trigger interested parties, which will again request a server as needed
        // let's delay this; less chance for server instances to trip over each other
        QTimer::singleShot(6 * TIMEOUT_SHUTDOWN, this, [this, reload]() {
            // this may be a good time to refresh server config
            if (reload) {
                // will also trigger as mentioned above
                updateServerConfig();
            } else {
                Q_EMIT serverChanged();
            }
        });
    }

    void onStateChanged(LSPClientServer *server)
    {
        if (server->state() == LSPClientServer::State::Running) {
            // send settings if pending
            ServerInfo *info = nullptr;
            for (auto &m : m_servers) {
                for (auto &si : m) {
                    if (si.server.get() == server) {
                        info = &si;
                        break;
                    }
                }
            }
            if (info && !info->settings.isUndefined()) {
                server->didChangeConfiguration(info->settings);
            }
            // provide initial workspace folder situation
            // this is done here because the folder notification pre-dates
            // the workspaceFolders property in 'initialize'
            // there is also no way to know whether the server supports that
            // and in fact some servers do "support workspace folders" (e.g. notification)
            // but do not know about the 'initialize' property
            // so, in summary, the notification is used here rather than the property
            const auto &caps = server->capabilities();
            if (caps.workspaceFolders.changeNotifications && info && info->useWorkspace) {
                if (auto folders = currentWorkspaceFolders(); !folders.isEmpty()) {
                    server->didChangeWorkspaceFolders(folders, {});
                }
            }
            // clear for normal operation
            Q_EMIT serverChanged();
        } else if (server->state() == LSPClientServer::State::None) {
            // went down
            // find server info to see how bad this is
            // if this is an occasional termination/crash ... ok then
            // if this happens quickly (bad/missing server, wrong cmdline/config), then no restart
            std::shared_ptr<LSPClientServer> sserver;
            QString url;
            bool retry = true;
            for (auto &m : m_servers) {
                for (auto &si : m) {
                    if (si.server.get() == server) {
                        url = si.url;
                        if (si.started.secsTo(QTime::currentTime()) < 60) {
                            ++si.failcount;
                        }
                        // clear the entry, which will be re-filled if needed
                        // otherwise, leave it in place as a dead mark not to re-create one in _findServer
                        if (si.failcount < 2) {
                            std::swap(sserver, si.server);
                        } else {
                            sserver = si.server;
                            retry = false;
                        }
                    }
                }
            }
            auto action = retry ? i18n("Restarting") : i18n("NOT Restarting");
            showMessage(i18n("Server terminated unexpectedly ... %1 [%2] [homepage: %3] ", action, server->cmdline().join(u' '), url),
                        KTextEditor::Message::Warning);
            if (sserver) {
                // sserver might still be in m_servers
                // but since it died already bringing it down will have no (ill) effect
                restart({sserver});
            }
        }
    }

    void onExtraData(LSPClientServer *server, QByteArray data)
    {
        qCDebug(LSPCLIENT) << "extradata" << data;

        // if path mapping is enabled ...
        auto mapping = server->pathMapping();
        if (!mapping)
            return;

        // ... then it could be introspected path mapping
        bool ok = Utils::updateMapping(*mapping, data);
        qCInfo(LSPCLIENT) << "map updated" << ok << "now;\n" << *mapping;
    }

    // try to start the matching lsp server for the given view/document
    std::shared_ptr<LSPProxyServer> _findServer(KTextEditor::View *view, KTextEditor::Document *document)
    {
        // compute the LSP standardized language id, none found => no change
        auto langId = languageId(document);
        if (langId.isEmpty()) {
            return {};
        }

        if (m_plugin->m_alwaysDisabledLanguages.contains(langId)) {
            qCInfo(LSPCLIENT) << "skipping always disabled language ID" << langId;
            return {};
        }

        // get project plugin infos if available
        const auto projectBase = Utils::projectBaseDirForDocument(document);
        const auto projectMap = Utils::projectMapForDocument(document);

        // merge with project specific
        const auto pluginName = QStringLiteral("lspclient");
        const auto projectConfig = QJsonDocument::fromVariant(projectMap).object();
        const auto initialServerConfig = json::merge(m_serverConfig, projectConfig.value(pluginName).toObject());

        // locate server config
        // follow the use=xxx chains to deduce languageId of the server we shall use
        // allows to share configs for multiple languages
        QJsonValue config;
        auto realLangId = langId;
        QSet<QString> used;
        while (true) {
            qCInfo(LSPCLIENT) << "language id " << langId;
            used << langId;
            config = initialServerConfig.value(QStringLiteral("servers")).toObject().value(langId);
            if (config.isObject()) {
                const auto &base = config.toObject().value(QStringLiteral("use")).toString();
                // basic cycle detection
                if (!base.isEmpty() && !used.contains(base)) {
                    langId = base;
                    continue;
                }
            }
            break;
        }

        // if we find no config object at all, we are done
        if (!config.isObject()) {
            return {};
        }

        // if we have no servers attribute that is an object, we have old format config, tell the user
        const auto servers = config.toObject().value(QStringLiteral("servers"));
        if (!servers.isObject()) {
            QString message = i18n("Found old LSP config format for language '%1', please migrate to the new format with a 'servers' sub-object.", langId);
            showMessage(message, KTextEditor::Message::Warning);
            return {};
        }

        // handle one lsp server config entry and try to start it
        const auto _findOneServer =
            [this, initialServerConfig, langId, pluginName, projectBase, projectConfig, realLangId](KTextEditor::View *view,
                                                                                                    KTextEditor::Document *document,
                                                                                                    const QString &serverKey,
                                                                                                    QJsonObject config,
                                                                                                    QJsonObject &mergedConfig,
                                                                                                    bool &pending) -> std::shared_ptr<LSPClientServer> {
            // default merged config out argument
            mergedConfig = {};

            // use language id & server key as server id inside m_servers
            const QString serverId = QStringLiteral("%1/%2").arg(langId, serverKey);

            // store overall settings for later use
            auto lspConfig = initialServerConfig;

            // merge global settings
            auto serverConfig = json::merge(initialServerConfig.value(QStringLiteral("global")).toObject(), config);

            // used for variable substitution in the sequl
            // NOTE that also covers a form of environment substitution using %{ENV:XYZ}
            auto editor = KTextEditor::Editor::instance();

            std::optional<QString> rootpath;
            const auto rootv = serverConfig.value(QStringLiteral("root"));
            if (rootv.isString()) {
                auto sroot = rootv.toString();
                sroot = editor->expandText(sroot, view);
                if (QDir::isAbsolutePath(sroot)) {
                    rootpath = sroot;
                } else if (!projectBase.isEmpty()) {
                    rootpath = QDir(projectBase).absoluteFilePath(sroot);
                } else if (sroot.isEmpty()) {
                    // empty root; so we are convinced the server can handle null rootUri
                    rootpath = QString();
                } else if (const auto url = document->url(); url.isValid() && url.isLocalFile()) {
                    // likewise, but use safer traditional approach and specify rootUri
                    rootpath = QDir(QFileInfo(url.toLocalFile()).absolutePath()).absoluteFilePath(sroot);
                }
            }

            /**
             * no explicit set root dir? search for a matching root based on some name filters
             * this is required for some LSP servers like rls that don't handle that on their own like
             * clangd does
             */
            if (!rootpath) {
                const auto fileNamesForDetection = indicationDataToStringList(serverConfig.value(QStringLiteral("rootIndicationFileNames")));
                const auto filePatternsForDetection = indicationDataToStringList(serverConfig.value(QStringLiteral("rootIndicationFilePatterns")));
                const auto root = findRootForDocument(document, fileNamesForDetection, filePatternsForDetection);
                if (!root.isEmpty()) {
                    rootpath = root;
                }
            }

            // just in case ... ensure normalized result
            if (rootpath && !rootpath->isEmpty()) {
                auto cpath = QFileInfo(*rootpath).canonicalFilePath();
                if (!cpath.isEmpty()) {
                    rootpath = cpath;
                }
            }

            QStringList execPrefix;
            Utils::PathMappingPtr pathMapping;
            // if we are dealing with a rogue document, i.e. not belonging to a project,
            // then there is a good chance this was opened by following some definition/declaration reference
            // so let's see if we can find a server of proper language with an execPrefix and
            if (projectBase.isEmpty()) {
                // look for a server of same language with an execPrefix and pathMapping
                // such that the root (or document) maps into the remote exec space
                const auto &cs = m_servers;
                for (auto m = cs.begin(); m != cs.end(); ++m) {
                    auto it = m.value().find(serverId);
                    if (it != m.value().end()) {
                        auto &si = *it;
                        auto checkurl = rootpath ? QUrl::fromLocalFile(*rootpath) : document->url();
                        auto map = si.server ? si.server->pathMapping() : nullptr;
                        if (!si.execPrefix.isEmpty() && map && !si.server->mapPath(checkurl, true).isEmpty()) {
                            // got one
                            // then we can re-use the existing server instance or use that execPrefix for a new server
                            // the latter should reasonably work as it was so configured
                            execPrefix = si.execPrefix;
                            pathMapping = map;
                            // if no reasonable root yet, re-use existing server and root, if any
                            if (!rootpath && si.server)
                                rootpath = m.key().toLocalFile();
                        }
                    }
                }
            }

            // is it actually safe/reasonable to use workspaces?
            // in practice, (at this time) servers do do not quite consider or support all that
            // so in that regard workspace folders represents a bit of "spec endulgance"
            // (along with quite some other aspects for that matter)
            //
            // if a server was/is able to handle a "generic root",
            //   let's assume it is safe to consider workspace folders if it explicitly claims such support
            // if, however, an explicit root was/is necessary,
            //   let's assume not safe
            // in either case, let configuration explicitly specify this
            bool useWorkspace = serverConfig.value(QStringLiteral("useWorkspace")).toBool(!rootpath ? true : false);

            // last fallback: home directory
            if (!rootpath) {
                rootpath = QDir::homePath();
            }

            auto root = rootpath && !rootpath->isEmpty() ? QUrl::fromLocalFile(*rootpath) : QUrl();
            auto &serverinfo = m_servers[root][serverId];
            auto &server = serverinfo.server;

            // maybe there is a server with other root that is workspace capable
            if (!server && useWorkspace) {
                for (const auto &l : std::as_const(m_servers)) {
                    // for (auto it = l.begin(); it != l.end(); ++it) {
                    auto it = l.find(serverId);
                    if (it != l.end()) {
                        if (auto oserver = it->server) {
                            const auto &caps = oserver->capabilities();
                            if (caps.workspaceFolders.supported && caps.workspaceFolders.changeNotifications && it->useWorkspace) {
                                // so this server can handle workspace folders and should know about project root
                                server = oserver;
                                break;
                            }
                        }
                    }
                }
            }

            // try to collect all exec related info
            auto execConfig = Utils::ExecConfig::load(serverConfig, projectConfig, {lspConfig});

            QStringList cmdline;
            if (!server) {
                const auto parseCommandLine = [this, &serverId](const QJsonValue &val) {
                    QStringList parsed;
                    if (val.isString()) {
                        QString message = i18n("Found old LSP command format for '%1', please migrate to a JSON array of strings.", serverId);
                        showMessage(message, KTextEditor::Message::Warning);
                        return parsed;
                    }
                    const auto cmdOpts = val.toArray();
                    for (const auto &c : cmdOpts) {
                        parsed.push_back(c.toString());
                    }
                    return parsed;
                };

                // need to find command line for server
                // choose debug command line for debug mode, fallback to command
                auto vcmdline = serverConfig.value(m_plugin->m_debugMode ? QStringLiteral("commandDebug") : QStringLiteral("command"));
                if (vcmdline.isUndefined()) {
                    vcmdline = serverConfig.value(QStringLiteral("command"));
                }

                QList<QStringList> candidateCmdlines;
                if (auto primary = parseCommandLine(vcmdline); !primary.isEmpty()) {
                    candidateCmdlines.push_back(std::move(primary));
                }

                auto vfallbacks = serverConfig.value(m_plugin->m_debugMode ? QStringLiteral("fallbackCommandsDebug") : QStringLiteral("fallbackCommands"));
                if (vfallbacks.isUndefined()) {
                    vfallbacks = serverConfig.value(QStringLiteral("fallbackCommands"));
                }
                const auto fallbackArray = vfallbacks.toArray();
                for (const auto &fb : fallbackArray) {
                    if (auto fallback = parseCommandLine(fb); !fallback.isEmpty()) {
                        candidateCmdlines.push_back(std::move(fallback));
                    }
                }

                // consider and prefix command with execPrefix if supplied
                // note; we might have obtained it from existing server above
                // but any config that is found explicitly overrides that guess
                auto vexecPrefix = execConfig.prefix();
                if (vexecPrefix.isArray()) {
                    execPrefix.clear();
                    const auto vexecPrefixArray = vexecPrefix.toArray();
                    for (const auto &c : vexecPrefixArray) {
                        execPrefix.push_back(c.toString());
                    }
                }

                if (!candidateCmdlines.isEmpty()) {
                    // always update some info
                    // (even if eventually no server found/started)
                    serverinfo.settings = expandSettings(serverConfig.value(QStringLiteral("settings")), view);
                    serverinfo.started = QTime::currentTime();
                    serverinfo.url = serverConfig.value(QStringLiteral("url")).toString();
                    // leave failcount as-is
                    serverinfo.useWorkspace = useWorkspace;
                    serverinfo.execPrefix = execPrefix;

                    // optionally collect supplied path(s) once
                    QStringList customPaths;
                    const auto vpath = serverConfig.value(QStringLiteral("path")).toArray();
                    for (const auto &e : vpath) {
                        customPaths.push_back(editor->expandText(e.toString(), view));
                    }

                    QString primaryBinary;
                    for (auto &cand : candidateCmdlines) {
                        // NOTE no substitution in execPrefix itself
                        // only as part of cmdline below
                        // it may be used elsewhere,
                        // so up to user to ensure it also makes sense there
                        if (!execPrefix.isEmpty()) {
                            cand = execPrefix + cand;
                        }

                        // some more expansion and substitution
                        // unlikely to be used here, but anyway
                        for (auto &e : cand) {
                            e = editor->expandText(e, view);
                        }

                        if (primaryBinary.isEmpty()) {
                            primaryBinary = cand[0];
                        }

                        // ensure we always only take the server executable from the PATH or user defined paths
                        // QProcess will take the executable even just from current working directory without this => BAD
                        auto cmd = safeExecutableName(cand[0]);
                        if (cmd.isEmpty() && !customPaths.isEmpty()) {
                            cmd = safeExecutableName(cand[0], customPaths);
                        }

                        if (!cmd.isEmpty()) {
                            // use full path to avoid security issues
                            cand[0] = cmd;
                            cmdline = std::move(cand);
                            break;
                        }
                    }

                    if (cmdline.isEmpty() && !primaryBinary.isEmpty() && !m_failedToFindServers.contains(primaryBinary)) {
                        m_failedToFindServers.insert(primaryBinary);
                        // we didn't find the server binary at all!
                        QString message = i18n("Failed to find server binary '%1' for language '%2'", primaryBinary, langId);
                        const auto url = serverConfig.value(QStringLiteral("url")).toString();
                        if (!url.isEmpty()) {
                            message += QStringLiteral("\n") + i18n("Please check your PATH for the binary");
                            message += QStringLiteral("\n") + i18n("See also %1 for installation or details", url);
                        }
                        showMessage(message, KTextEditor::Message::Warning);
                    }
                }
            }

            // check if allowed to start, function will query user if needed and emit messages
            if (!cmdline.empty()) {
                const auto allowed = m_plugin->isCommandLineAllowed(cmdline);
                if (!allowed.has_value()) {
                    // pending decision -> abort until it's resolved
                    pending = true;
                    return nullptr;
                } else if (!allowed.value()) {
                    cmdline.clear();
                }
            }

            // made it here with a command line; spin up server
            if (!cmdline.empty()) {
                // an empty list is always passed here (or null)
                // the initial list is provided/updated using notification after start
                // since that is what a server is more aware of
                // and should support if it declares workspace folder capable
                // (as opposed to the new initialization property)
                FoldersType folders;
                if (useWorkspace) {
                    folders = QList<LSPWorkspaceFolder>();
                }
                // spin up using currently configured client capabilities
                auto &caps = m_clientCapabilities;
                // extract some more additional config
                auto completionOverride = parseTriggerOverride(serverConfig.value(QStringLiteral("completionTriggerCharacters")));
                auto signatureOverride = parseTriggerOverride(serverConfig.value(QStringLiteral("signatureTriggerCharacters")));
                decltype(ExtraServerConfig::environment) env;

                if (!execPrefix.isEmpty()) {
                    if (!pathMapping) {
                        pathMapping = execConfig.init_mapping(view);
                    }
                    env[Utils::ExecConfig::ENV_KATE_EXEC_PLUGIN()] = pluginName;
                    env[QStringLiteral("KATE_EXEC_SERVER")] = realLangId;
                    // allow/enable mount inspection
                    if (pathMapping)
                        env[Utils::ExecConfig::ENV_KATE_EXEC_INSPECT()] = QStringLiteral("1");
                }

                // Setup flatpak path mappings
                Utils::setupFlatpakPathMapping(pathMapping);

                // request server and setup
                server.reset(new LSPClientServer(cmdline,
                                                 root,
                                                 realLangId,
                                                 serverKey,
                                                 serverConfig.value(QStringLiteral("initializationOptions")),
                                                 {.folders = folders,
                                                  .caps = caps,
                                                  .completion = completionOverride,
                                                  .signature = signatureOverride,
                                                  .map = pathMapping,
                                                  .allowExperimental = serverConfig.value(QStringLiteral("allowExperimental")).toBool(),
                                                  .environment = env}));
                connect(server.get(), &LSPClientServer::stateChanged, this, &self_type::onStateChanged, Qt::UniqueConnection);
                connect(server.get(), &LSPClientServer::extraData, this, &self_type::onExtraData, Qt::UniqueConnection);
                if (!server->start(m_plugin->m_debugMode)) {
                    QString message = i18n("Failed to start server '%1' for language '%2'", cmdline.join(u' '), langId);
                    const auto url = serverConfig.value(QStringLiteral("url")).toString();
                    if (!url.isEmpty()) {
                        message += QStringLiteral("\n") + i18n("Please check your PATH for the binary");
                        message += QStringLiteral("\n") + i18n("See also %1 for installation or details", url);
                    }
                    showMessage(message, KTextEditor::Message::Warning);
                } else {
                    showMessage(i18n("Started server %2: %1", cmdline.join(u' '), serverDescription(server.get())), KTextEditor::Message::Positive);
                    connect(server.get(), &LSPClientServer::logMessage, this, [this](const LSPLogMessageParams &params) {
                        onMessage(true, params);
                    });
                    connect(server.get(), &LSPClientServer::showMessage, this, [this](const LSPShowMessageParams &params) {
                        onMessage(false, params);
                    });
                    connect(server.get(), &LSPClientServer::workDoneProgress, this, &self_type::onWorkDoneProgress);
                    connect(server.get(), &LSPClientServer::workspaceFolders, this, &self_type::onWorkspaceFolders, Qt::UniqueConnection);
                    connect(server.get(),
                            &LSPClientServer::configuration,
                            this,
                            [this, root, serverId](const LSPConfigurationParams &params, const ConfigurationReplyHandler &h, bool &handled) {
                                onConfiguration(root, serverId, params, h, handled);
                            });
                    connect(server.get(), &LSPClientServer::showDocument, this, &self_type::showDocument);
                    connect(server.get(), &LSPClientServer::showMessageRequest, this, &self_type::showMessageRequest);
                }
            }

            mergedConfig = serverConfig;
            const auto state = server ? server->state() : LSPClientServer::State::None;
            pending = state == LSPClientServer::State::Started;
            return state == LSPClientServer::State::Running ? server : nullptr;
        };

        // collect all servers that are specified and enabled
        const auto serversObject = servers.toObject();
        std::vector<std::pair<int, QString>> serversWithPriority;
        for (const auto [serverKey, oneConfig] : serversObject.asKeyValueRange()) {
            // config must be an object
            if (!oneConfig.isObject()) {
                continue;
            }
            const auto oneConfigObj = oneConfig.toObject();

            // skip servers that are not enabled, that means bool disabled is actively set to true
            if (oneConfigObj.value(QStringLiteral("disabled")).toBool()) {
                continue;
            }

            // get priority, invert it to be able to just use the normal sort
            serversWithPriority.emplace_back(-oneConfigObj.value(QStringLiteral("priority")).toInt(), serverKey.toString());
        }

        // sort by priority (is inverted to have highest first), then name
        std::stable_sort(serversWithPriority.begin(), serversWithPriority.end());

        auto serverGroup = findServerGroup(document);
        if (!serverGroup) {
            serverGroup.reset(LSPProxyServer::make(document));
        }

        // try to start servers in order of priority, highest first
        for (const auto &serverIt : serversWithPriority) {
            bool pending = false;
            QJsonObject mergedConfig;
            // try to start server, use it if success
            if (auto server = _findOneServer(view, document, serverIt.second, serversObject.value(serverIt.second).toObject(), mergedConfig, pending)) {
                serverGroup->attach(server, std::move(mergedConfig));
            } else if (pending) {
                return nullptr;
            }
        }

        if (!serverGroup->empty()) {
            return serverGroup;
        }

        return nullptr;
    }

    void updateServerConfig()
    {
        // default configuration, compiled into plugin resource, reading can't fail
        QFile defaultConfigFile(QStringLiteral(":/lspclient/settings.json"));
        if (!defaultConfigFile.open(QIODevice::ReadOnly)) {
            Q_UNREACHABLE();
        }
        Q_ASSERT(defaultConfigFile.isOpen());
        m_serverConfig = QJsonDocument::fromJson(defaultConfigFile.readAll()).object();

        // consider specified configuration if existing
        const auto configPath = m_plugin->configPath().toLocalFile();
        if (!configPath.isEmpty() && QFile::exists(configPath)) {
            QFile f(configPath);
            if (f.open(QIODevice::ReadOnly)) {
                const auto data = f.readAll();
                if (!data.isEmpty()) {
                    QJsonParseError error{};
                    auto json = QJsonDocument::fromJson(data, &error);
                    if (error.error == QJsonParseError::NoError) {
                        if (json.isObject()) {
                            m_serverConfig = json::merge(m_serverConfig, json.object());
                        } else {
                            showMessage(i18n("Failed to parse server configuration '%1': no JSON object", configPath), KTextEditor::Message::Error);
                        }
                    } else {
                        showMessage(i18n("Failed to parse server configuration '%1': %2", configPath, error.errorString()), KTextEditor::Message::Error);
                    }
                }
            } else {
                showMessage(i18n("Failed to read server configuration: %1", configPath), KTextEditor::Message::Error);
            }
        }

        // build regex of highlightingMode => language id
        m_highlightingModeRegexToLanguageId.clear();
        m_highlightingModeToLanguageIdCache.clear();
        const auto servers = m_serverConfig.value(QLatin1String("servers")).toObject();
        for (auto it = servers.begin(); it != servers.end(); ++it) {
            // get highlighting mode regex for this server, if not set, fallback to just the name
            const auto &server = it.value().toObject();
            QString highlightingModeRegex = server.value(QLatin1String("highlightingModeRegex")).toString();
            if (highlightingModeRegex.isEmpty()) {
                highlightingModeRegex = it.key();
            }
            m_highlightingModeRegexToLanguageId.emplace_back(QRegularExpression(highlightingModeRegex, QRegularExpression::CaseInsensitiveOption), it.key());
            // should we use the languageId in didOpen
            auto docLanguageId = server.value(QLatin1String("documentLanguageId"));
            if (docLanguageId.isBool()) {
                m_documentLanguageId[it.key()] = docLanguageId.toBool();
            }
        }
        m_failedToFindServers.clear();

        // we could (but do not) perform restartAll here;
        // for now let's leave that up to user
        // but maybe we do have a server now where not before, so let's signal
        Q_EMIT serverChanged();
    }

    /**
     * bind a server to a document
     *
     * A null server will untrack the document
     */
    void trackDocument(KTextEditor::Document *doc, const std::shared_ptr<LSPProxyServer> &server)
    {
        bool isValid = server && !server->empty();

        auto it = m_docs.find(doc);
        if (it == m_docs.end()) {
            if (!isValid) {
                return;
            }
            // TODO: Further simplify once we are Qt6
            // track document
            connect(doc, &KTextEditor::Document::documentUrlChanged, this, &self_type::untrack, Qt::UniqueConnection);
            it = m_docs.insert(doc, server);
            connect(doc, &KTextEditor::Document::highlightingModeChanged, this, &self_type::untrack, Qt::UniqueConnection);
            connect(doc, &KTextEditor::Document::aboutToClose, this, &self_type::untrack, Qt::UniqueConnection);
            connect(doc, &KTextEditor::Document::destroyed, this, &self_type::untrack, Qt::UniqueConnection);
            connect(doc, &KTextEditor::Document::textChanged, this, &self_type::onTextChanged, Qt::UniqueConnection);
            connect(doc, &KTextEditor::Document::documentSavedOrUploaded, this, &self_type::onDocumentSaved, Qt::UniqueConnection);
            // in case of incremental change
            connect(doc, &KTextEditor::Document::textInserted, this, &self_type::onTextInserted, Qt::UniqueConnection);
            connect(doc, &KTextEditor::Document::textRemoved, this, &self_type::onTextRemoved, Qt::UniqueConnection);
            connect(doc, &KTextEditor::Document::lineWrapped, this, &self_type::onLineWrapped, Qt::UniqueConnection);
            connect(doc, &KTextEditor::Document::lineUnwrapped, this, &self_type::onLineUnwrapped, Qt::UniqueConnection);
        } else if (isValid) {
            it.value() = server;
        } else {
            m_docs.erase(it);
        }
    }

    decltype(m_docs)::iterator _close(decltype(m_docs)::iterator it, bool remove)
    {
        if (it != m_docs.end()) {
            if (it.value()) {
                // release server side (use url as registered with)
                it.value()->didClose();
            }
            if (remove) {
                disconnect(it.key(), nullptr, this, nullptr);
                it = m_docs.erase(it);
            }
        }
        return it;
    }

    void _close(KTextEditor::Document *doc, bool remove)
    {
        auto it = m_docs.find(doc);
        if (it != m_docs.end()) {
            _close(it, remove);
        }
    }

    void untrack(QObject *doc)
    {
        _close(qobject_cast<KTextEditor::Document *>(doc), true);
        Q_EMIT serverChanged();
    }

    void close(KTextEditor::Document *doc)
    {
        _close(doc, false);
    }

    void update(LSPProxyServer &group, bool force)
    {
        group.updateSync(m_incrementalSync, documentLanguageId(group.doc), force);
    }

    void update(KTextEditor::Document *doc, bool force) override
    {
        auto group = findServerGroup(doc);
        if (group) {
            group->updateSync(m_incrementalSync, documentLanguageId(doc), force);
        }
    }

    void update(LSPProxyServer *server, bool force)
    {
        if (!server) {
            return;
        }
        for (auto it = m_docs.begin(); it != m_docs.end(); ++it) {
            if (it->get() == server) {
                update(*(it->get()), force);
            }
        }
    }

    void onTextChanged(KTextEditor::Document *doc)
    {
        auto group = findServerGroup(doc);
        if (group) {
            group->setTextChanged();
        }
    }

    /**
     * Return document info if any associated server supports incremental sync mode
     */
    std::shared_ptr<LSPProxyServer> getDocumentInfo(KTextEditor::Document *doc)
    {
        if (!m_incrementalSync) {
            return nullptr;
        }

        auto it = m_docs.find(doc);
        if (it != m_docs.end() && it.value()) {
            const auto &caps = it.value()->capabilities();
            if (caps.textDocumentSync.change.testFlag(LSPDocumentSyncKind::Incremental)) {
                return *it;
            }
        }
        return nullptr;
    }

    void onTextInserted(KTextEditor::Document *doc, const KTextEditor::Cursor &position, const QString &text)
    {
        auto info = getDocumentInfo(doc);
        if (info) {
            info->changes.push_back({.range = LSPRange{position, position}, .text = text});
            info->lastLineLen = docLastLineLen(doc);
        }
    }

    void onTextRemoved(KTextEditor::Document *doc, const KTextEditor::Range &range, const QString &text)
    {
        (void)text;
        auto info = getDocumentInfo(doc);
        if (info) {
            info->changes.push_back({.range = range, .text = QString()});
            info->lastLineLen = docLastLineLen(doc);
        }
    }

    void onLineWrapped(KTextEditor::Document *doc, const KTextEditor::Cursor &position)
    {
        // so a 'newline' has been inserted at position
        // could have been UNIX style or other kind, let's ask the document
        auto text = doc->text({position, {position.line() + 1, 0}});
        onTextInserted(doc, position, text);
    }

    void onLineUnwrapped(KTextEditor::Document *doc, int line)
    {
        // lines line-1 and line got replaced by current content of line-1
        Q_ASSERT(line > 0);
        auto info = getDocumentInfo(doc);
        if (!info)
            return;

        if (line < doc->lines()) {
            LSPRange oldrange{{line - 1, 0}, {line + 1, 0}};
            LSPRange newrange{{line - 1, 0}, {line, 0}};
            auto text = doc->text(newrange);
            info->changes.push_back({.range = oldrange, .text = text});
        } else {
            // the last line was unwrapped
            LSPRange oldrange{{line - 1, 0}, {line, static_cast<int>(info->lastLineLen)}};
            auto text = doc->line(doc->lines() - 1);
            info->changes.push_back({.range = oldrange, .text = text});
            info->lastLineLen = text.length();
        }
    }

    void onDocumentSaved(KTextEditor::Document *doc, bool saveAs)
    {
        if (!saveAs) {
            auto group = findServerGroup(doc);
            if (group) {
                const auto &saveOptions = group->capabilities().textDocumentSync.save;
                group->didSave(doc->url(), (saveOptions && saveOptions->includeText) ? doc->text() : QString());
            }
        }
    }

    void onMessage(bool isLog, const LSPLogMessageParams &params)
    {
        // determine server description
        auto server = qobject_cast<LSPClientServer *>(sender());
        if (isLog) {
            Q_EMIT serverLogMessage(server, params);
        } else {
            Q_EMIT serverShowMessage(server, params);
        }
    }

    void onWorkDoneProgress(const LSPWorkDoneProgressParams &params)
    {
        // determine server description
        auto server = qobject_cast<LSPClientServer *>(sender());
        Q_EMIT serverWorkDoneProgress(server, params);
    }

    static std::pair<QString, QString> getProjectNameDir(const QObject *kateProject)
    {
        return {kateProject->property("name").toString(), kateProject->property("baseDir").toString()};
    }

    QList<LSPWorkspaceFolder> currentWorkspaceFolders()
    {
        QList<LSPWorkspaceFolder> folders;
        if (m_projectPlugin) {
            const auto projects = m_projectPlugin->property("projects").value<QObjectList>();
            for (auto proj : projects) {
                auto props = getProjectNameDir(proj);
                folders.push_back(workspaceFolder(props.second, props.first));
            }
        }
        return folders;
    }

    static LSPWorkspaceFolder workspaceFolder(const QString &baseDir, const QString &name)
    {
        return {.uri = QUrl::fromLocalFile(baseDir), .name = name};
    }

    void updateWorkspace(bool added, const QObject *project)
    {
        auto props = getProjectNameDir(project);
        auto &name = props.first;
        auto &baseDir = props.second;
        qCInfo(LSPCLIENT) << "update workspace" << added << baseDir << name;
        for (const auto &u : std::as_const(m_servers)) {
            for (const auto &si : u) {
                if (auto server = si.server) {
                    const auto &caps = server->capabilities();
                    if (caps.workspaceFolders.changeNotifications && si.useWorkspace) {
                        auto wsfolder = workspaceFolder(baseDir, name);
                        QList<LSPWorkspaceFolder> l{wsfolder}, empty;
                        server->didChangeWorkspaceFolders(added ? l : empty, added ? empty : l);
                    }
                }
            }
        }
    }

    Q_SLOT void onProjectAdded(QObject *project)
    {
        updateWorkspace(true, project);
    }

    Q_SLOT void onProjectRemoved(QObject *project)
    {
        updateWorkspace(false, project);
    }

    void monitorProjects(KTextEditor::Plugin *projectPlugin)
    {
        if (projectPlugin) {
            // clang-format off
            auto c = connect(projectPlugin,
                        SIGNAL(projectAdded(QObject*)),
                        this,
                        SLOT(onProjectAdded(QObject*)),
                        Qt::UniqueConnection);
            c = connect(projectPlugin,
                        SIGNAL(projectRemoved(QObject*)),
                        this,
                        SLOT(onProjectRemoved(QObject*)),
                        Qt::UniqueConnection);
            // clang-format on
        }
    }

    void onWorkspaceFolders(const WorkspaceFoldersReplyHandler &h, bool &handled)
    {
        if (handled) {
            return;
        }

        auto folders = currentWorkspaceFolders();
        h(folders);

        handled = true;
    }

    void onConfiguration(QUrl root, QString serverId, const LSPConfigurationParams &params, const ConfigurationReplyHandler &h, bool &handled)
    {
        if (handled) {
            return;
        }

        const auto &settings = m_servers[root][serverId].settings;
        QList<QJsonValue> configurations;
        for (const auto &item : params.items) {
            auto configValue = settings;
            if (item.section && !item.section->isEmpty()) {
                const auto sectionParts = item.section->split(u'.');
                for (const auto &part : sectionParts) {
                    if (configValue.isObject()) {
                        configValue = configValue.toObject().value(part);
                    } else {
                        configValue = QJsonValue::Null;
                        break;
                    }
                }
            }
            configurations.append(configValue);
        }
        h(configurations);

        handled = true;
    }
};

std::shared_ptr<LSPClientServerManager> LSPClientServerManager::new_(LSPClientPlugin *plugin)
{
    return std::shared_ptr<LSPClientServerManager>(new LSPClientServerManagerImpl(plugin));
}

#include "lspclientservermanager.moc"
#include "moc_lspclientservermanager.cpp"
