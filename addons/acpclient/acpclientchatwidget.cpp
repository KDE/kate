/*
    SPDX-FileCopyrightText: 2019 Mark Nauwelaerts <mark.nauwelaerts@gmail.com>
    SPDX-FileCopyrightText: 2026 Christoph Cullmann <cullmann@kde.org>

    SPDX-License-Identifier: MIT
*/

#include "acpclientchatwidget.h"
#include "acpchatmessagewidget.h"
#include "acpclient_debug.h"
#include "acpclientplugin.h"
#include "acpclientprotocol.h"
#include "acpclientserver.h"
#include "acpclientservermanager.h"

#include <KLocalizedString>

#include <QAbstractItemView>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLayout>
#include <QListWidgetItem>
#include <QMenu>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <utility>

#include "ui_acpclientchat.h"

/**
 * @brief Drop the cached layout measurements of a widget and its children
 *
 * Changing the text of a label invalidates the layout of its immediate parent
 * only. The box layouts further up keep the height they cached for a given
 * width until the posted layout request is delivered, which happens after
 * control returns to the event loop. Measuring a message right after it
 * changed therefore yields its previous height, and the message gets clipped.
 */
static void invalidateLayouts(QWidget *widget)
{
    const QList<QWidget *> children = widget->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
    for (QWidget *child : children) {
        invalidateLayouts(child);
    }

    if (QLayout *layout = widget->layout()) {
        layout->invalidate();
        layout->activate();
    }
}

ACPClientChatWidget::ACPClientChatWidget(ACPClientPlugin *plugin, KTextEditor::MainWindow *mainWindow, QWidget *parent)
    : QWidget(parent)
    , m_plugin(plugin)
    , m_mainWindow(mainWindow)
    , m_ui(new Ui::ACPChatWidget)
{
    qCDebug(ACPCLIENT) << "ACPClientChatWidget created";

    m_ui->setupUi(this);

    // Keep the buttons next to the input packed at its top edge. A box layout
    // spreads items that cannot grow over the space it was given, which would
    // scatter them down the side of the input.
    m_ui->inputLayout->setAlignment(m_ui->inputButtonLayout, Qt::AlignTop);

    // Complete slash commands while the user types in the message input
    m_commandCompletionModel = new QStringListModel(this);
    m_commandCompleter = new QCompleter(m_commandCompletionModel, this);
    m_commandCompleter->setCaseSensitivity(Qt::CaseSensitive);
    m_commandCompleter->setCompletionMode(QCompleter::PopupCompletion);
    m_commandCompleter->setWidget(m_ui->messageInput);
    connect(m_commandCompleter, QOverload<const QString &>::of(&QCompleter::activated), this, &ACPClientChatWidget::insertCommand);

    // Get server manager
    if (m_plugin) {
        m_serverManager = m_plugin->serverManager();
        if (m_serverManager) {
            // Set initial server if one is active
            ACPClientServer *initialServer = m_serverManager->activeServer();
            if (initialServer) {
                setServer(initialServer);
                setupServerConnections();
            }
            // Connect to activeServerChanged to update action states when server initialization changes
            connect(m_serverManager, &ACPClientServerManager::activeServerChanged, this, [this](ACPClientServer *server) {
                Q_UNUSED(server);
                updateActionStates();
            });
        }
    }

    // Get status label
    m_statusLabel = m_ui->statusLabel;

    // Connect signals
    connect(m_ui->sendButton, &QPushButton::clicked, this, &ACPClientChatWidget::sendMessage);
    connect(m_ui->newSessionButton, &QPushButton::clicked, this, &ACPClientChatWidget::startNewSession);
    connect(m_ui->endSessionButton, &QPushButton::clicked, this, &ACPClientChatWidget::endSession);
    connect(m_ui->clearChatButton, &QPushButton::clicked, this, &ACPClientChatWidget::clearChat);
    connect(m_ui->commandsButton, &QToolButton::clicked, this, &ACPClientChatWidget::showCommandsMenu);
    connect(m_ui->cancelPromptButton, &QPushButton::clicked, this, &ACPClientChatWidget::cancelPrompt);
    connect(m_ui->loadEarlierButton, &QPushButton::clicked, this, &ACPClientChatWidget::loadEarlierMessages);

    // An agent is expected to answer session/load once it replayed the
    // conversation, but the replay must not be left hanging if it does not
    m_replayIdleTimer = new QTimer(this);
    m_replayIdleTimer->setSingleShot(true);
    m_replayIdleTimer->setInterval(1000);
    connect(m_replayIdleTimer, &QTimer::timeout, this, [this]() {
        qCDebug(ACPCLIENT) << "Session replay timed out, displaying what arrived";
        flushHistoryBuffer();
    });

    // Whether reasoning is shown expanded is stored by the plugin, so that it
    // is remembered and shared by all chat widgets
    if (m_plugin) {
        m_expandThoughts = m_plugin->expandThoughts();
        m_ui->showThinkingButton->setChecked(m_expandThoughts);

        connect(m_ui->showThinkingButton, &QToolButton::toggled, this, [this](bool checked) {
            m_plugin->setExpandThoughts(checked);
        });

        connect(m_plugin, &ACPClientPlugin::update, this, [this]() {
            if (m_expandThoughts == m_plugin->expandThoughts()) {
                return;
            }

            m_expandThoughts = m_plugin->expandThoughts();

            const QSignalBlocker blocker(m_ui->showThinkingButton);
            m_ui->showThinkingButton->setChecked(m_expandThoughts);

            applyThoughtVisibility();
        });
    }
    connect(m_ui->messageInput, &QTextEdit::textChanged, this, &ACPClientChatWidget::updateCommandCompletion);
    connect(m_ui->messageInput, &QTextEdit::cursorPositionChanged, this, &ACPClientChatWidget::updateCommandCompletion);

    // The session selectors are created when the agent reports its settings,
    // see rebuildSessionSelectors()

    // Set up QTextEdit for message input
    m_ui->messageInput->setPlaceholderText(i18n("Type your message here... (Ctrl+Enter to send, Shift+Enter for new line)"));
    m_ui->messageInput->setTabChangesFocus(true);
    m_ui->messageInput->setAcceptRichText(false);

    // Set up model with message history (for potential future use)
    m_historyModel = new QStringListModel(m_messageHistory, this);

    // Connect to textChanged signal for send button enablement
    connect(m_ui->messageInput, &QTextEdit::textChanged, this, &ACPClientChatWidget::onInputTextChanged);

    // Get the list widget from UI
    m_chatListWidget = m_ui->chatListWidget;
    m_chatListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_chatListWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_chatListWidget->setUniformItemSizes(false);

    // Scroll smoothly: the default per-item scrolling jumps a whole message
    // per wheel notch, which is unusable for long messages.
    m_chatListWidget->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_chatListWidget->verticalScrollBar()->setSingleStep(m_chatListWidget->fontMetrics().height());

    // Only follow new messages while the view is at the bottom. Appending
    // content does not change the scrollbar value, so this keeps the state the
    // user left the view in, and programmatic scrolling re-arms it.
    connect(m_chatListWidget->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        QScrollBar *scrollBar = m_chatListWidget->verticalScrollBar();
        m_followChatBottom = value >= scrollBar->maximum() - scrollBar->singleStep();
    });

    // Install event filter on chat list widget for context menu, and on its
    // viewport to learn about the width available to messages
    m_chatListWidget->installEventFilter(this);
    m_chatListWidget->viewport()->installEventFilter(this);

    // Update UI state - initialize actions as disabled (no server yet)
    updateSessionState();
    updateActionStates();
}

ACPClientChatWidget::~ACPClientChatWidget()
{
    qCDebug(ACPCLIENT) << "ACPClientChatWidget destroyed";

    // Clean up all message widgets
    clearMessages();

    delete m_ui;
}

void ACPClientChatWidget::startNewSession()
{
    qCDebug(ACPCLIENT) << "Starting new chat session";

    if (!m_serverManager) {
        appendMessage(QStringLiteral("System"), i18n("No ACP server manager available"));
        return;
    }

    ACPClientServer *server = m_serverManager->activeServer();
    if (!server) {
        appendMessage(QStringLiteral("System"), i18n("No active ACP server. Please connect to an agent first."));
        return;
    }

    // Set the server and establish connections
    setServer(server);
    setupServerConnections();

    // A new session replaces any current one; the guard below would otherwise
    // reject the sessionCreated for it
    setSessionId(QString());

    // Disconnect any existing sessionCreated connection to avoid duplicates
    disconnect(m_serverManager, &ACPClientServerManager::sessionCreated, this, nullptr);

    // Connect to sessionCreated signal to get the actual session ID
    connect(m_serverManager, &ACPClientServerManager::sessionCreated, this, [this](const QString &sessionId) {
        if (!m_sessionId.isEmpty()) {
            // Already have a session, ignore
            return;
        }
        setSessionId(sessionId);
        appendMessage(QStringLiteral("System"), i18n("New ACP session started: %1", sessionId));
        updateSessionState();
    });

    // Create a new session
    m_serverManager->createSession();
    appendMessage(QStringLiteral("System"), i18n("Creating new ACP session..."));
}

void ACPClientChatWidget::setSessionId(const QString &sessionId)
{
    if (m_sessionId != sessionId) {
        m_sessionId = sessionId;
        // Clear stored tool calls when session changes
        m_toolCalls.clear();
        m_runningToolCalls.clear();
        // The conversation belongs to the previous session
        m_replayingSession = false;
        m_replayIdleTimer->stop();
        m_historyUpdates.clear();
        m_firstRenderedUpdate = 0;
        updateHistoryButton();
        // Echo tracking refers to messages of the previous session
        m_locallyShownUserMessage = nullptr;
        m_echoedUserMessageIds.clear();
        // Whatever the agent was working on does not belong to this session
        m_promptRunning = false;
        m_cancelRequested = false;
        m_cancellingForQueue = false;
        // Streamed chunks of the previous conversation must not extend it
        m_lastMessageId.clear();
        removePendingMessage();
        // Messages were queued for the previous session
        clearQueuedMessages();
        // Drop configuration and command state from the previous session
        clearSessionConfigUi();
        clearAvailableCommands();
        updateSessionState();
    }
}

QString ACPClientChatWidget::sessionId() const
{
    return m_sessionId;
}

void ACPClientChatWidget::initializeWithSession(const QString &sessionId)
{
    if (!m_serverManager) {
        appendMessage(QStringLiteral("System"), i18n("No ACP server manager available"));
        return;
    }

    ACPClientServer *server = m_serverManager->activeServer();
    if (!server) {
        appendMessage(QStringLiteral("System"), i18n("No active ACP server. Please connect to an agent first."));
        return;
    }

    // Set the server and establish connections
    setServer(server);
    setupServerConnections();

    // The agent replays the conversation of the session being loaded, so drop
    // what is on screen instead of mixing two conversations
    clearChat();

    // Set the session ID
    setSessionId(sessionId);
    appendMessage(QStringLiteral("System"), i18n("Using session: %1", sessionId));
    updateSessionState();

    // Collect the conversation the agent is about to replay
    beginSessionReplay();
}

