/*
    SPDX-FileCopyrightText: 2019 Mark Nauwelaerts <mark.nauwelaerts@gmail.com>
    SPDX-FileCopyrightText: 2026 Christoph Cullmann <cullmann@kde.org>

    SPDX-License-Identifier: MIT
*/

#include "acpclientserver.h"
#include "acpclient_debug.h"
#include "acpclientservermanager.h"

#include <KAboutData>
#include <KLocalizedString>

#include <QIODevice>
#include <QJsonParseError>
#include <QProcess>

#include <utility>

ACPClientServer::ACPClientServer(const ServerInfo &info, ACPClientServerManager *manager, QObject *parent)
    : QObject(parent)
    , m_info(info)
    , m_manager(manager)
    , m_state(ServerState::Disconnected)
{
    qCDebug(ACPCLIENT) << "ACPClientServer created for" << info.name;
}

ACPClientServer::~ACPClientServer()
{
    stop();
    qCDebug(ACPCLIENT) << "ACPClientServer destroyed for" << m_info.name;
}

void ACPClientServer::start()
{
    if (m_state != ServerState::Disconnected) {
        qCWarning(ACPCLIENT) << "Server already starting or connected:" << m_info.name;
        return;
    }

    setState(ServerState::Connecting);
    setupProcessConnection();
}

void ACPClientServer::stop()
{
    qCDebug(ACPCLIENT) << "Stopping ACP server:" << m_info.name;

    if (m_process && m_process->state() != QProcess::NotRunning) {
        Q_EMIT logMessage(i18n("Stopping agent process"), false);

        m_process->terminate();
        if (!m_process->waitForFinished(1000)) {
            Q_EMIT logMessage(i18n("Agent process did not terminate, killing it"), true);
            m_process->kill();
            m_process->waitForFinished(1000);
        }
    }

    // No response will arrive anymore, so nothing can stay pending
    m_pendingRequests.clear();

    // Whatever the agent complained about on its way out is still interesting
    reportErrorOutput(true);

    setState(ServerState::Disconnected);
}

bool ACPClientServer::sendMessage(const QJsonDocument &message)
{
    // A request registered as pending must actually have been sent, otherwise
    // no response would ever come back for it
    if (!m_process || m_process->state() != QProcess::Running || !m_process->isWritable()) {
        qCWarning(ACPCLIENT) << "Cannot send message, server process is not running:" << m_info.name;
        return false;
    }

    // output the JSON data in some readable way
    qCDebug(ACPCLIENT, "Sending message:\n%s\n", message.toJson(QJsonDocument::Indented).constData());

    // write data to channel
    const QByteArray data = message.toJson(QJsonDocument::Compact);
    const QByteArray payload = data + "\n";
    if (m_process->write(payload) != payload.size()) {
        qCWarning(ACPCLIENT) << "Failed to write message to server:" << m_info.name;
        return false;
    }

    Q_EMIT messageSent(message);
    return true;
}

void ACPClientServer::setupProcessConnection()
{
    qCDebug(ACPCLIENT) << "Setting up process connection for:" << m_info.command << m_info.arguments;

    m_process = std::make_unique<QProcess>(this);
    m_process->setProgram(m_info.command);
    m_process->setArguments(m_info.arguments);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);

    // Only read from stdout for JSON-RPC messages
    connect(m_process.get(), &QProcess::readyReadStandardOutput, this, &ACPClientServer::onProcessReadyRead);
    // Read stderr for error messages
    connect(m_process.get(), &QProcess::readyReadStandardError, this, &ACPClientServer::onProcessErrorOutput);
    connect(m_process.get(), &QProcess::errorOccurred, this, &ACPClientServer::onProcessError);
    connect(m_process.get(), &QProcess::finished, this, &ACPClientServer::onProcessFinished);

    // handle start done
    connect(m_process.get(), &QProcess::started, this, [this]() {
        Q_EMIT logMessage(i18n("Agent started with process id %1", m_process->processId()), false);
        setState(ServerState::Connected);
        initializeServer();
    });

    // trigger starting. A failure to start arrives as QProcess::FailedToStart
    // in onProcessError(), which logs the reason along with the error output.
    const QString commandLine = (QStringList{m_info.command} + m_info.arguments).join(QLatin1Char(' '));
    Q_EMIT logMessage(i18n("Starting agent: %1", commandLine), false);
    m_process->start();
}

void ACPClientServer::initializeServer()
{
    if (m_state != ServerState::Connected) {
        return;
    }

    setState(ServerState::Initializing);

    ACP::InitializeParams params;
    params.protocolVersion = ACP::protocolVersionInt();
    params.clientInfo.name = QStringLiteral("kate");
    params.clientInfo.title = QStringLiteral("Kate ACP Client");
    params.clientInfo.version = KAboutData::applicationData().version();

    // Set client capabilities
    params.clientCapabilities.fs.readTextFile = false;
    params.clientCapabilities.fs.writeTextFile = false;
    params.clientCapabilities.terminal = false;
    params.clientCapabilities.sessionConfigOptions.boolean.supported = false;
    params.clientCapabilities.sessionCompaction.supported = false;
    params.clientCapabilities.sessionNotices.supported = false;

    qint64 requestId = ACP::ACPProtocol::generateRequestId();
    QJsonDocument request = ACP::ACPProtocol::createInitializeRequest(params, requestId);

    // Track the request
    m_pendingRequests[requestId] = [this](const QJsonDocument &response) {
        ACP::InitializeResult result;
        if (ACP::ACPProtocol::parseInitializeResponse(response, result)) {
            m_capabilities = result.capabilities;
            m_protocolVersion = result.protocolVersion;
            setState(ServerState::Initialized);
            Q_EMIT initialized(result);
        } else {
            setState(ServerState::Error);
            Q_EMIT errorOccurred(i18n("Failed to parse initialize response"));
        }
    };

    // If nothing was sent, no response will arrive; do not wait for it
    if (!sendMessage(request)) {
        m_pendingRequests.erase(requestId);
        setState(ServerState::Error);
        Q_EMIT errorOccurred(i18n("Failed to send initialize request"));
    }
}

