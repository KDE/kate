/*
    SPDX-FileCopyrightText: 2026 Patrizio Bekerle <patrizio@bekerle.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#pragma once

#include "kateprivate_export.h"

#include <QList>
#include <QString>
#include <QStringList>

class QAction;
class QMenu;
class QObject;
class QWidget;

/**
 * Allows the user to hide entries of context menus, similar to
 * the "Context Menu" settings page of Dolphin.
 *
 * Some menus, like the editor context menu, are XMLGUI containers shared between
 * all views of a main window and their actions are shared with the main menu,
 * toolbars and shortcuts. Therefore we can't just set actions invisible, instead
 * the hidden entries get removed from the menu right before it is shown and are
 * put back to their original positions once the menu is hidden again.
 *
 * Menus built on the fly describe their entries with a MenuDescription, create
 * them with it, register it with the manager and call applyHiddenActions before
 * showing the menu.
 */
namespace KateContextMenu
{
/**
 * Identifiers of the context menus known to Kate.
 * The identifier is part of the configuration key, don't change them.
 */
inline constexpr QLatin1StringView EditorMenu("Editor");
inline constexpr QLatin1StringView TabMenu("Tab");
inline constexpr QLatin1StringView DocumentsMenu("Documents");
inline constexpr QLatin1StringView ProjectsMenu("Projects");

/**
 * One configurable entry of a context menu. Text may contain accelerator markers;
 * the configuration page removes them for display.
 */
struct Entry {
    QString key;
    QString text;
    QString iconName;
};

/**
 * Description of a context menu, used to fill the configuration page.
 */
struct MenuDescription {
    QString id;
    QString name;
    QString iconName;
    QList<Entry> entries;

    /** Create an action owned by parent using the entry's key, text and icon. The key must exist in entries. */
    KATE_PRIVATE_EXPORT [[nodiscard]] QAction *createAction(const QString &key, QObject *parent) const;

    /** Create a submenu using the entry's key, text and icon. The key must exist in entries. */
    KATE_PRIVATE_EXPORT [[nodiscard]] QMenu *createMenu(const QString &key, QWidget *parent) const;
};

/**
 * Application-owned context menu registration and configuration.
 */
class KATE_PRIVATE_EXPORT Manager
{
public:
    /**
     * Register a configurable menu, replacing an existing one with the same id.
     * Plugins register on creation and unregister on destruction.
     */
    void registerMenu(const MenuDescription &description);

    /** Remove the context menu with the given id from the configurable menus. */
    void unregisterMenu(const QString &id);

    /** All currently registered context menus, in registration order. */
    [[nodiscard]] QList<MenuDescription> registeredMenus() const;

    /** Keys of the entries the user chose to hide. */
    [[nodiscard]] static QStringList hiddenActions(const QString &menuId);

    /** Store the keys of the entries that shall be hidden. */
    void setHiddenActions(const QString &menuId, const QStringList &keys);

    /** Apply the configured hidden entries right before showing a menu. */
    static void applyHiddenActions(QMenu *menu, const QString &menuId);

private:
    QList<MenuDescription> m_menus;
};

/**
 * Stable key used to identify a context menu entry in the configuration.
 * This is the action name for normal actions and the menu name for sub menus.
 */
[[nodiscard]] KATE_PRIVATE_EXPORT QString actionKey(const QAction *action);

/**
 * Give @p action the stable key @p key, returns the action for convenience.
 * Only use this for actions owned by the menu, shared actions already have a name.
 */
KATE_PRIVATE_EXPORT QAction *setActionKey(QAction *action, const QString &key);

/**
 * Move all entries with a key contained in @p keys to the end of @p menu, after a separator.
 * Useful for entries of plugins that shall not push the common editing actions down,
 * XMLGUI merges the entries of plugins in front of the ones of the editor component.
 * Like hidden entries, the original order is restored once the menu is hidden.
 * Call this after applyHiddenActions, which restores first.
 */
KATE_PRIVATE_EXPORT void moveActionsToEnd(QMenu *menu, const QStringList &keys);
}
