/* This file is part of the KDE project
   SPDX-FileCopyrightText: 2021 Méven Car <meven.car@kdemail.net>

   SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "katestashmanager.h"
#include "kateapp.h"
#include "katedebug.h"

#include <KTextEditor/Editor>

#include <KConfigGroup>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>

// the stash directory of a session is named after its session file
static QString stashPath(const QString &sessionFile)
{
    const QString appDataPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return QStringLiteral("%1/stash/%2").arg(appDataPath, QFileInfo(sessionFile).fileName());
}

// the session refers to the stash files with their absolute path
static void rebaseStashedFiles(KConfig *config, const QString &oldPath, const QString &newPath)
{
    const auto groups = config->groupList();
    for (const auto &group : groups) {
        KConfigGroup cg(config, group);
        const QString stashedFile = cg.readEntry("stashedFile");
        if (stashedFile.startsWith(oldPath + u'/')) {
            cg.writeEntry("stashedFile", QString(newPath + stashedFile.mid(oldPath.size())));
        }
    }
}

void KateStashManager::clearStashForSession(const KateSession::Ptr &session)
{
    // we should avoid to kill stuff for these, they can't be stashed
    if (session->isAnonymous() || session->file().isEmpty()) {
        return;
    }

    QDir(stashPath(session->file())).removeRecursively();
}

void KateStashManager::moveStashForSession(const KateSession::Ptr &session, const QString &oldSessionFile)
{
    if (session->isAnonymous() || session->file().isEmpty() || oldSessionFile.isEmpty()) {
        return;
    }

    const QString oldPath = stashPath(oldSessionFile);
    const QString newPath = stashPath(session->file());
    if (oldPath == newPath || !QDir(oldPath).exists()) {
        return;
    }

    // a left over stash of an older session with the new name is of no use
    QDir(newPath).removeRecursively();
    if (!QDir().rename(oldPath, newPath)) {
        qCWarning(LOG_KATE, "Could not move the stash %ls to %ls", qUtf16Printable(oldPath), qUtf16Printable(newPath));
        return;
    }

    rebaseStashedFiles(session->config(), oldPath, newPath);
}

void KateStashManager::copyStashForSession(const KateSession::Ptr &session, const QString &sourceSessionFile)
{
    if (session->isAnonymous() || session->file().isEmpty() || sourceSessionFile.isEmpty()) {
        return;
    }

    const QString sourcePath = stashPath(sourceSessionFile);
    const QString newPath = stashPath(session->file());
    if (sourcePath == newPath || !QDir(sourcePath).exists()) {
        return;
    }

    // a left over stash of an older session with the new name is of no use
    QDir(newPath).removeRecursively();
    if (!QDir().mkpath(newPath)) {
        qCWarning(LOG_KATE, "Could not create the stash %ls", qUtf16Printable(newPath));
        return;
    }

    // the copy gets its own stash files, opening one session removes the files it pops
    const QDir sourceDir(sourcePath);
    const auto files = sourceDir.entryList(QDir::Files);
    for (const auto &file : files) {
        if (!QFile::copy(sourceDir.filePath(file), newPath + u'/' + file)) {
            qCWarning(LOG_KATE, "Could not copy the stash file %ls to %ls", qUtf16Printable(sourceDir.filePath(file)), qUtf16Printable(newPath));
        }
    }

    rebaseStashedFiles(session->config(), sourcePath, newPath);
}

void KateStashManager::stashDocuments(KConfig *config, std::span<KTextEditor::Document *const> documents)
{
    if (!canStash()) {
        return;
    }
    qCDebug(LOG_KATE, "%s", __func__);

    // prepare stash directory, create it recursively if needed
    const QString path = stashPath(KateApp::self()->sessionManager()->activeSession()->file());
    QDir().mkpath(path);

    // forget documents that are gone
    std::erase_if(m_stashedDocuments, [](const auto &stashed) {
        return !stashed.second.doc;
    });

    // the stash files that are still in use, all others are removed below
    QStringList usedFiles;

    for (int i = 0; i < (int)documents.size(); ++i) {
        auto doc = documents[i];
        const QString stashfileName = QStringLiteral("Document %1").arg(i);
        KConfigGroup cg(config, stashfileName);
        if (willStashDoc(doc)) {
            // Stash changes
            QString stashedFile = path + QStringLiteral("/") + stashfileName;

            // only write the content if it changed since it was stashed to this file
            const auto it = m_stashedDocuments.find(doc);
            const bool changed = it == m_stashedDocuments.end() || it->second.doc != doc || it->second.file != stashedFile
                || it->second.revision != doc->revision() || !QFile::exists(stashedFile);
            if (changed) {
                // create a temp doc to stash it. We dont want to change the url of the original doc
                std::unique_ptr<KTextEditor::Document> tmpDoc(KTextEditor::Editor::instance()->createDocument(nullptr));
                // use the encoding of the document, popDocument reads the stash with it
                tmpDoc->setEncoding(doc->encoding());
                tmpDoc->setText(doc->text());

                // the file belongs to this document now
                std::erase_if(m_stashedDocuments, [&stashedFile](const auto &stashed) {
                    return stashed.second.file == stashedFile;
                });

                // save the current document changes to stash
                if (!tmpDoc->saveAs(QUrl::fromLocalFile(stashedFile))) {
                    qCWarning(LOG_KATE, "Could not write to stash file %ls", qUtf16Printable(stashedFile));
                    m_stashedDocuments.erase(doc);
                    cg.deleteEntry("stashedFile");
                    cg.deleteEntry("checksum");
                    continue;
                }
                m_stashedDocuments[doc] = {.doc = doc, .file = stashedFile, .revision = doc->revision()};
            }

            // write stash metadata to config
            cg.writeEntry("stashedFile", stashedFile);
            if (doc->url().isValid()) {
                // save checksum for already-saved documents
                cg.writeEntry("checksum", doc->checksum().toHex());
            }
            usedFiles.push_back(stashfileName);
        } else {
            // not stashed (anymore): the session must not refer to an old stash file
            cg.deleteEntry("stashedFile");
            cg.deleteEntry("checksum");
        }
    }

    // remove the stash files of documents that were closed, saved or moved meanwhile
    QDir stashDir(path);
    const auto files = stashDir.entryList(QDir::Files);
    for (const auto &file : files) {
        if (!usedFiles.contains(file)) {
            stashDir.remove(file);
        }
    }
}

bool KateStashManager::willStashDoc(KTextEditor::Document *doc) const
{
    Q_ASSERT(canStash());

    if (doc->isEmpty()) {
        return false;
    }
    if (doc->url().isEmpty()) {
        return stashNewUnsavedFiles;
    }
    if (doc->isModified() && doc->url().isLocalFile()) {
        const QString path = doc->url().toLocalFile();
        if (path.startsWith(QDir::tempPath())) {
            return false; // inside tmp resource, do not stash
        }
        return stashUnsavedChanges;
    }
    return false;
}

bool KateStashManager::canStash() const
{
    const KateSession::Ptr activeSession = KateApp::self()->sessionManager()->activeSession();
    return activeSession && !activeSession->isAnonymous() && !activeSession->file().isEmpty();
}

void KateStashManager::popDocument(KTextEditor::Document *doc, const KConfigGroup &kconfig)
{
    if (!(kconfig.hasKey("stashedFile"))) {
        return;
    }
    qCDebug(LOG_KATE, "popping stashed document %ls", qUtf16Printable(doc->url().toString()));

    // read metadata
    const auto stashedFile = kconfig.readEntry("stashedFile");
    const auto url = QUrl(kconfig.readEntry("URL"));

    // the stash file is gone, keep the document as it is
    if (!QFile::exists(stashedFile)) {
        qCWarning(LOG_KATE, "Stash file %ls does not exist", qUtf16Printable(stashedFile));
        return;
    }

    bool checksumOk = true;
    if (url.isValid()) {
        // hex encoded, older versions stored the raw bytes of the SHA1
        const QByteArray storedSum = kconfig.readEntry("checksum", QByteArray());
        const QByteArray sum = storedSum.size() == 40 ? QByteArray::fromHex(storedSum) : storedSum;
        checksumOk = sum == doc->checksum();
    }

    if (checksumOk) {
        // open file with stashed content
        // use dummy document to have proper encoding and line ending handling, see bug 489360
        std::unique_ptr<KTextEditor::Document> tmpDoc(KTextEditor::Editor::instance()->createDocument(nullptr));
        tmpDoc->setEncoding(doc->encoding());
        if (!tmpDoc->openUrl(QUrl::fromLocalFile(stashedFile))) {
            // keep the document and the stash file, the stashed content is not lost
            qCWarning(LOG_KATE, "Could not read stash file %ls", qUtf16Printable(stashedFile));
            return;
        }
        doc->setText(tmpDoc->text());

        // clean stashed file
        if (!QFile::remove(stashedFile)) {
            qCWarning(LOG_KATE, "Could not remove stash file %ls", qUtf16Printable(stashedFile));
        }
    }
}