void ACPClientChatWidget::appendMessage(const QString &sender, const QString &message, bool isUser)
{
    ACPChatMessageWidget *msgWidget =
        new ACPChatMessageWidget(isUser ? ACPChatMessageWidget::MessageType::User : ACPChatMessageWidget::MessageType::Agent, m_chatListWidget);

    msgWidget->setTimestamp(QDateTime::currentDateTime());
    msgWidget->setSender(isUser ? i18n("You") : sender);
    msgWidget->setContent(message);

    addMessageWidget(msgWidget);
}

void ACPClientChatWidget::addMessageWidget(ACPChatMessageWidget *widget)
{
    if (!widget || !m_chatListWidget) {
        return;
    }

    // The placeholder and the queued messages belong at the bottom, so they
    // have to make room for a message that arrives now
    const bool manageTrailing = !m_updatingTrailingMessages;
    if (manageTrailing) {
        m_updatingTrailingMessages = true;
        takeTrailingMessages();
    }

    // Create a container widget to hold the message widget
    // This ensures proper size calculation
    QWidget *container = new QWidget(m_chatListWidget);
    container->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    QVBoxLayout *containerLayout = new QVBoxLayout(container);
    containerLayout->setContentsMargins(0, 0, 0, 0);
    containerLayout->setSpacing(0);
    containerLayout->addWidget(widget);

    // Create a list widget item
    QListWidgetItem *item = new QListWidgetItem(m_chatListWidget);

    // Add the container to the list
    m_chatListWidget->addItem(item);
    m_chatListWidget->setItemWidget(item, container);

    // Store the mappings
    m_widgetToContainerMap[widget] = container;
    m_containerToItemMap[container] = item;

    widget->show();
    m_messageWidgets.append(widget);

    // Re-measure the item when the message changes height, e.g. when the user
    // expands a collapsed tool call input or output
    connect(widget, &ACPChatMessageWidget::contentSizeChanged, this, [this, widget]() {
        updateWidgetSizeHint(widget);
    });

    // Measure once the widget has been laid out by the event loop. The message
    // may be gone by then, for example the placeholder that is removed as soon
    // as the answer arrives, so look it up again instead of capturing it.
    QTimer::singleShot(0, this, [this, container = QPointer<QWidget>(container)]() {
        if (!container) {
            return;
        }

        auto itemIt = m_containerToItemMap.constFind(container);
        if (itemIt == m_containerToItemMap.constEnd()) {
            return;
        }

        updateItemSizeHint(itemIt.value(), container);
        scrollToBottom();
    });

    if (manageTrailing) {
        restoreTrailingMessages();
        m_updatingTrailingMessages = false;
    }

    // A part of the answer appearing means the agent finished the part before
    // it, which is a point at which it can be interrupted cheaply.
    //
    // A tool call is deliberately not one of them: its message appears when
    // the call starts, so interrupting here would cancel the agent while the
    // tool is running. Its own boundary is reported once it reached a terminal
    // status, see handleToolCallStatusUpdate().
    switch (widget->type()) {
    case ACPChatMessageWidget::MessageType::Agent:
    case ACPChatMessageWidget::MessageType::Thought:
    case ACPChatMessageWidget::MessageType::Plan:
        noteTurnBoundary();
        break;
    default:
        break;
    }
}

void ACPClientChatWidget::takeTrailingMessages()
{
    removePendingMessage();

    for (const QPointer<ACPChatMessageWidget> &widget : std::as_const(m_queuedMessageWidgets)) {
        if (widget) {
            removeMessageWidget(widget);
        }
    }
    m_queuedMessageWidgets.clear();
}

void ACPClientChatWidget::restoreTrailingMessages()
{
    if (m_promptRunning) {
        showPendingMessage();
    }

    for (const QString &message : std::as_const(m_queuedMessages)) {
        ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::Queued, m_chatListWidget);
        msgWidget->setTimestamp(QDateTime::currentDateTime());
        msgWidget->setSender(i18n("You"));
        msgWidget->setContent(message);

        connect(msgWidget, &ACPChatMessageWidget::queuedMessageCancelled, this, [this, msgWidget]() {
            cancelQueuedMessage(msgWidget);
        });

        m_queuedMessageWidgets.append(msgWidget);
        addMessageWidget(msgWidget);
    }
}

void ACPClientChatWidget::rebuildTrailingMessages()
{
    if (m_updatingTrailingMessages) {
        return;
    }

    m_updatingTrailingMessages = true;
    takeTrailingMessages();
    restoreTrailingMessages();
    m_updatingTrailingMessages = false;
}

void ACPClientChatWidget::queueMessage(const QString &message)
{
    m_queuedMessages.append(message);

    // Rebuild the bottom of the chat, which creates the bubble for it
    rebuildTrailingMessages();

    updatePromptState();
}

void ACPClientChatWidget::clearQueuedMessages()
{
    if (m_queuedMessages.isEmpty() && m_queuedMessageWidgets.isEmpty()) {
        return;
    }

    m_queuedMessages.clear();

    for (const QPointer<ACPChatMessageWidget> &widget : std::as_const(m_queuedMessageWidgets)) {
        if (widget) {
            removeMessageWidget(widget);
        }
    }
    m_queuedMessageWidgets.clear();
}

void ACPClientChatWidget::flushQueuedMessages()
{
    if (m_queuedMessages.isEmpty() || m_promptRunning) {
        return;
    }

    // Everything that was written while waiting belongs to one thought, so it
    // is sent as one prompt rather than one prompt per turn, which would make
    // the agent answer each part without knowing the rest
    const QString message = m_queuedMessages.join(QStringLiteral("\n\n"));
    m_queuedMessages.clear();

    // Drop the bubbles, deliverMessage() shows the user message they became
    for (const QPointer<ACPChatMessageWidget> &widget : std::as_const(m_queuedMessageWidgets)) {
        if (widget) {
            removeMessageWidget(widget);
        }
    }
    m_queuedMessageWidgets.clear();

    deliverMessage(message);
}

void ACPClientChatWidget::cancelQueuedMessage(ACPChatMessageWidget *widget)
{
    const int index = m_queuedMessageWidgets.indexOf(widget);
    if (index < 0) {
        return;
    }

    // The bubbles and the texts are built from one another, so they share an
    // order and the text to drop is the one at the same place
    m_queuedMessageWidgets.removeAt(index);
    if (index < m_queuedMessages.size()) {
        m_queuedMessages.removeAt(index);
    }

    // Leave the bubble where it is, marked as cancelled. It is no longer part
    // of the trailing messages, so rebuilding those does not touch it.
    widget->setQueuedCancelled(true);

    updatePromptState();
}

void ACPClientChatWidget::beginSessionReplay()
{
    // Everything the agent replays is collected here until the replay is over,
    // so that a long conversation does not have to be built message by message
    // only to have most of it end up far out of view
    m_replayingSession = true;
    m_historyUpdates.clear();
    m_firstRenderedUpdate = 0;
    m_replayIdleTimer->start();
    updateHistoryButton();
}

void ACPClientChatWidget::flushHistoryBuffer()
{
    if (!m_replayingSession) {
        return;
    }

    m_replayingSession = false;
    m_replayIdleTimer->stop();

    // Only the end of the conversation is built, the rest stays here and is
    // built on demand, see loadEarlierMessages()
    const int start = qMax(0, m_historyUpdates.size() - s_historyRenderCap);
    renderHistoryFrom(start);
}

void ACPClientChatWidget::renderHistoryFrom(int index)
{
    index = qBound(0, index, m_historyUpdates.size());

    // The messages are rebuilt from the updates they were built from, so the
    // conversation on screen is replaced rather than extended
    clearMessages();
    m_lastMessageId.clear();
    m_toolCalls.clear();
    m_runningToolCalls.clear();
    m_locallyShownUserMessage = nullptr;
    m_echoedUserMessageIds.clear();

    m_firstRenderedUpdate = index;

    // Replaying updates must not look like the agent doing something now: it
    // must neither interrupt a running turn nor apply the state the session
    // had back then
    m_renderingHistory = true;
    for (int i = index; i < m_historyUpdates.size(); ++i) {
        dispatchSessionUpdate(m_historyUpdates.at(i));
    }
    m_renderingHistory = false;

    updateHistoryButton();

    // The messages waiting to be sent belong at the end of the conversation
    rebuildTrailingMessages();
}

void ACPClientChatWidget::loadEarlierMessages()
{
    if (m_firstRenderedUpdate <= 0) {
        return;
    }

    // Keep the message the user is looking at in place. It is the first one
    // that is currently built, which ends up this far down after the rebuild.
    const int alreadyBuilt = m_messageWidgets.size();

    renderHistoryFrom(m_firstRenderedUpdate - s_historyRenderCap);

    // Measuring happens from a zero timer, so the scroll position can only be
    // restored once the messages that were added have a height
    const int firstKept = m_messageWidgets.size() - alreadyBuilt;
    QTimer::singleShot(0, this, [this, firstKept]() {
        if (firstKept <= 0 || firstKept >= m_chatListWidget->count()) {
            return;
        }

        m_followChatBottom = false;
        m_chatListWidget->scrollToItem(m_chatListWidget->item(firstKept), QAbstractItemView::PositionAtTop);
    });
}

void ACPClientChatWidget::updateHistoryButton()
{
    const int hidden = m_firstRenderedUpdate;

    m_ui->loadEarlierButton->setVisible(hidden > 0);
    // The count is the whole remainder, while pressing the button displays one
    // batch of it, so it states what is hidden rather than what is loaded
    m_ui->loadEarlierButton->setText(i18ncp("@action:button", "Load earlier message (%1 hidden)", "Load earlier messages (%1 hidden)", hidden));
}

bool ACPClientChatWidget::isToolCallFinished(const QString &status)
{
    // "completed" and "failed" are the terminal statuses defined by ACP,
    // "error" is accepted as well because agents have been seen to report it.
    // An empty status is treated as running: an agent that says nothing about
    // a call it just announced is about to work on it.
    return status == QStringLiteral("completed") || status == QStringLiteral("failed") || status == QStringLiteral("error");
}

void ACPClientChatWidget::noteTurnBoundary()
{
    // Messages rebuilt from the history are not the agent doing something now
    if (m_renderingHistory) {
        return;
    }

    // Nothing to inject, or the agent is already on its way out of the turn
    if (m_queuedMessages.isEmpty() || !m_promptRunning || m_cancelRequested) {
        return;
    }

    if (!m_serverManager || m_sessionId.isEmpty()) {
        return;
    }

    // Let a tool finish. The agent keeps talking while a tool runs, so a
    // message arriving now is not a point at which it can be interrupted
    // cheaply: cancelling would abandon work that is already under way.
    if (!m_runningToolCalls.isEmpty()) {
        qCDebug(ACPCLIENT) << "Not interrupting the prompt turn," << m_runningToolCalls.size() << "tool calls are still running";
        return;
    }

    qCDebug(ACPCLIENT) << "Interrupting the prompt turn to send" << m_queuedMessages.size() << "queued messages";

    // The agent finished a part of its answer, which is the earliest point at
    // which interrupting it costs nothing. The queue is sent once the agent
    // answers the prompt request it is still holding, see promptFinished().
    m_cancellingForQueue = true;
    m_serverManager->cancelPrompt(m_sessionId);

    m_cancelRequested = true;
    updatePromptState();
}

