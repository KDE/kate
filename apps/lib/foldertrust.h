/*
    SPDX-FileCopyrightText: 2026 Kate Developers

    SPDX-License-Identifier: MIT
*/

#pragma once

#include "kateprivate_export.h"

#include <QString>
#include <QStringList>

#include <optional>

class QWidget;

/**
 * Folder trust handling.
 *
 * Running git inside a repository is unsafe if the repository is not trusted: its
 * configuration (.git/config) can make git execute arbitrary programs, e.g. via
 * filter drivers, diff.external, textconv or core.fsmonitor, even for read-only commands.
 *
 * setupGitProcess() refuses to run git inside a repository whose top-level folder
 * is not trusted. Use ensureTrusted() at points where the user opens something
 * (documents, projects, explicit git actions) to ask them.
 */
namespace FolderTrust
{
/**
 * Find the top-level folder of the git repository containing @p path, the same way
 * git discovers it: the nearest parent (including @p path itself) containing ".git".
 * Does not run git.
 */
[[nodiscard]] KATE_PRIVATE_EXPORT std::optional<QString> findRepositoryRoot(const QString &path);

/**
 * Is it safe to run git with @p workingDirectory?
 * True if the folder is not inside a git repository or the repository is inside a trusted folder.
 * Never blocks, can be called from any thread.
 */
[[nodiscard]] KATE_PRIVATE_EXPORT bool isGitAllowed(const QString &workingDirectory);

/**
 * Is @p folder equal to or inside a trusted folder?
 * Never blocks, can be called from any thread.
 */
[[nodiscard]] KATE_PRIVATE_EXPORT bool isTrusted(const QString &folder);

/**
 * Make sure the folder (or, if it is inside a git repository, the repository) is trusted.
 * Asks the user with a blocking dialog if it is not known yet.
 * If the user declines, a warning is shown and they are not asked again for this folder during this session.
 * GUI thread only.
 *
 * @param folder folder to check
 * @param onlyRepositories if true, folders outside git repositories are not asked about and true is returned
 * @return true if the folder is trusted
 */
KATE_PRIVATE_EXPORT bool ensureTrusted(const QString &folder, bool onlyRepositories = false);

/**
 * List of trusted folders, as stored in the configuration.
 */
[[nodiscard]] KATE_PRIVATE_EXPORT QStringList trustedFolders();

/**
 * Replace the list of trusted folders and store it in the configuration.
 * Also forgets folders the user declined during this session. GUI thread only.
 */
KATE_PRIVATE_EXPORT void setTrustedFolders(const QStringList &folders);
}
