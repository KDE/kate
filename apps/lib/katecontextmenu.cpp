/*
    SPDX-FileCopyrightText: 2026 Patrizio Bekerle <patrizio@bekerle.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "katecontextmenu.h"

#include <KConfigGroup>
#include <KSharedConfig>

#include <QAction>
#include <QEvent>
#include <QIcon>
#include <QMenu>
#include <QPointer>
#include <QSet>

#include <algorithm>

namespace
{
constexpr QLatin1StringView s_configGroup("Context Menu");

KateContextMenu::Entry findEntry(const KateContextMenu::MenuDescription &description, const QString &key)
{
    const auto it = std::find_if(description.entries.cbegin(), description.entries.cend(), [&key](const auto &entry) {
        return entry.key == key;
    });
    Q_ASSERT_X(it != description.entries.cend(), "KateContextMenu::MenuDescription", "Unknown entry key");
    if (it == description.entries.cend()) {
        // still create a working entry in release builds, the configuration page just doesn't list it
        return {.key = key, .text = key, .iconName = {}};
    }
    return *it;
}

QString hiddenActionsConfigKey(const QString &menuId)
{
    return QStringLiteral("Hidden %1 Actions").arg(menuId);
}

void restoreActions(QMenu *menu);

/**
 * Remembers the original order of the actions of a menu while entries are hidden or moved.
 * Lives as child of the menu, separators added by us are children of it.
 */
class MenuChanges : public QObject
{
    Q_OBJECT

public:
    explicit MenuChanges(QMenu *menu)
        : QObject(menu)
    {
        setObjectName(QStringLiteral("KateContextMenuChanges"));
        const QList<QAction *> actions = menu->actions();
        for (QAction *action : actions) {
            original.push_back(action);
        }

        // QMenu emits aboutToHide and hides itself before a triggered action is activated, restoring then is safe
        connect(menu, &QMenu::aboutToHide, this, [menu]() {
            restoreActions(menu);
        });

        // KTextEditor::View::contextMenu() disconnects all receivers of aboutToHide of the shared editor menu,
        // the hide event can't get lost that way
        menu->installEventFilter(this);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Hide) {
            restoreActions(qobject_cast<QMenu *>(watched));
        }
        return false;
    }

    QList<QPointer<QAction>> original;
};

MenuChanges *menuChanges(QMenu *menu)
{
    return menu->findChild<MenuChanges *>(QStringLiteral("KateContextMenuChanges"), Qt::FindDirectChildrenOnly);
}

MenuChanges *ensureMenuChanges(QMenu *menu)
{
    if (MenuChanges *changes = menuChanges(menu)) {
        return changes;
    }
    return new MenuChanges(menu);
}

QList<QAction *> actionsWithKeys(QMenu *menu, const QStringList &keys)
{
    const QSet<QString> wanted(keys.begin(), keys.end());
    QList<QAction *> result;
    const QList<QAction *> actions = menu->actions();
    for (QAction *action : actions) {
        const QString key = KateContextMenu::actionKey(action);
        if (!key.isEmpty() && wanted.contains(key)) {
            result.push_back(action);
        }
    }
    return result;
}

/**
 * Put all removed or moved entries back to their original positions in @p menu.
 */
void restoreActions(QMenu *menu)
{
    if (!menu) {
        return;
    }

    MenuChanges *changes = menuChanges(menu);
    if (!changes) {
        return;
    }

    // actions others added while the menu was changed stay at the end
    const QList<QAction *> current = menu->actions();
    QList<QAction *> added;
    for (QAction *action : current) {
        if (action->parent() != changes && !changes->original.contains(action)) {
            added.push_back(action);
        }
    }

    const QList<QPointer<QAction>> original = changes->original;

    // restoring might happen in our event filter, detach now and delete later, this deletes our separators, too
    changes->setObjectName(QString());
    menu->removeEventFilter(changes);
    QObject::disconnect(menu, nullptr, changes, nullptr);
    changes->deleteLater();

    const QList<QAction *> remaining = menu->actions();
    for (QAction *action : remaining) {
        menu->removeAction(action);
    }
    for (const auto &action : original) {
        if (action) {
            menu->addAction(action);
        }
    }
    for (QAction *action : std::as_const(added)) {
        menu->addAction(action);
    }
}