void ACPClientChatWidget::removeMessageWidget(ACPChatMessageWidget *widget)
{
    if (!widget || !m_chatListWidget) {
        return;
    }

    m_messageWidgets.removeAll(widget);

    QWidget *container = m_widgetToContainerMap.take(widget);
    if (!container) {
        widget->deleteLater();
        return;
    }

    QListWidgetItem *item = m_containerToItemMap.take(container);
    if (item) {
        // Destroys the container, and with it the message widget inside it
        m_chatListWidget->removeItemWidget(item);
        delete m_chatListWidget->takeItem(m_chatListWidget->row(item));
    } else {
        container->deleteLater();
    }
}

void ACPClientChatWidget::showPendingMessage()
{
    if (m_pendingMessage || !m_chatListWidget) {
        return;
    }

    ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::Pending, m_chatListWidget);
    msgWidget->setTimestamp(QDateTime::currentDateTime());
    msgWidget->setSender(i18n("Agent"));

    m_pendingMessage = msgWidget;
    addMessageWidget(msgWidget);
}

void ACPClientChatWidget::removePendingMessage()
{
    if (!m_pendingMessage) {
        return;
    }

    ACPChatMessageWidget *widget = m_pendingMessage;
    m_pendingMessage = nullptr;
    removeMessageWidget(widget);
}

ACPChatMessageWidget *ACPClientChatWidget::lastContentMessage() const
{
    for (auto it = m_messageWidgets.rbegin(); it != m_messageWidgets.rend(); ++it) {
        // The placeholder and the queued messages are kept at the bottom, but
        // they are not part of the conversation yet
        const ACPChatMessageWidget::MessageType type = (*it)->type();
        if (type != ACPChatMessageWidget::MessageType::Pending && type != ACPChatMessageWidget::MessageType::Queued) {
            return *it;
        }
    }

    return nullptr;
}

void ACPClientChatWidget::clearMessages()
{
    // Delete all message widgets and their containers
    for (ACPChatMessageWidget *widget : std::as_const(m_messageWidgets)) {
        QWidget *container = m_widgetToContainerMap.value(widget);
        if (container) {
            container->deleteLater();
        }
        widget->deleteLater();
    }
    m_messageWidgets.clear();
    m_widgetToContainerMap.clear();
    m_containerToItemMap.clear();
    m_pendingMessage = nullptr;
    m_queuedMessageWidgets.clear();

    // Clear the list widget
    if (m_chatListWidget) {
        m_chatListWidget->clear();
    }
}

void ACPClientChatWidget::updateWidgetSizeHint(ACPChatMessageWidget *widget)
{
    if (!widget || !m_chatListWidget) {
        return;
    }

    QWidget *container = m_widgetToContainerMap.value(widget);
    if (container) {
        auto itemIt = m_containerToItemMap.find(container);
        if (itemIt != m_containerToItemMap.end()) {
            QListWidgetItem *item = itemIt.value();
            updateItemSizeHint(item, container);
        }
    }
}

void ACPClientChatWidget::scrollToBottom()
{
    if (!m_chatListWidget) {
        return;
    }

    // Do not drag the view along while the user is reading further up
    if (!m_followChatBottom) {
        return;
    }

    // Use a small delay to ensure layout is complete
    QTimer::singleShot(0, this, [this]() {
        if (m_followChatBottom) {
            m_chatListWidget->scrollToBottom();
        }
    });
}

void ACPClientChatWidget::jumpToBottom()
{
    if (!m_chatListWidget) {
        return;
    }

    // The user asked for this, so follow new messages again from here on
    m_followChatBottom = true;
    m_chatListWidget->scrollToBottom();
}

void ACPClientChatWidget::updateAllItemSizeHints()
{
    if (!m_chatListWidget) {
        return;
    }

    // Update all item size hints based on the current viewport width
    if (m_chatListWidget->viewport()->width() <= 0) {
        return;
    }

    for (int i = 0; i < m_chatListWidget->count(); ++i) {
        QListWidgetItem *item = m_chatListWidget->item(i);
        if (!item) {
            continue;
        }

        // The item widget is the container the message was measured with
        if (QWidget *container = m_chatListWidget->itemWidget(item)) {
            updateItemSizeHint(item, container);
        }
    }

    // After updating all sizes, ensure we're still scrolled to the bottom
    scrollToBottom();
}

void ACPClientChatWidget::updateItemSizeHint(QListWidgetItem *item, QWidget *container)
{
    if (!item || !container || !m_chatListWidget) {
        return;
    }

    container->ensurePolished();

    const int availableWidth = m_chatListWidget->viewport()->width();
    if (availableWidth <= 0) {
        // Not laid out yet, the natural size is the best guess available
        container->adjustSize();
        item->setSizeHint(container->sizeHint());
        return;
    }

    // Lay the message out at the width it is displayed with, otherwise word
    // wrapped text reports the height of a single long line
    if (container->width() != availableWidth) {
        container->resize(availableWidth, container->height());
    }

    // Discard heights cached for the previous content
    invalidateLayouts(container);

    // Ask for the height the message needs at this width, rather than the
    // height it would like at its preferred width
    int height = container->heightForWidth(availableWidth);
    if (height <= 0) {
        container->adjustSize();
        height = container->sizeHint().height();
    }

    item->setSizeHint(QSize(availableWidth, height));
}

void ACPClientChatWidget::updateLastUserMessageStatus(MessageStatus status)
{
    // No conversion needed - both use the same MessageStatus enum now

    // Find the last user message and update its status
    for (auto it = m_messageWidgets.rbegin(); it != m_messageWidgets.rend(); ++it) {
        if ((*it)->type() == ACPChatMessageWidget::MessageType::User) {
            (*it)->setStatus(status);
            break;
        }
    }
}

QString ACPClientChatWidget::getAllChatText() const
{
    QString allText;
    for (ACPChatMessageWidget *widget : std::as_const(m_messageWidgets)) {
        if (!allText.isEmpty()) {
            allText += QLatin1String("\n\n");
        }
        // Format: [timestamp] sender: content
        allText +=
            QStringLiteral("[%1] %2: %3")
                .arg(widget->findChild<QLabel *>(QStringLiteral("timestampLabel")) ? widget->findChild<QLabel *>(QStringLiteral("timestampLabel"))->text()
                                                                                   : QString(),
                     widget->findChild<QLabel *>(QStringLiteral("senderLabel")) ? widget->findChild<QLabel *>(QStringLiteral("senderLabel"))->text()
                                                                                : QString(),
                     widget->content());
    }
    return allText;
}

void ACPClientChatWidget::copyChatText()
{
    QString text = getAllChatText();
    if (!text.isEmpty()) {
        QClipboard *clipboard = QApplication::clipboard();
        clipboard->setText(text);
    }
}

void ACPClientChatWidget::updateStatus(const QString &text)
{
    if (m_statusLabel) {
        m_statusLabel->setText(text);
    }
}

void ACPClientChatWidget::onInputTextChanged()
{
    // The send button depends on the input being non-empty, on a session being
    // active and on the agent not already working
    updatePromptState();
}

namespace
{

QString joinStringArray(const QJsonArray &arr)
{
    QStringList items;
    for (const QJsonValue &val : arr) {
        if (val.isString()) {
            const QString str = val.toString();
            if (!str.isEmpty()) {
                items << str;
            }
        }
    }
    return items.join(QLatin1Char(' '));
}

QString extractCommandFromToolCall(const QJsonObject &toolCall)
{
    if (toolCall.contains(u"rawInput") && toolCall[u"rawInput"].isObject()) {
        const QJsonObject rawInput = toolCall[u"rawInput"].toObject();
        if (rawInput.contains(u"command") && rawInput[u"command"].isString()) {
            const QString cmd = rawInput[u"command"].toString();
            if (!cmd.isEmpty()) {
                return cmd;
            }
        }
        if (rawInput.contains(u"args") && rawInput[u"args"].isArray()) {
            const QString cmd = joinStringArray(rawInput[u"args"].toArray());
            if (!cmd.isEmpty()) {
                return cmd;
            }
        }
    }

    if (toolCall.contains(u"arguments") && toolCall[u"arguments"].isObject()) {
        const QJsonObject argsObj = toolCall[u"arguments"].toObject();
        if (argsObj.contains(u"command") && argsObj[u"command"].isString()) {
            const QString cmd = argsObj[u"command"].toString();
            if (!cmd.isEmpty()) {
                return cmd;
            }
        }
        if (argsObj.contains(u"cmd") && argsObj[u"cmd"].isString()) {
            const QString cmd = argsObj[u"cmd"].toString();
            if (!cmd.isEmpty()) {
                return cmd;
            }
        }
        if (argsObj.contains(u"args") && argsObj[u"args"].isArray()) {
            const QString cmd = joinStringArray(argsObj[u"args"].toArray());
            if (!cmd.isEmpty()) {
                return cmd;
            }
        }
    }

    const QString title = toolCall[u"title"].toString();
    if (!title.isEmpty() && title.contains(u":")) {
        const int colonPos = title.indexOf(u":");
        if (colonPos >= 0 && colonPos < title.length() - 1) {
            const QString cmd = title.mid(colonPos + 1).trimmed();
            if (!cmd.isEmpty()) {
                return cmd;
            }
        }
    }

    // unpack stuff like this from zeroclaw
    // "toolCall": {
    //     "content": [
    //         {
    //             "content": {
    //                 "text": "approved: false, command: ls -F",
    //                 "type": "text"
    //             },
    //             "type": "content"
    //         }
    //     ],
    //     "kind": "execute",
    //     "rawInput": {
    //         "tool": "shell"
    //     },
    //     "status": "pending",
    //     "title": "Approve shell?",
    //     "toolCallId": "approval-141abeeb-ccd6-44db-917d-6b09ad3282f5"
    // }
    if (const auto contentArray = toolCall[u"content"].toArray(); !contentArray.isEmpty()) {
        auto nextObj = contentArray[0].toObject();
        if (const auto text = nextObj[u"content"][u"text"].toString(); !text.isEmpty()) {
            return text;
        }
    }

    return {};
}

} // namespace

