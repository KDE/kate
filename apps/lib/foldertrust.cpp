/*
    SPDX-FileCopyrightText: 2026 Kate Developers

    SPDX-License-Identifier: MIT
*/

#include "foldertrust.h"
#include "ktexteditor_utils.h"

#include <KConfigGroup>
#include <KLocalizedString>
#include <KSharedConfig>

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QMessageBox>
#include <QMutex>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>

namespace
{
const QString &configGroupName()
{
    static const QString name = QStringLiteral("Trusted Folders");
    return name;
}

struct TrustState {
    QMutex mutex;
    bool loaded = false;
    // canonical paths of trusted folders, guarded by mutex
    QStringList trusted;
    // GUI thread only: folders declined in this session and folders we are currently asking about
    QSet<QString> declined;
    QSet<QString> asking;
};

TrustState &state()
{
    static TrustState s;
    return s;
}

QString canonicalFolder(const QString &path)
{
    const QFileInfo fi(path);
    const QString canonical = fi.canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : canonical;
}

// mutex must be held
void ensureLoaded(TrustState &s)
{
    if (s.loaded) {
        return;
    }
    s.loaded = true;
    const KConfigGroup cg(KSharedConfig::openConfig(), configGroupName());
    s.trusted.clear();
    for (const QString &folder : cg.readEntry("Folders", QStringList())) {
        if (!folder.isEmpty()) {
            s.trusted.push_back(canonicalFolder(folder));
        }
    }
}

bool isInside(const QString &dir, const QString &parent)
{
    if (dir == parent) {
        return true;
    }
    return dir.startsWith(parent.endsWith(u'/') ? parent : parent + u'/');
}

// unit tests must never block on a dialog and need to run git in temporary repositories
bool testMode()
{
    return QStandardPaths::isTestModeEnabled();
}
}

std::optional<QString> FolderTrust::findRepositoryRoot(const QString &path)
{
    if (path.isEmpty()) {
        return std::nullopt;
    }

    QString start = canonicalFolder(path);
    if (QFileInfo(start).isFile()) {
        start = QFileInfo(start).absolutePath();
    }

    // same discovery as git: ".git" may be a folder or a file (worktrees, submodules)
    QDir dir(start);
    while (true) {
        if (QFileInfo::exists(dir.filePath(QStringLiteral(".git")))) {
            return dir.absolutePath();
        }
        if (!dir.cdUp()) {
            return std::nullopt;
        }
    }
}

bool FolderTrust::isTrusted(const QString &folder)
{
    if (testMode()) {
        return true;
    }

    const QString dir = canonicalFolder(folder);
    auto &s = state();
    QMutexLocker locker(&s.mutex);
    ensureLoaded(s);
    return std::any_of(s.trusted.cbegin(), s.trusted.cend(), [&dir](const QString &trusted) {
        return isInside(dir, trusted);
    });
}

bool FolderTrust::isGitAllowed(const QString &workingDirectory)
{
    // outside of any repository git only reads the user's global and system configuration
    // embedded bare repositories are refused via safe.bareRepository=explicit in setupGitProcess
    const auto root = findRepositoryRoot(workingDirectory);
    return !root || isTrusted(*root);
}

bool FolderTrust::ensureTrusted(const QString &folder, bool onlyRepositories)
{
    if (testMode()) {
        return true;
    }

    const auto root = findRepositoryRoot(folder);
    if (!root && onlyRepositories) {
        return true;
    }

    // ask about the repository, its configuration is what makes git run programs
    const QString dir = root ? *root : canonicalFolder(folder);
    if (isTrusted(dir)) {
        return true;
    }

    auto &s = state();

    // declined before or the question is pending (we got re-entered from the dialog's event loop)
    if (s.declined.contains(dir) || s.asking.contains(dir)) {
        return false;
    }

    s.asking.insert(dir);
    const auto answer = QMessageBox::question(QApplication::activeWindow(),
                                              i18n("Trust Folder?"),
                                              i18n("<p>Do you trust the authors of the files in this folder?</p>"
                                                   "<p><b>%1</b></p>"
                                                   "<p>%2 runs tools like <i>git</i> inside this folder. "
                                                   "A malicious repository can make these tools execute arbitrary programs.</p>"
                                                   "<p>If you do not trust this folder, git features are disabled for it.</p>",
                                                   dir.toHtmlEscaped(),
                                                   QApplication::applicationDisplayName()),
                                              QMessageBox::Yes | QMessageBox::No,
                                              QMessageBox::No);
    s.asking.remove(dir);

    if (answer == QMessageBox::Yes) {
        if (!isTrusted(dir)) {
            auto folders = trustedFolders();
            folders.push_back(dir);
            setTrustedFolders(folders);
        }
        return true;
    }

    s.declined.insert(dir);
    Utils::showMessage(i18n("Git features are disabled for '%1' because the folder is not trusted. "
                            "You can trust it in Settings > Configure %2 > Behavior > Trusted Folders.",
                            dir,
                            QApplication::applicationDisplayName()),
                       QIcon::fromTheme(QStringLiteral("security-low")),
                       i18n("Trust"),
                       MessageType::Warning);
    return false;
}

QStringList FolderTrust::trustedFolders()
{
    auto &s = state();
    QMutexLocker locker(&s.mutex);
    ensureLoaded(s);
    return s.trusted;
}

void FolderTrust::setTrustedFolders(const QStringList &folders)
{
    QStringList trusted;
    for (const QString &folder : folders) {
        if (folder.isEmpty()) {
            continue;
        }
        const QString dir = canonicalFolder(folder);
        if (!trusted.contains(dir)) {
            trusted.push_back(dir);
        }
    }

    auto &s = state();
    {
        QMutexLocker locker(&s.mutex);
        s.loaded = true;
        s.trusted = trusted;
    }
    // the user may have changed their mind, allow asking again
    s.declined.clear();

    KConfigGroup cg(KSharedConfig::openConfig(), configGroupName());
    cg.writeEntry("Folders", trusted);
    cg.sync();
}