/**
 * Remove all entries with a key contained in @p keys from @p menu until it is hidden.
 */
void hideActions(QMenu *menu, const QStringList &keys)
{
    if (!menu) {
        return;
    }

    // never stack up removals, start from the complete menu
    restoreActions(menu);

    const QList<QAction *> toRemove = actionsWithKeys(menu, keys);
    if (toRemove.isEmpty()) {
        return;
    }

    ensureMenuChanges(menu);
    for (QAction *action : toRemove) {
        menu->removeAction(action);
    }
}

QAction *createEntryAction(const KateContextMenu::Entry &entry, QObject *parent)
{
    return KateContextMenu::setActionKey(new QAction(QIcon::fromTheme(entry.iconName), entry.text, parent), entry.key);
}

QMenu *createEntryMenu(const KateContextMenu::Entry &entry, QWidget *parent)
{
    auto *menu = new QMenu(entry.text, parent);
    menu->setIcon(QIcon::fromTheme(entry.iconName));
    KateContextMenu::setActionKey(menu->menuAction(), entry.key);
    return menu;
}
}

QAction *KateContextMenu::MenuDescription::createAction(const QString &key, QObject *parent) const
{
    return createEntryAction(findEntry(*this, key), parent);
}

QMenu *KateContextMenu::MenuDescription::createMenu(const QString &key, QWidget *parent) const
{
    return createEntryMenu(findEntry(*this, key), parent);
}

QString KateContextMenu::actionKey(const QAction *action)
{
    if (!action || action->isSeparator()) {
        return {};
    }

    if (!action->objectName().isEmpty()) {
        return action->objectName();
    }

    // XMLGUI sub menus carry the name on the menu, not on its menu action
    if (action->menu()) {
        return action->menu()->objectName();
    }

    return {};
}

QAction *KateContextMenu::setActionKey(QAction *action, const QString &key)
{
    if (action) {
        action->setObjectName(key);
    }
    return action;
}

void KateContextMenu::Manager::registerMenu(const MenuDescription &description)
{
    for (auto &menu : m_menus) {
        if (menu.id == description.id) {
            menu = description;
            return;
        }
    }
    m_menus.push_back(description);
}

void KateContextMenu::Manager::unregisterMenu(const QString &id)
{
    m_menus.removeIf([&id](const MenuDescription &menu) {
        return menu.id == id;
    });
}

QList<KateContextMenu::MenuDescription> KateContextMenu::Manager::registeredMenus() const
{
    return m_menus;
}

QStringList KateContextMenu::Manager::hiddenActions(const QString &menuId)
{
    return KConfigGroup(KSharedConfig::openConfig(), s_configGroup).readEntry(hiddenActionsConfigKey(menuId), QStringList());
}

void KateContextMenu::Manager::setHiddenActions(const QString &menuId, const QStringList &keys)
{
    KConfigGroup cg(KSharedConfig::openConfig(), s_configGroup);
    if (keys.isEmpty()) {
        cg.deleteEntry(hiddenActionsConfigKey(menuId));
    } else {
        cg.writeEntry(hiddenActionsConfigKey(menuId), keys);
    }
}

void KateContextMenu::Manager::applyHiddenActions(QMenu *menu, const QString &menuId)
{
    hideActions(menu, hiddenActions(menuId));
}

void KateContextMenu::moveActionsToEnd(QMenu *menu, const QStringList &keys)
{
    if (!menu) {
        return;
    }

    const QList<QAction *> toMove = actionsWithKeys(menu, keys);
    if (toMove.isEmpty()) {
        return;
    }

    // the separator is owned by the changes and vanishes with them, QMenu hides it if nothing visible follows
    MenuChanges *changes = ensureMenuChanges(menu);
    auto *separator = new QAction(changes);
    separator->setSeparator(true);
    menu->addAction(separator);

    for (QAction *action : toMove) {
        menu->removeAction(action);
        menu->addAction(action);
    }
}

#include "katecontextmenu.moc"