void ACPClientChatWidget::onPermissionRequested(const QJsonValue &requestId, const QJsonObject &toolCall, const QJsonArray &options)
{
    // Log the request ID (handle both integer and string)
    QString requestIdStr;
    if (requestId.isDouble()) {
        requestIdStr = QString::number(requestId.toInteger());
    } else if (requestId.isString()) {
        requestIdStr = requestId.toString();
    } else {
        requestIdStr = QStringLiteral("invalid");
    }
    qCDebug(ACPCLIENT) << "Permission requested for requestId:" << requestIdStr << "with" << options.size() << "options";

    // Get toolCallId from the permission request
    QString toolCallId = toolCall[u"toolCallId"].toString();

    // Try to look up the full tool call details from our stored map
    QJsonObject fullToolCall = toolCall;
    if (!toolCallId.isEmpty() && m_toolCalls.contains(toolCallId)) {
        fullToolCall = m_toolCalls[toolCallId];
    } else if (!toolCallId.isEmpty()) {
        qCDebug(ACPCLIENT) << "Tool call" << toolCallId << "not found in storage, using permission request data";
    }

    // Get all fields from the toolCall (either from storage or from the request itself)
    QString title = fullToolCall[u"title"].toString();
    QString kind = fullToolCall[u"kind"].toString();
    QString toolIdentifier = fullToolCall[u"toolIdentifier"].toString();

    // Also check for common tool call fields
    QString toolName = fullToolCall[u"name"].toString();
    QString identifier = fullToolCall[u"identifier"].toString();
    QString action = fullToolCall[u"action"].toString();

    // Check for tool name in _meta object
    QString metaToolName;
    if (fullToolCall.contains(u"_meta") && fullToolCall[u"_meta"].isObject()) {
        QJsonObject meta = fullToolCall[u"_meta"].toObject();
        metaToolName = meta[u"tool_name"].toString();
        // Also check for effect_kind which describes the operation type
        QString effectKind = meta[u"effect_kind"].toString();
        if (!effectKind.isEmpty() && toolName.isEmpty()) {
            toolName = effectKind;
        }
    }

    // Get the plugin to check the permission mode
    if (!m_plugin) {
        qCWarning(ACPCLIENT) << "No plugin available to check permission mode";
        // Default to deny if we can't check
        Q_EMIT permissionResponse(requestId, ACP::permissionKindRejectOnce());
        return;
    }

    ACPClientPluginOptions::ToolCallPermission permissionMode = m_plugin->toolCallPermission();

    // If not asking each time, auto-respond
    if (permissionMode != ACPClientPluginOptions::AskEachTime) {
        QString optionId;
        if (permissionMode == ACPClientPluginOptions::AllowAll) {
            // Find an allow option, prefer allow_always then allow_once
            for (const QJsonValue &opt : options) {
                if (opt.isObject()) {
                    QJsonObject option = opt.toObject();
                    QString optKind = option[u"kind"].toString();
                    if (optKind == ACP::permissionKindAllowAlways()) {
                        optionId = option[u"optionId"].toString();
                        break;
                    } else if (optKind == ACP::permissionKindAllowOnce() && optionId.isEmpty()) {
                        optionId = option[u"optionId"].toString();
                    }
                }
            }
            if (optionId.isEmpty()) {
                // Fallback to allow_once
                optionId = ACP::permissionKindAllowOnce();
            }
        } else { // DenyAll
            // Find a reject option, prefer reject_always then reject_once
            for (const QJsonValue &opt : options) {
                if (opt.isObject()) {
                    QJsonObject option = opt.toObject();
                    QString optKind = option[u"kind"].toString();
                    if (optKind == ACP::permissionKindRejectAlways()) {
                        optionId = option[u"optionId"].toString();
                        break;
                    } else if (optKind == ACP::permissionKindRejectOnce() && optionId.isEmpty()) {
                        optionId = option[u"optionId"].toString();
                    }
                }
            }
            if (optionId.isEmpty()) {
                // Fallback to reject_once
                optionId = ACP::permissionKindRejectOnce();
            }
        }
        qCDebug(ACPCLIENT) << "Auto-responding to permission request with:" << optionId;
        Q_EMIT permissionResponse(requestId, optionId);
        return;
    }

    // Parse all permission options from the server
    QList<ACPChatMessageWidget::PermissionOption> permissionOptions;
    for (const QJsonValue &opt : options) {
        if (opt.isObject()) {
            QJsonObject option = opt.toObject();
            ACPChatMessageWidget::PermissionOption permOpt;
            permOpt.optionId = option[u"optionId"].toString();
            permOpt.name = option[u"name"].toString();
            permOpt.kind = option[u"kind"].toString();
            permissionOptions.append(permOpt);
        }
    }

    // Build the full tool call description from all available fields
    QString toolCallDescription;
    QString argumentsStr;

    // Determine the tool name to display - use toolIdentifier first, then try other fields
    QString toolDisplayName;
    if (!toolIdentifier.isEmpty()) {
        toolDisplayName = toolIdentifier;
    } else if (!metaToolName.isEmpty()) {
        toolDisplayName = metaToolName;
    } else if (!identifier.isEmpty()) {
        toolDisplayName = identifier;
    } else if (!toolName.isEmpty()) {
        toolDisplayName = toolName;
    } else if (!kind.isEmpty()) {
        toolDisplayName = kind;
    } else if (!title.isEmpty()) {
        toolDisplayName = title;
    } else if (!action.isEmpty()) {
        toolDisplayName = action;
    }

    // Extract arguments - check multiple possible locations
    QJsonObject argumentsObj;
    if (fullToolCall.contains(u"arguments") && fullToolCall[u"arguments"].isObject()) {
        argumentsObj = fullToolCall[u"arguments"].toObject();
    } else if (fullToolCall.contains(u"params") && fullToolCall[u"params"].isObject()) {
        argumentsObj = fullToolCall[u"params"].toObject();
    }

    // Also check for locations (file paths being accessed)
    QStringList locationPaths;
    if (fullToolCall.contains(u"locations") && fullToolCall[u"locations"].isArray()) {
        const QJsonArray locations = fullToolCall[u"locations"].toArray();
        for (const QJsonValue &loc : locations) {
            if (loc.isObject()) {
                QJsonObject locObj = loc.toObject();
                QString path = locObj[u"path"].toString();
                if (!path.isEmpty()) {
                    locationPaths.append(path);
                }
            }
        }
    }

    // Check for content field (might contain the actual content or command)
    QString content = fullToolCall[u"content"].toString();
    QString textContent = fullToolCall[u"text"].toString();

    // Extract explicit command first so descriptive fields cannot shadow it
    argumentsStr = extractCommandFromToolCall(fullToolCall);
    if (argumentsStr.isEmpty()) {
        if (!content.isEmpty()) {
            argumentsStr = content;
        } else if (!textContent.isEmpty()) {
            argumentsStr = textContent;
        } else if (!argumentsObj.isEmpty()) {
            argumentsStr = QString::fromUtf8(QJsonDocument(argumentsObj).toJson());
            if (argumentsStr == QStringLiteral("{}")) {
                argumentsStr.clear();
            }
        } else if (!locationPaths.isEmpty()) {
            if (locationPaths.size() == 1) {
                argumentsStr = locationPaths.first();
            } else if (locationPaths.size() > 1) {
                argumentsStr = locationPaths.join(QStringLiteral(", "));
            }
        }
    }

    // try to get the stuff from the current json as fallback, needed for e.g. qwen-code
    if (argumentsStr.isEmpty()) {
        argumentsStr = extractCommandFromToolCall(toolCall);
    }

    // Construct the full tool call description
    if (!toolDisplayName.isEmpty()) {
        toolCallDescription = toolDisplayName;
        if (!argumentsStr.isEmpty()) {
            toolCallDescription += QStringLiteral(" ") + argumentsStr;
        }
    } else if (!argumentsStr.isEmpty()) {
        // If we have arguments but no tool name, show just the arguments
        toolCallDescription = argumentsStr;
    } else if (!toolCallId.isEmpty()) {
        // Fallback to tool call ID
        toolCallDescription = toolCallId;
    } else {
        toolCallDescription = QStringLiteral("Unknown tool");
    }

    // Log a warning if we still can't identify the tool
    if (toolCallDescription == QStringLiteral("Unknown tool")) {
        qCWarning(ACPCLIENT) << "Permission request: Could not extract tool information. Tool call ID:" << toolCallId
                             << "Stored tool calls:" << m_toolCalls.keys() << "Full toolCall:" << QJsonDocument(fullToolCall).toJson();
    }

    qCDebug(ACPCLIENT) << "Permission request - toolCallDescription:" << toolCallDescription << "toolDisplayName:" << toolDisplayName
                       << "argumentsStr:" << argumentsStr;

    // Create a permission request widget inline in the chat
    ACPChatMessageWidget *permissionWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::PermissionRequest, m_chatListWidget);
    permissionWidget->setTimestamp(QDateTime::currentDateTime());
    permissionWidget->setSender(i18n("ACP Agent"));

    // Use the new method to support all permission options
    // Pass the tool name and command separately for better display
    permissionWidget->setPermissionRequestWithOptions(requestId, title, toolDisplayName, argumentsStr, permissionOptions);

    // Connect the widget's signal to our handler
    connect(permissionWidget, &ACPChatMessageWidget::permissionResponse, this, [this](const QJsonValue &reqId, const QString &optionId) {
        Q_EMIT permissionResponse(reqId, optionId);
    });

    addMessageWidget(permissionWidget);
}

void ACPClientChatWidget::clearChat()
{
    clearMessages();
    m_messageHistory.clear();
    if (m_historyModel) {
        m_historyModel->setStringList(m_messageHistory);
    }
    m_toolCalls.clear();
    m_runningToolCalls.clear();
    m_locallyShownUserMessage = nullptr;
    m_echoedUserMessageIds.clear();
    m_lastMessageId.clear();
    updateStatus(QString());

    // The agent keeps working on the prompt even if its conversation is gone,
    // and the messages waiting for it are still going to be sent
    rebuildTrailingMessages();
}

void ACPClientChatWidget::setServer(ACPClientServer *server)
{
    if (m_server != server) {
        // Disconnect from old server
        if (m_server) {
            disconnect(m_server, nullptr, this, nullptr);
            // Also disconnect permissionResponse connections that were set up with the old server
            disconnect(this, &ACPClientChatWidget::permissionResponse, this, nullptr);
        }

        m_server = server;

        // Update action states with new server
        updateActionStates();

        // Connect to new server
        if (m_server) {
            // Note: messageReceived is connected via serverManager in setupServerConnections()
            // to avoid duplicate messages
            connect(m_server, &ACPClientServer::disconnected, this, [this]() {
                appendMessage(QStringLiteral("System"), i18n("Server disconnected"));
                m_promptRunning = false;
                m_cancelRequested = false;
                m_cancellingForQueue = false;
                removePendingMessage();
                clearQueuedMessages();
                setSessionId(QString());
                updateSessionState();
            });

            // Connect to server state changes and initialization to update action enablement
            connect(m_server, &ACPClientServer::stateChanged, this, [this](ACPClientServer::ServerState state) {
                Q_UNUSED(state);
                updateActionStates();
            });
            connect(m_server, &ACPClientServer::initialized, this, [this](const ACP::InitializeResult &result) {
                Q_UNUSED(result);
                updateActionStates();
            });

            // Connect permissionResponse to send back to this server
            connect(this, &ACPClientChatWidget::permissionResponse, this, [server](const QJsonValue &requestId, const QString &optionId) {
                if (server->state() == ACPClientServer::ServerState::Initialized) {
                    QJsonDocument response = ACP::ACPProtocol::createPermissionResponse(requestId, optionId);
                    (void)server->sendMessage(response);
                }
            });
        }
    }
}