void ACPClientServer::onProcessReadyRead()
{
    if (m_process) {
        readFromProcess();
    }
}

void ACPClientServer::readFromProcess()
{
    if (!m_process)
        return;

    // read the process output line wise
    while (m_process->canReadLine()) {
        const QByteArray line = m_process->readLine();
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error == QJsonParseError::NoError) {
            handleMessage(doc);
        } else {
            qCWarning(ACPCLIENT) << "JSON parse error:" << parseError.errorString();
        }
    }
}

void ACPClientServer::drainRemainingOutput()
{
    if (!m_process) {
        return;
    }

    // A message that is not followed by a newline is still a message once no
    // more data can arrive
    const auto rest = m_process->readAllStandardOutput();
    if (rest.isEmpty()) {
        return;
    }

    const auto lines = rest.split('\n');
    for (const QByteArray &line : lines) {
        if (line.trimmed().isEmpty()) {
            continue;
        }
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error == QJsonParseError::NoError) {
            handleMessage(doc);
        } else {
            qCWarning(ACPCLIENT) << "JSON parse error in trailing output:" << parseError.errorString();
        }
    }
}

void ACPClientServer::onProcessErrorOutput()
{
    if (!m_process) {
        return;
    }

    m_errorOutput.append(QString::fromUtf8(m_process->readAllStandardError()));
    reportErrorOutput();
}

void ACPClientServer::reportErrorOutput(bool flush)
{
    // Cut out the complete lines, so that a line is never reported in pieces
    const int lastBreak = m_errorOutput.lastIndexOf(QLatin1Char('\n'));
    QString text;
    if (lastBreak >= 0) {
        text = m_errorOutput.left(lastBreak);
        m_errorOutput.remove(0, lastBreak + 1);
    }

    if (flush && !m_errorOutput.isEmpty()) {
        if (!text.isEmpty()) {
            text.append(QLatin1Char('\n'));
        }
        text.append(m_errorOutput);
        m_errorOutput.clear();
    }

    if (text.isEmpty()) {
        return;
    }

    qCWarning(ACPCLIENT) << "ACP server stderr:" << text;

    // Agents use their error output for ordinary logging as well, so it is
    // reported as a log line rather than as an error, which would pull the
    // output view open for every line they write
    Q_EMIT logMessage(text, false);
}

void ACPClientServer::onProcessError(QProcess::ProcessError error)
{
    qCWarning(ACPCLIENT) << "Process error:" << error << ":" << m_process->errorString();

    // An agent that cannot be launched is the case this log exists for, so it
    // is told apart from an agent that ran into trouble later
    if (error == QProcess::FailedToStart) {
        Q_EMIT logMessage(i18n("Failed to start agent: %1", m_process->errorString()), true);
    } else {
        Q_EMIT logMessage(i18n("Agent process error: %1", m_process->errorString()), true);
    }
    reportErrorOutput(true);

    setState(ServerState::Error);
    Q_EMIT errorOccurred(m_process->errorString());
}

void ACPClientServer::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    qCDebug(ACPCLIENT) << "Process finished with exit code:" << exitCode;

    // Deliver output that arrived without a trailing line break
    readFromProcess();
    drainRemainingOutput();

    // Anything the agent said before exiting usually explains why
    reportErrorOutput(true);

    // No response will arrive anymore, so nothing can stay pending
    m_pendingRequests.clear();

    if (exitStatus == QProcess::CrashExit) {
        Q_EMIT logMessage(i18n("Agent process crashed"), true);
    } else {
        Q_EMIT logMessage(i18n("Agent process exited with code %1", exitCode), exitCode != 0);
    }

    setState(ServerState::Disconnected);
    Q_EMIT disconnected();
}

void ACPClientServer::handleMessage(const QJsonDocument &doc)
{
    // output the JSON data in some readable way
    qCDebug(ACPCLIENT, "Handling message:\n%s\n", doc.toJson(QJsonDocument::Indented).constData());

    ACP::ACPMessage message;
    if (ACP::ACPProtocol::parseMessage(doc, message)) {
        // Check if it's a response to a pending request
        if (message.isResponse && message.id != 0) {
            auto it = m_pendingRequests.find(message.id);
            if (it != m_pendingRequests.end()) {
                // Take the callback out first: invoking it may emit signals
                // that send more requests or stop the server, which would
                // invalidate the iterator and modify the map
                auto callback = std::move(it->second);
                m_pendingRequests.erase(it);
                callback(doc);
                return;
            }
        }

        // Emit message received signal for notifications and other messages
        Q_EMIT messageReceived(doc);
    } else {
        qCWarning(ACPCLIENT) << "Failed to parse ACP message";
    }
}

void ACPClientServer::setState(ServerState state)
{
    if (m_state != state) {
        m_state = state;
        Q_EMIT stateChanged(state);
    }
}

#include "moc_acpclientserver.cpp"