void ACPClientChatWidget::setupServerConnections()
{
    if (!m_serverManager || !m_server) {
        return;
    }

    // Disconnect any existing server manager connections to avoid duplicates
    disconnect(m_serverManager, nullptr, this, nullptr);

    // Connect to messageReceived to show all messages in chat
    connect(m_serverManager, &ACPClientServerManager::messageReceived, this, [this](const QJsonDocument &doc) {
        // Forward to our handler
        onServerMessageReceived(doc);
    });

    // Connect to permissionRequested signal
    connect(m_serverManager, &ACPClientServerManager::permissionRequested, this, &ACPClientChatWidget::onPermissionRequested);

    // Connect to activeServerChanged to update action states when server initialization changes
    connect(m_serverManager, &ACPClientServerManager::activeServerChanged, this, [this](ACPClientServer *server) {
        Q_UNUSED(server);
        updateActionStates();
    });

    // Connect to sessionLoaded signal to update state
    connect(m_serverManager, &ACPClientServerManager::sessionLoaded, this, [this](const QString &sessionId) {
        if (m_sessionId == sessionId || m_sessionId.isEmpty()) {
            // The agent answers session/load once it replayed the whole
            // conversation, so the collected history is complete here. It is
            // displayed before the notice, which rebuilds the conversation.
            flushHistoryBuffer();
            appendMessage(QStringLiteral("System"), i18n("Session loaded: %1", sessionId));
            updateSessionState();
        }
    });

    // Connect to sessionResumed signal to update state
    connect(m_serverManager, &ACPClientServerManager::sessionResumed, this, [this](const QString &sessionId) {
        if (m_sessionId == sessionId || m_sessionId.isEmpty()) {
            // session/resume does not replay anything, so this only ends a
            // collection that was started for it
            flushHistoryBuffer();
            appendMessage(QStringLiteral("System"), i18n("Session resumed: %1", sessionId));
            updateSessionState();
        }
    });

    // Connect to prompt turn signals, which tell whether the agent is working
    connect(m_serverManager, &ACPClientServerManager::promptStarted, this, [this](const QString &sessionId) {
        if (sessionId != m_sessionId) {
            return;
        }
        m_promptRunning = true;
        m_cancelRequested = false;
        m_cancellingForQueue = false;
        // Shows the placeholder, above any message still waiting to be sent
        rebuildTrailingMessages();
        updatePromptState();
    });

    connect(m_serverManager, &ACPClientServerManager::promptFinished, this, [this](const QString &sessionId, const QString &stopReason) {
        if (sessionId != m_sessionId) {
            return;
        }

        m_promptRunning = false;
        m_cancelRequested = false;

        // A turn the client cut short to get to the queue is not a turn the
        // user cancelled, and the agent did answer up to that point
        const bool interrupted = m_cancellingForQueue;
        m_cancellingForQueue = false;

        removePendingMessage();

        if (stopReason == QStringLiteral("cancelled") && !interrupted) {
            updateLastUserMessageStatus(MessageStatus::Cancelled);
        } else if (stopReason == QStringLiteral("refusal")) {
            updateLastUserMessageStatus(MessageStatus::Error);
        } else {
            // end_turn, max_tokens and max_turn_requests all end the turn
            updateLastUserMessageStatus(MessageStatus::Completed);
        }

        updatePromptState();
        flushQueuedMessages();
    });

    connect(m_serverManager, &ACPClientServerManager::promptFailed, this, [this](const QString &sessionId, const QString &errorMessage) {
        if (sessionId != m_sessionId) {
            return;
        }

        m_promptRunning = false;
        m_cancelRequested = false;
        m_cancellingForQueue = false;
        removePendingMessage();
        updateLastUserMessageStatus(MessageStatus::Error);
        appendMessage(QStringLiteral("System"),
                      errorMessage.isEmpty() ? i18n("The agent rejected the prompt") : i18n("The agent rejected the prompt: %1", errorMessage));
        updatePromptState();

        // The turn ended, so whatever was waiting for it can go out now
        flushQueuedMessages();
    });

    // Connect to session configuration signals
    connect(m_serverManager, &ACPClientServerManager::sessionModesChanged, this, [this](const QString &sessionId, const ACP::SessionModeState &modes) {
        if (sessionId != m_sessionId || m_hasConfigOptions) {
            return;
        }
        m_legacyModes = modes;
        rebuildSessionSelectors();
    });

    connect(m_serverManager, &ACPClientServerManager::sessionModelsChanged, this, [this](const QString &sessionId, const ACP::SessionModelState &models) {
        if (sessionId != m_sessionId || m_hasConfigOptions) {
            return;
        }
        m_legacyModels = models;
        rebuildSessionSelectors();
    });

    connect(m_serverManager,
            &ACPClientServerManager::sessionConfigOptionsChanged,
            this,
            [this](const QString &sessionId, const QList<ACP::SessionConfigOption> &configOptions) {
                if (sessionId != m_sessionId) {
                    return;
                }
                m_hasConfigOptions = true;
                m_configOptions = configOptions;
                rebuildSessionSelectors();
            });
}

void ACPClientChatWidget::sendMessage()
{
    QString message = m_ui->messageInput->toPlainText().trimmed();
    if (message.isEmpty()) {
        return;
    }

    // Add to history
    if (!m_messageHistory.contains(message)) {
        m_messageHistory.prepend(message);
        // Update the history model
        if (m_historyModel) {
            m_historyModel->setStringList(m_messageHistory);
        }
    }

    m_ui->messageInput->clear();

    // Agents reject a prompt while they are working on the previous one, so
    // the message waits for the running turn to end
    if (m_promptRunning) {
        queueMessage(message);
        return;
    }

    deliverMessage(message);
}

void ACPClientChatWidget::deliverMessage(const QString &message)
{
    // Display user message, and remember it so that the echo the agent may
    // send back for it is not displayed a second time
    appendMessage(i18n("You"), message, true);
    m_locallyShownUserMessage = lastContentMessage();

    // Mark the user message as running (prompt turn started)
    updateLastUserMessageStatus(MessageStatus::Running);

    // Send to ACP server
    if (!m_sessionId.isEmpty() && m_serverManager) {
        m_serverManager->sendPrompt(m_sessionId, message);
        Q_EMIT messageSent(m_sessionId, message);
    } else {
        // No active session - mark as error
        updateLastUserMessageStatus(MessageStatus::Error);
        appendMessage(QStringLiteral("System"), i18n("No active session. Please start a new session first."));
    }
}

void ACPClientChatWidget::cancelPrompt()
{
    if (!m_promptRunning || !m_serverManager || m_sessionId.isEmpty()) {
        return;
    }

    m_serverManager->cancelPrompt(m_sessionId);

    // Cancelling is a notification, so the turn keeps running until the agent
    // answers the prompt request. Reflect that instead of pretending it ended.
    m_cancelRequested = true;
    updatePromptState();
}

void ACPClientChatWidget::onInputReturnPressed()
{
    sendMessage();
}

void ACPClientChatWidget::endSession()
{
    if (!m_serverManager) {
        appendMessage(QStringLiteral("System"), i18n("No ACP server manager available"));
        return;
    }

    if (m_sessionId.isEmpty()) {
        appendMessage(QStringLiteral("System"), i18n("No active session to end"));
        return;
    }

    // Close the current session via server manager, if the agent supports it
    if (m_serverManager->supportsCloseSession()) {
        m_serverManager->closeSession(m_sessionId);
    }

    // Clear the session and update UI
    setSessionId(QString());
    updateSessionState();
    updateActionStates();
}

void ACPClientChatWidget::onServerMessageReceived(const QJsonDocument &message)
{
    if (!message.isObject()) {
        return;
    }

    QJsonObject obj = message.object();

    // Handle error responses
    if (obj.contains(u"error")) {
        QJsonObject errorObj = obj[u"error"].toObject();
        QString errorMsg = errorObj[u"message"].toString();
        QString errorCode = QString::number(errorObj[u"code"].toInt());
        appendMessage(QStringLiteral("System"), i18n("Error [%1]: %2", errorCode, errorMsg));

        // Mark the last user message as error
        updateLastUserMessageStatus(MessageStatus::Error);
        return;
    }

    // Responses are routed by the server manager, which knows what was
    // requested. The end of a prompt turn arrives as promptFinished().
    if (obj.contains(u"id") && !obj.contains(u"method")) {
        return;
    }

    // Handle session update notifications
    if (obj.contains(u"method") && obj[u"method"].toString() == ACP::notificationSessionUpdate()) {
        if (obj.contains(u"params") && obj[u"params"].isObject()) {
            QJsonObject params = obj[u"params"].toObject();
            QString sessionId = params[u"sessionId"].toString();

            // Only process messages for our current session
            if (sessionId != m_sessionId) {
                return;
            }

            // Check for sessionUpdate type
            if (params.contains(u"update") && params[u"update"].isObject()) {
                const QJsonObject update = params[u"update"].toObject();

                // While a session is being replayed the updates are collected
                // instead of displayed, so that only the end of a long
                // conversation has to be built, see flushHistoryBuffer()
                if (m_replayingSession) {
                    m_historyUpdates.append(update);
                    m_replayIdleTimer->start();
                    return;
                }

                // Remembered as well, so that the conversation can be rebuilt
                // from it when earlier messages are displayed
                m_historyUpdates.append(update);
                dispatchSessionUpdate(update);
            }
            // Fallback for legacy status-based messages
            else if (params.contains(u"status")) {
                QString status = params[u"status"].toString();
                QString msg = params[u"message"].toString();

                if (status == QStringLiteral("idle")) {
                    QString stopReason = params[u"stopReason"].toString();
                    if (!stopReason.isEmpty()) {
                        appendMessage(i18n("ACP Agent"), msg + QStringLiteral(" (Reason: ") + stopReason + QStringLiteral(")"));
                    } else {
                        appendMessage(i18n("ACP Agent"), msg);
                    }
                } else if (status == QStringLiteral("working") || status == QStringLiteral("completed")) {
                    appendMessage(i18n("ACP Agent"), msg);
                } else if (status == QStringLiteral("error")) {
                    appendMessage(i18n("ACP Agent"), i18n("Error: %1", msg));
                }
            }
        }
    }

    // Handle progress notifications
    if (obj.contains(u"method") && obj[u"method"].toString() == ACP::notificationProgress()) {
        if (obj.contains(u"params") && obj[u"params"].isObject()) {
            QJsonObject params = obj[u"params"].toObject();
            if (params.contains(u"value") && params[u"value"].isObject()) {
                QJsonObject value = params[u"value"].toObject();
                if (value.contains(u"message")) {
                    appendMessage(i18n("ACP Agent"), value[u"message"].toString());
                }
            }
        }
    }
}

void ACPClientChatWidget::dispatchSessionUpdate(const QJsonObject &update)
{
    const QString updateType = update[u"sessionUpdate"].toString();

    qCDebug(ACPCLIENT) << "Session update type:" << updateType << "== TOOL_CALL?" << (updateType == ACP::sessionUpdateToolCall()) << "== TOOL_CALL_UPDATE?"
                       << (updateType == ACP::sessionUpdateToolCallUpdate());

    // Updates that carry the state of the session rather than a part of the
    // conversation. Replaying them would apply the state the session had back
    // then, overwriting the one it has now.
    if (m_renderingHistory) {
        if (updateType == ACP::sessionUpdateUsageUpdate() || updateType == ACP::sessionUpdateCurrentMode() || updateType == ACP::sessionUpdateConfigOption()
            || updateType == ACP::sessionUpdateAvailableCommandsUpdate() || updateType == ACP::sessionUpdateAvailableCommands()) {
            return;
        }
    }

    if (updateType == ACP::sessionUpdateUserMessageChunk()) {
        handleUserMessageChunk(update);
    } else if (updateType == ACP::sessionUpdateAgentThoughtChunk()) {
        handleAgentThoughtChunk(update);
    } else if (updateType == ACP::sessionUpdateAgentMessageChunk()) {
        handleAgentMessageChunk(update);
    } else if (updateType == ACP::sessionUpdatePlan()) {
        handlePlanUpdate(update);
    } else if (updateType == ACP::sessionUpdateToolCall()) {
        handleToolCallUpdate(update);
    } else if (updateType == ACP::sessionUpdateToolCallUpdate()) {
        handleToolCallStatusUpdate(update);
    } else if (updateType == ACP::sessionUpdateUsageUpdate()) {
        handleUsageUpdate(update);
    } else if (updateType == ACP::sessionUpdateCurrentMode()) {
        handleCurrentModeUpdate(update);
    } else if (updateType == ACP::sessionUpdateConfigOption()) {
        handleConfigOptionUpdate(update);
    } else if (updateType == ACP::sessionUpdateAvailableCommandsUpdate() || updateType == ACP::sessionUpdateAvailableCommands()) {
        handleAvailableCommandsUpdate(update);
    }
}

void ACPClientChatWidget::handleAgentMessageChunk(const QJsonObject &update)
{
    if (!update.contains(u"content") || !update[u"content"].isObject()) {
        return;
    }

    const QJsonObject content = update[u"content"].toObject();
    const QString messageId = update[u"messageId"].toString();
    if (!content.contains(u"type") || content[u"type"].toString() != QStringLiteral("text")) {
        return;
    }

    const QString text = content[u"text"].toString();
    if (text.isEmpty()) {
        return;
    }

    // Check if this is a new message or continuation
    if (messageId != m_lastMessageId && !messageId.isEmpty()) {
        // New message
        m_lastMessageId = messageId;
        ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::Agent, m_chatListWidget);
        msgWidget->setTimestamp(QDateTime::currentDateTime());
        msgWidget->setSender(i18n("Agent"));
        msgWidget->setMessageId(messageId);
        msgWidget->setContent(text);
        addMessageWidget(msgWidget);
    } else if (!messageId.isEmpty()) {
        // Continuation - try to find the last agent message and append
        if (ACPChatMessageWidget *lastWidget = lastContentMessage()) {
            if (lastWidget->type() == ACPChatMessageWidget::MessageType::Agent && lastWidget->messageId() == messageId) {
                // Append to existing message
                QString existingContent = lastWidget->content();
                lastWidget->setContent(existingContent + text);
                // Update the item size hint
                QTimer::singleShot(10, this, [this, lastWidget]() {
                    updateWidgetSizeHint(lastWidget);
                    scrollToBottom();
                });
                return;
            }
        }
        // Fallback: create new message
        ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::Agent, m_chatListWidget);
        msgWidget->setTimestamp(QDateTime::currentDateTime());
        msgWidget->setSender(i18n("Agent"));
        msgWidget->setContent(text);
        addMessageWidget(msgWidget);
    } else {
        // No message ID - try to update the last agent message
        if (!m_messageWidgets.isEmpty()) {
            // Find the last Agent message widget
            ACPChatMessageWidget *lastAgentWidget = nullptr;
            for (auto it = m_messageWidgets.rbegin(); it != m_messageWidgets.rend(); ++it) {
                // step not over the last user message
                // otherwise we might update a very old output after a new prompt
                if ((*it)->type() == ACPChatMessageWidget::MessageType::User) {
                    break;
                }

                if ((*it)->type() == ACPChatMessageWidget::MessageType::Agent) {
                    lastAgentWidget = *it;
                    break;
                }
            }

            if (lastAgentWidget) {
                // Append to the last agent message
                QString existingContent = lastAgentWidget->content();
                lastAgentWidget->setContent(existingContent + text);
                // Update the item size hint and scroll
                QTimer::singleShot(10, this, [this, lastAgentWidget]() {
                    updateWidgetSizeHint(lastAgentWidget);
                    scrollToBottom();
                });
                return;
            }
        }

        // Fallback: create new message if no agent message exists
        ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::Agent, m_chatListWidget);
        msgWidget->setTimestamp(QDateTime::currentDateTime());
        msgWidget->setSender(i18n("Agent"));
        msgWidget->setContent(text);
        addMessageWidget(msgWidget);
    }
}

void ACPClientChatWidget::handleAgentThoughtChunk(const QJsonObject &update)
{
    if (!update[u"content"].isObject()) {
        return;
    }

    const QJsonObject content = update[u"content"].toObject();
    if (content[u"type"].toString() != QStringLiteral("text")) {
        return;
    }

    const QString text = content[u"text"].toString();
    if (text.isEmpty()) {
        return;
    }

    const QString messageId = update[u"messageId"].toString();

    // Reasoning arrives in chunks, which belong to one message as long as the
    // message ID stays the same. Chunks without an ID extend the message that
    // is currently being streamed.
    if (ACPChatMessageWidget *lastWidget = lastContentMessage()) {
        if (lastWidget->type() == ACPChatMessageWidget::MessageType::Thought && lastWidget->messageId() == messageId) {
            lastWidget->setContent(lastWidget->content() + text);
            updateWidgetSizeHint(lastWidget);
            scrollToBottom();
            return;
        }
    }

    ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::Thought, m_chatListWidget);
    msgWidget->setTimestamp(QDateTime::currentDateTime());
    msgWidget->setSender(i18n("Agent"));
    msgWidget->setMessageId(messageId);
    msgWidget->setThoughtExpanded(m_expandThoughts);
    msgWidget->setContent(text);
    addMessageWidget(msgWidget);
}

void ACPClientChatWidget::applyThoughtVisibility()
{
    for (ACPChatMessageWidget *widget : std::as_const(m_messageWidgets)) {
        if (widget->type() == ACPChatMessageWidget::MessageType::Thought) {
            widget->setThoughtExpanded(m_expandThoughts);
        }
    }
}

void ACPClientChatWidget::handleUserMessageChunk(const QJsonObject &update)
{
    if (!update[u"content"].isObject()) {
        return;
    }

    const QJsonObject content = update[u"content"].toObject();
    if (content[u"type"].toString() != QStringLiteral("text")) {
        return;
    }

    const QString text = content[u"text"].toString();
    if (text.isEmpty()) {
        return;
    }

    const QString messageId = update[u"messageId"].toString();

    // Further chunks of a message that we recognized as our own echo
    if (!messageId.isEmpty() && m_echoedUserMessageIds.contains(messageId)) {
        return;
    }

    // The agent echoes the prompt that was just sent. It is on screen already,
    // so remember its ID to drop the remaining chunks and keep the local copy.
    if (m_locallyShownUserMessage && m_locallyShownUserMessage->content().startsWith(text)) {
        if (!messageId.isEmpty()) {
            m_echoedUserMessageIds.insert(messageId);
            m_locallyShownUserMessage->setMessageId(messageId);
        }
        m_locallyShownUserMessage = nullptr;
        return;
    }

    // Continuation of a message we are displaying, for example while a loaded
    // session is replayed in chunks
    if (!messageId.isEmpty()) {
        ACPChatMessageWidget *lastWidget = lastContentMessage();
        if (lastWidget && lastWidget->type() == ACPChatMessageWidget::MessageType::User && lastWidget->messageId() == messageId) {
            lastWidget->setContent(lastWidget->content() + text);
            updateWidgetSizeHint(lastWidget);
            scrollToBottom();
            return;
        }
    }

    // A user message we have not shown yet, so it comes from the history of a
    // loaded session or from another client of the same session
    ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::User, m_chatListWidget);
    msgWidget->setTimestamp(QDateTime::currentDateTime());
    msgWidget->setSender(i18n("You"));
    msgWidget->setMessageId(messageId);
    msgWidget->setContent(text);
    addMessageWidget(msgWidget);
}

void ACPClientChatWidget::handlePlanUpdate(const QJsonObject &update)
{
    if (update.contains(u"entries") && update[u"entries"].isArray()) {
        const QJsonArray entries = update[u"entries"].toArray();

        ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::Plan, m_chatListWidget);
        msgWidget->setTimestamp(QDateTime::currentDateTime());
        msgWidget->setSender(i18n("Agent"));

        // Add each plan entry
        for (const QJsonValue &entryValue : entries) {
            if (entryValue.isObject()) {
                QJsonObject entry = entryValue.toObject();
                QString content = entry[u"content"].toString();
                QString priority = entry[u"priority"].toString();
                QString status = entry[u"status"].toString();
                msgWidget->addPlanEntry(content, priority, status);
            }
        }

        addMessageWidget(msgWidget);
    }
}

void ACPClientChatWidget::handleToolCallUpdate(const QJsonObject &update)
{
    QString toolCallId = update[u"toolCallId"].toString();
    QString toolIdentifier = update[u"toolIdentifier"].toString();
    QString title = update[u"title"].toString();
    QString kind = update[u"kind"].toString();
    QString status = update[u"status"].toString();
    QJsonObject arguments = update[u"arguments"].toObject();

    // If toolIdentifier is empty, try to get it from _meta.tool_name
    if (toolIdentifier.isEmpty() && update.contains(u"_meta") && update[u"_meta"].isObject()) {
        QJsonObject meta = update[u"_meta"].toObject();
        toolIdentifier = meta[u"tool_name"].toString();
    }

    // Extract the command line from various possible locations
    QString command;

    // First, try to get from rawInput.command (common for shell tools)
    if (update.contains(u"rawInput") && update[u"rawInput"].isObject()) {
        QJsonObject rawInput = update[u"rawInput"].toObject();
        if (rawInput.contains(u"command") && rawInput[u"command"].isString()) {
            command = rawInput[u"command"].toString();
        }
    }

    // If not found in rawInput, try arguments
    if (command.isEmpty()) {
        if (arguments.contains(u"command") && arguments[u"command"].isString()) {
            command = arguments[u"command"].toString();
        } else if (arguments.contains(u"cmd") && arguments[u"cmd"].isString()) {
            command = arguments[u"cmd"].toString();
        } else if (arguments.contains(u"args") && arguments[u"args"].isArray()) {
            // Build command from args array
            const QJsonArray args = arguments[u"args"].toArray();
            QStringList argList;
            for (const QJsonValue &argValue : args) {
                if (argValue.isString()) {
                    argList << argValue.toString();
                }
            }
            if (!argList.isEmpty()) {
                command = argList.join(QStringLiteral(" "));
            }
        }
    }

    // For shell commands, also check if the title contains the full command
    // (some agents put the full command in the title like "bash: ls /tmp")
    if (command.isEmpty() && !title.isEmpty()) {
        // Check if title contains a colon (indicating "tool: command" format)
        if (title.contains(u":")) {
            // Extract everything after the first colon + space
            int colonPos = title.indexOf(u":");
            if (colonPos >= 0 && colonPos < title.length() - 1) {
                command = title.mid(colonPos + 1).trimmed();
                // Use the tool name from before the colon as the title
                title = title.left(colonPos).trimmed();
            }
        }
        // Don't use title as command if there's no colon - the title is the tool name
    }

    // Store the tool call information for later permission lookup
    // Store the full update object which should contain all tool call details
    if (!toolCallId.isEmpty()) {
        // Only store if we don't have this toolCallId yet, or if this message has command info
        bool hasCommandInfo = !command.isEmpty() || (!title.isEmpty() && title.contains(u":"));
        if (!m_toolCalls.contains(toolCallId) || hasCommandInfo) {
            m_toolCalls[toolCallId] = update;
        }
    }

    // The agent is about to do something, which must not be interrupted to
    // get to the queue. Tracked until the call reports a result.
    if (!toolCallId.isEmpty() && !isToolCallFinished(status)) {
        m_runningToolCalls.insert(toolCallId);
    }

    ACPChatMessageWidget *msgWidget = new ACPChatMessageWidget(ACPChatMessageWidget::MessageType::ToolCall, m_chatListWidget);
    msgWidget->setTimestamp(QDateTime::currentDateTime());
    msgWidget->setSender(i18n("Agent"));
    msgWidget->setToolCallInfo(toolCallId, title, kind, status, command);

    // A tool that changes files reports what it changed as content
    QList<ACP::ToolCallDiff> diffs;
    if (update[u"content"].isArray() && ACP::ACPProtocol::parseToolCallDiffs(update[u"content"].toArray(), diffs) && !diffs.isEmpty()) {
        msgWidget->setToolCallDiffs(diffs);
    }

    addMessageWidget(msgWidget);
}

void ACPClientChatWidget::handleToolCallStatusUpdate(const QJsonObject &update)
{
    QString toolCallId = update[u"toolCallId"].toString();
    QString status = update[u"status"].toString();
    QString contentText;
    QString title = update[u"title"].toString();

    // Extract command from various possible locations
    QString command;
    if (update.contains(u"rawInput") && update[u"rawInput"].isObject()) {
        QJsonObject rawInput = update[u"rawInput"].toObject();
        if (rawInput.contains(u"command") && rawInput[u"command"].isString()) {
            command = rawInput[u"command"].toString();
        }
    }

    // Also check if title contains the command (e.g., "bash: ls /tmp")
    if (command.isEmpty() && !title.isEmpty() && title.contains(u":")) {
        int colonPos = title.indexOf(u":");
        if (colonPos >= 0 && colonPos < title.length() - 1) {
            command = title.mid(colonPos + 1).trimmed();
        }
    }

    // Store/update the tool call information for later permission lookup
    if (!toolCallId.isEmpty()) {
        // Only update storage if this message has command information
        // Check if rawInput actually contains a command
        bool hasRawInputCommand = false;
        if (update.contains(u"rawInput") && update[u"rawInput"].isObject()) {
            QJsonObject rawInput = update[u"rawInput"].toObject();
            hasRawInputCommand = rawInput.contains(u"command");
        }

        bool hasCommandInfo = !command.isEmpty() || hasRawInputCommand || (!title.isEmpty() && title.contains(u":"));

        if (hasCommandInfo || !m_toolCalls.contains(toolCallId)) {
            m_toolCalls[toolCallId] = update;
        }
    }

    // If we have a command and a toolCallId, try to update the existing ToolCall widget
    if (!command.isEmpty() && !toolCallId.isEmpty()) {
        for (ACPChatMessageWidget *widget : std::as_const(m_messageWidgets)) {
            if (widget->type() == ACPChatMessageWidget::MessageType::ToolCall && widget->toolCallId() == toolCallId && widget->toolCommand().isEmpty()) {
                // Found the ToolCall widget without a command - update it
                widget->setToolCallCommand(command);
                break;
            }
        }
    }

    // Check for content
    if (update.contains(u"content") && update[u"content"].isArray()) {
        const QJsonArray contentArray = update[u"content"].toArray();
        for (const QJsonValue &contentValue : contentArray) {
            if (contentValue.isObject()) {
                const QJsonObject content = contentValue.toObject();
                if (content.contains(u"content") && content[u"content"].isObject()) {
                    const QJsonObject innerContent = content[u"content"].toObject();
                    if (innerContent.contains(u"type") && innerContent[u"type"].toString() == QStringLiteral("text")) {
                        contentText = innerContent[u"text"].toString();
                        break;
                    }
                }
            }
        }
    }

    // Find the existing ToolCall widget for this toolCallId and update it
    if (!toolCallId.isEmpty()) {
        for (ACPChatMessageWidget *widget : std::as_const(m_messageWidgets)) {
            if (widget->type() == ACPChatMessageWidget::MessageType::ToolCall && widget->toolCallId() == toolCallId) {
                // A tool usually reports what it changed once it is done, so
                // the modifications arrive with an update rather than with the
                // call that announced it
                QList<ACP::ToolCallDiff> diffs;
                if (update[u"content"].isArray() && ACP::ACPProtocol::parseToolCallDiffs(update[u"content"].toArray(), diffs) && !diffs.isEmpty()) {
                    widget->setToolCallDiffs(diffs);
                }

                // Found the ToolCall widget - update its status and content
                widget->setToolCallStatus(toolCallId, status, contentText);
                // Update the item size hint
                QTimer::singleShot(10, this, [this, widget]() {
                    updateWidgetSizeHint(widget);
                    scrollToBottom();
                });
                break;
            }
        }
    }

    // A tool call that is done is a point at which the agent can be
    // interrupted, the same way a finished message is
    if (isToolCallFinished(status)) {
        m_runningToolCalls.remove(toolCallId);
        noteTurnBoundary();
    }
}

void ACPClientChatWidget::handleUsageUpdate(const QJsonObject &update)
{
    qint64 used = update[u"used"].toInteger();
    qint64 size = update[u"size"].toInteger();
    double cost = 0.0;
    QString currency;

    // Handle cost if present
    if (update.contains(u"cost") && update[u"cost"].isObject()) {
        QJsonObject costObj = update[u"cost"].toObject();
        if (costObj.contains(u"amount") && costObj.contains(u"currency")) {
            cost = costObj[u"amount"].toDouble();
            currency = costObj[u"currency"].toString();
        }
    }

    // Update status bar with usage info
    QString statusText;
    if (used > 0 && size > 0) {
        statusText = i18n("Tokens: %1 / %2", used, size);
        if (cost > 0.0 && !currency.isEmpty()) {
            statusText += QStringLiteral(" | Cost: %1 %2").arg(cost, 0, 'f', 4).arg(currency);
        }
    }
    updateStatus(statusText);
}

/**
 * @brief Placement of a configuration option in the row of selectors
 *
 * Agents may send their options in any order, so the well known categories are
 * placed in a fixed order. Everything the client does not know about keeps the
 * order the agent sent it in, after the known ones.
 */
static int selectorRank(const QString &category)
{
    if (category == QStringLiteral("mode")) {
        return 0;
    }
    if (category == QStringLiteral("model")) {
        return 1;
    }
    // The reasoning level belongs next to the model it applies to
    if (category == QStringLiteral("thought_level")) {
        return 2;
    }
    if (category == QStringLiteral("model_config")) {
        return 3;
    }
    return 4;
}

void ACPClientChatWidget::addSessionSelector(const QString &name,
                                             const QString &description,
                                             const QList<QPair<QString, QString>> &values,
                                             const QString &currentValue,
                                             const SessionSelector &selector)
{
    if (values.isEmpty()) {
        return;
    }

    SessionSelector added = selector;

    added.label = new QLabel(i18nc("@label:listbox name of a session setting", "%1:", name), m_ui->configWidget);
    m_ui->configLayout->addWidget(added.label);

    added.combo = new QComboBox(m_ui->configWidget);
    added.combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (!description.isEmpty()) {
        added.combo->setToolTip(description);
    }

    for (const QPair<QString, QString> &value : values) {
        added.combo->addItem(value.first, value.second);
    }

    const int currentIndex = added.combo->findData(currentValue);
    if (currentIndex >= 0) {
        added.combo->setCurrentIndex(currentIndex);
    }

    // Only react to the user picking a value, not to the selectors being
    // populated from the state the agent reported
    connect(added.combo, &QComboBox::activated, this, [this, added](int index) {
        if (index < 0 || !m_serverManager || m_sessionId.isEmpty()) {
            return;
        }

        const QString value = added.combo->itemData(index).toString();
        if (value.isEmpty()) {
            return;
        }

        switch (added.kind) {
        case SessionSelector::Kind::ConfigOption:
            m_serverManager->setSessionConfigOption(m_sessionId, added.configId, value);
            break;
        case SessionSelector::Kind::LegacyMode:
            m_serverManager->setSessionMode(m_sessionId, value);
            break;
        case SessionSelector::Kind::LegacyModel:
            m_serverManager->setSessionModel(m_sessionId, value);
            break;
        }
    });

    m_ui->configLayout->addWidget(added.combo);
    m_sessionSelectors.append(added);
}

void ACPClientChatWidget::rebuildSessionSelectors()
{
    // The agent reports its complete state on every update, so the selectors
    // are rebuilt rather than patched
    for (const SessionSelector &selector : std::as_const(m_sessionSelectors)) {
        delete selector.label;
        delete selector.combo;
    }
    m_sessionSelectors.clear();

    if (m_hasConfigOptions) {
        // One dropdown per configuration option, in a predictable order
        QList<ACP::SessionConfigOption> options = m_configOptions;
        std::stable_sort(options.begin(), options.end(), [](const ACP::SessionConfigOption &left, const ACP::SessionConfigOption &right) {
            return selectorRank(left.category) < selectorRank(right.category);
        });

        for (const ACP::SessionConfigOption &option : std::as_const(options)) {
            QList<QPair<QString, QString>> values;
            values.reserve(option.options.size());
            for (const ACP::SessionConfigSelectOption &value : option.options) {
                values.append({value.name, value.value});
            }

            SessionSelector selector;
            selector.kind = SessionSelector::Kind::ConfigOption;
            selector.configId = option.id;
            selector.category = option.category;
            addSessionSelector(option.name.isEmpty() ? option.id : option.name, option.description, values, option.currentValue, selector);
        }
    } else {
        // Legacy API, which only knows about modes and models
        QList<QPair<QString, QString>> modeValues;
        modeValues.reserve(m_legacyModes.availableModes.size());
        for (const ACP::SessionMode &mode : std::as_const(m_legacyModes.availableModes)) {
            modeValues.append({mode.name, mode.id});
        }

        SessionSelector modeSelector;
        modeSelector.kind = SessionSelector::Kind::LegacyMode;
        modeSelector.category = QStringLiteral("mode");
        addSessionSelector(i18nc("@label:listbox the mode the agent operates in", "Agent"),
                           i18nc("@info:tooltip", "Select the agent mode, for example build or plan"),
                           modeValues,
                           m_legacyModes.currentModeId,
                           modeSelector);

        QList<QPair<QString, QString>> modelValues;
        modelValues.reserve(m_legacyModels.availableModels.size());
        for (const ACP::SessionModel &model : std::as_const(m_legacyModels.availableModels)) {
            modelValues.append({model.name, model.modelId});
        }

        SessionSelector modelSelector;
        modelSelector.kind = SessionSelector::Kind::LegacyModel;
        modelSelector.category = QStringLiteral("model");
        addSessionSelector(i18nc("@label:listbox the model the agent uses", "Model"),
                           i18nc("@info:tooltip", "Select the model used by the agent"),
                           modelValues,
                           m_legacyModels.currentModelId,
                           modelSelector);
    }

    m_ui->configWidget->setVisible(!m_sessionSelectors.isEmpty());

    updateActionStates();
}

QComboBox *ACPClientChatWidget::modeSelectorCombo() const
{
    for (const SessionSelector &selector : std::as_const(m_sessionSelectors)) {
        if (selector.kind == SessionSelector::Kind::LegacyMode || selector.category == QStringLiteral("mode")) {
            return selector.combo;
        }
    }

    return nullptr;
}

void ACPClientChatWidget::clearSessionConfigUi()
{
    m_hasConfigOptions = false;
    m_configOptions.clear();
    m_legacyModes = ACP::SessionModeState();
    m_legacyModels = ACP::SessionModelState();
    rebuildSessionSelectors();
}

void ACPClientChatWidget::handleCurrentModeUpdate(const QJsonObject &update)
{
    const QString modeId = update[u"currentModeId"].toString();
    if (modeId.isEmpty()) {
        return;
    }

    m_legacyModes.currentModeId = modeId;

    QComboBox *combo = modeSelectorCombo();
    if (!combo) {
        return;
    }

    const QSignalBlocker blocker(combo);
    const int index = combo->findData(modeId);
    if (index >= 0) {
        combo->setCurrentIndex(index);
    }
}

void ACPClientChatWidget::handleConfigOptionUpdate(const QJsonObject &update)
{
    if (!update.contains(u"configOptions") || !update[u"configOptions"].isArray()) {
        return;
    }

    QList<ACP::SessionConfigOption> configOptions;
    if (ACP::ACPProtocol::parseSessionConfigOptions(update[u"configOptions"].toArray(), configOptions)) {
        m_hasConfigOptions = true;
        m_configOptions = configOptions;
        rebuildSessionSelectors();
    }
}

void ACPClientChatWidget::handleAvailableCommandsUpdate(const QJsonObject &update)
{
    QList<ACP::AvailableCommand> commands;
    if (ACP::ACPProtocol::parseAvailableCommands(update[u"availableCommands"].toArray(), commands)) {
        updateAvailableCommands(commands);
    }
}

void ACPClientChatWidget::updateAvailableCommands(const QList<ACP::AvailableCommand> &commands)
{
    m_availableCommands = commands;

    QStringList commandNames;
    commandNames.reserve(m_availableCommands.size());
    for (const ACP::AvailableCommand &command : std::as_const(m_availableCommands)) {
        commandNames.append(command.name);
    }
    m_commandCompletionModel->setStringList(commandNames);

    m_ui->commandsButton->setVisible(!m_availableCommands.isEmpty());
    updateActionStates();
}

void ACPClientChatWidget::clearAvailableCommands()
{
    m_availableCommands.clear();
    m_commandCompletionModel->setStringList(QStringList());
    m_commandCompleter->popup()->hide();
    m_ui->commandsButton->setVisible(false);
}

void ACPClientChatWidget::showCommandsMenu()
{
    if (m_availableCommands.isEmpty()) {
        return;
    }

    QMenu menu(this);
    menu.setToolTipsVisible(true);

    for (const ACP::AvailableCommand &command : std::as_const(m_availableCommands)) {
        QAction *action = menu.addAction(QStringLiteral("/") + command.name);

        QString toolTip = command.description;
        if (!command.inputHint.isEmpty()) {
            if (!toolTip.isEmpty()) {
                toolTip += QLatin1Char('\n');
            }
            toolTip += i18n("Input: %1", command.inputHint);
        }
        action->setToolTip(toolTip);

        connect(action, &QAction::triggered, this, [this, name = command.name] {
            insertCommand(name);
        });
    }

    const QPoint topLeft = m_ui->commandsButton->mapToGlobal(QPoint(0, 0));
    menu.exec(QPoint(topLeft.x(), topLeft.y() - menu.sizeHint().height()));
}

void ACPClientChatWidget::updateCommandCompletion()
{
    if (!m_commandCompleter) {
        return;
    }

    if (m_availableCommands.isEmpty() || m_sessionId.isEmpty()) {
        m_commandCompleter->popup()->hide();
        return;
    }

    const QTextEdit *input = m_ui->messageInput;
    const QString text = input->toPlainText();
    const int cursorPosition = input->textCursor().position();

    // Commands are only recognized at the start of the prompt.
    if (text.isEmpty() || text.at(0) != QLatin1Char('/')) {
        m_commandCompleter->popup()->hide();
        return;
    }

    // Stop suggesting once the cursor is past the command token.
    int tokenEnd = text.size();
    for (int i = 1; i < text.size(); ++i) {
        if (text.at(i).isSpace()) {
            tokenEnd = i;
            break;
        }
    }
    if (cursorPosition > tokenEnd) {
        m_commandCompleter->popup()->hide();
        return;
    }

    const QString prefix = cursorPosition > 1 ? text.mid(1, cursorPosition - 1) : QString();
    if (m_commandCompleter->popup()->isVisible() && m_commandCompleter->completionPrefix() == prefix) {
        return;
    }

    m_commandCompleter->setCompletionPrefix(prefix);
    if (m_commandCompleter->completionCount() == 0) {
        m_commandCompleter->popup()->hide();
        return;
    }

    QRect popupRect = input->cursorRect();
    popupRect.translate(input->viewport()->mapTo(input, QPoint(0, 0)));
    popupRect.setWidth(qMax(popupRect.width(), 200));
    m_commandCompleter->complete(popupRect);
}

void ACPClientChatWidget::insertCommand(const QString &name)
{
    const QString text = m_ui->messageInput->toPlainText();

    int tokenStart = 0;
    while (tokenStart < text.size() && text.at(tokenStart).isSpace()) {
        ++tokenStart;
    }

    int tokenEnd = tokenStart;
    while (tokenEnd < text.size() && !text.at(tokenEnd).isSpace()) {
        ++tokenEnd;
    }

    // Replace an existing command token, otherwise insert at the cursor.
    if (tokenStart < text.size() && text.at(tokenStart) == QLatin1Char('/')) {
        QTextCursor cursor = m_ui->messageInput->textCursor();
        cursor.setPosition(tokenStart);
        cursor.setPosition(tokenEnd, QTextCursor::KeepAnchor);
        cursor.insertText(QStringLiteral("/") + name + QLatin1Char(' '));
        m_ui->messageInput->setTextCursor(cursor);
    } else {
        QTextCursor cursor = m_ui->messageInput->textCursor();
        cursor.insertText(QStringLiteral("/") + name + QLatin1Char(' '));
        m_ui->messageInput->setTextCursor(cursor);
    }

    m_ui->messageInput->setFocus();
}

void ACPClientChatWidget::updateSessionState()
{
    if (m_sessionId.isEmpty()) {
        m_ui->sessionLabel->setText(i18n("ACP Chat: No active session"));
        m_ui->endSessionButton->setEnabled(false);
    } else {
        m_ui->sessionLabel->setText(i18n("ACP Chat: Session %1", m_sessionId));
        m_ui->endSessionButton->setEnabled(true);
    }

    // Also update action states based on server initialization
    updateActionStates();
}

void ACPClientChatWidget::updateActionStates()
{
    // Check if there's an active, initialized server via the server manager
    bool hasActiveServer = m_serverManager && m_serverManager->activeServer();

    const bool sessionActive = hasActiveServer && !m_sessionId.isEmpty();

    // Enable/disable actions based on server availability and session state
    m_ui->newSessionButton->setEnabled(hasActiveServer);
    m_ui->endSessionButton->setEnabled(sessionActive);
    m_ui->messageInput->setEnabled(sessionActive);
    m_ui->clearChatButton->setEnabled(!m_messageWidgets.isEmpty());
    for (const SessionSelector &selector : std::as_const(m_sessionSelectors)) {
        selector.combo->setEnabled(sessionActive);
    }
    m_ui->commandsButton->setEnabled(sessionActive && !m_availableCommands.isEmpty());

    // The send button also depends on whether the agent is busy
    updatePromptState();
}

void ACPClientChatWidget::updatePromptState()
{
    const bool sessionActive = m_serverManager && m_serverManager->activeServer() && !m_sessionId.isEmpty();

    // Offer to stop the agent only while it is actually working
    m_ui->cancelPromptButton->setVisible(m_promptRunning);
    m_ui->cancelPromptButton->setEnabled(m_promptRunning && !m_cancelRequested);

    // A message sent while the agent works is queued rather than rejected, so
    // the button says what it is about to do
    const bool hasInput = !m_ui->messageInput->toPlainText().trimmed().isEmpty();
    const bool queueing = m_promptRunning || !m_queuedMessages.isEmpty();
    m_ui->sendButton->setEnabled(sessionActive && hasInput);
    m_ui->sendButton->setText(queueing ? i18nc("@action:button add the message to the queue", "Queue")
                                       : i18nc("@action:button send the message to the agent", "Send"));
    m_ui->sendButton->setToolTip(queueing ? i18nc("@info:tooltip", "Queue message, it is sent when the agent is done (Ctrl+Enter)")
                                          : i18nc("@info:tooltip", "Send message (Ctrl+Enter)"));

    if (!sessionActive) {
        m_ui->promptStatusLabel->clear();
        return;
    }

    QString state;
    if (m_promptRunning && m_cancelRequested) {
        state = i18nc("@info the agent was asked to stop", "⏳ Stopping…");
    } else if (m_promptRunning) {
        state = i18nc("@info the agent is working on a prompt", "⏳ Working…");
    } else {
        state = i18nc("@info the agent is idle and waits for a prompt", "✓ Ready");
    }

    if (!m_queuedMessages.isEmpty()) {
        state = i18ncp("@info the state of the agent and how much is waiting for it, e.g. 'Working…, 2 messages queued'",
                       "%1, %2 message queued",
                       "%1, %2 messages queued",
                       state,
                       m_queuedMessages.size());
    }

    m_ui->promptStatusLabel->setText(state);
}

bool ACPClientChatWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_chatListWidget && event->type() == QEvent::ContextMenu) {
        QContextMenuEvent *contextEvent = static_cast<QContextMenuEvent *>(event);

        QMenu *menu = new QMenu(m_chatListWidget);
        QAction *copyAction = menu->addAction(i18n("Copy All"));
        copyAction->setIcon(QIcon::fromTheme(QStringLiteral("edit-copy")));
        connect(copyAction, &QAction::triggered, this, &ACPClientChatWidget::copyChatText);

        menu->exec(contextEvent->globalPos());
        delete menu;
        return true;
    }

    // The list does not select anything, so its own End handling, which moves
    // the current item, does nothing visible. Scroll to the newest message
    // instead, which is what the key is expected to do in a chat.
    if (watched == m_chatListWidget && event->type() == QEvent::KeyPress) {
        QKeyEvent *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_End && (keyEvent->modifiers() == Qt::NoModifier || keyEvent->modifiers() == Qt::ControlModifier)) {
            jumpToBottom();
            return true;
        }
    }

    // Messages wrap to the width of the viewport, so they have to be measured
    // again whenever it changes. The event must not be consumed: the list
    // widget lays out its viewport and scroll bars in its own resize handler.
    if (watched == m_chatListWidget->viewport() && event->type() == QEvent::Resize) {
        updateAllItemSizeHints();
        return false;
    }

    return QWidget::eventFilter(watched, event);
}

void ACPClientChatWidget::keyPressEvent(QKeyEvent *event)
{
    // Handle Ctrl+Enter for sending message when message input has focus
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (event->modifiers() == Qt::ControlModifier) {
            // Ctrl+Enter: send message
            if (m_ui->messageInput->hasFocus()) {
                sendMessage();
                event->accept();
                return;
            }
        } else if (event->modifiers() == Qt::ShiftModifier) {
            // Shift+Enter: insert new line (handled by QTextEdit's default behavior)
            // Just need to make sure we don't interfere
        }
    }

    QWidget::keyPressEvent(event);
}

#include "moc_acpclientchatwidget.cpp"
