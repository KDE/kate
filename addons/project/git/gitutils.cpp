/*
    SPDX-FileCopyrightText: 2021 Waqar Ahmed <waqar.17a@gmail.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "gitutils.h"

#include "hostprocess.h"
#include <bytearraysplitter.h>
#include <gitprocess.h>

#include <QProcess>

bool GitUtils::isGitRepo(const QString &repo)
{
    QProcess git;
    if (!setupGitProcess(git, repo, {QStringLiteral("rev-parse"), QStringLiteral("--is-inside-work-tree")})) {
        return false;
    }

    startHostProcess(git, QProcess::ReadOnly);
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        return git.readAll().trimmed() == "true";
    }
    return false;
}

QString GitUtils::getCurrentBranchName(const QString &repo)
{
    // clang-format off
    QStringList argsList[3] =
    {
        {QStringLiteral("symbolic-ref"), QStringLiteral("--short"), QStringLiteral("HEAD")},
        {QStringLiteral("describe"), QStringLiteral("--exact-match"), QStringLiteral("HEAD")},
        {QStringLiteral("rev-parse"), QStringLiteral("--short"), QStringLiteral("HEAD")}
    };
    // clang-format on

    for (int i = 0; i < 3; ++i) {
        QProcess git;
        if (!setupGitProcess(git, repo, argsList[i])) {
            return {};
        }

        startHostProcess(git, QProcess::ReadOnly);
        if (git.waitForStarted() && git.waitForFinished(-1)) {
            if (git.exitStatus() == QProcess::NormalExit && git.exitCode() == 0) {
                return QString::fromUtf8(git.readAllStandardOutput().trimmed());
            }
        }
    }

    // give up
    return {};
}

GitUtils::CheckoutResult GitUtils::checkoutBranch(const QString &repo, const QString &branch)
{
    QProcess git;
    if (!setupGitProcess(git, repo, {QStringLiteral("checkout"), branch})) {
        return CheckoutResult{};
    }

    startHostProcess(git, QProcess::ReadOnly);
    CheckoutResult res;
    res.branch = branch;
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        res.returnCode = git.exitCode();
        res.error = QString::fromUtf8(git.readAllStandardError());
    }
    return res;
}

GitUtils::CheckoutResult GitUtils::checkoutNewBranch(const QString &repo, const QString &newBranch, const QString &fromBranch)
{
    QProcess git;
    QStringList args{QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), newBranch};
    if (!fromBranch.isEmpty()) {
        args.append(fromBranch);
    }

    if (!setupGitProcess(git, repo, args)) {
        return CheckoutResult{};
    }

    startHostProcess(git, QProcess::ReadOnly);
    CheckoutResult res;
    res.branch = newBranch;
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        res.returnCode = git.exitCode();
        res.error = QString::fromUtf8(git.readAllStandardError());
    }
    return res;
}

static GitUtils::Branch parseLocalBranch(strview raw)
{
    static constexpr size_t len = sizeof("refs/heads/") - 1;
    return GitUtils::Branch{.name = strview(raw.substr(len)).toString(), .remote = QString(), .refType = GitUtils::Head, .lastCommit = QString()};
}

static GitUtils::Branch parseRemoteBranch(strview raw)
{
    static constexpr size_t len = sizeof("refs/remotes/") - 1;
    const size_t indexofRemote = raw.find('/', len);
    const size_t remoteLen = indexofRemote == strview::npos ? strview::npos : indexofRemote - len;
    return GitUtils::Branch{.name = strview(raw.substr(len)).toString(),
                            .remote = strview(raw.substr(len, remoteLen)).toString(),
                            .refType = GitUtils::Remote,
                            .lastCommit = QString()};
}

QList<GitUtils::Branch> GitUtils::getAllBranchesAndTags(const QString &repo, RefType ref)
{
    // git for-each-ref --format '%(refname)' --sort=-committerdate ...
    QProcess git;

    QStringList args{QStringLiteral("for-each-ref"),
                     QStringLiteral("--format"),
                     QStringLiteral("%(refname)%00%(committerdate:relative)"),
                     QStringLiteral("--sort=-committerdate")};
    if (ref & RefType::Head) {
        args.append(QStringLiteral("refs/heads"));
    }
    if (ref & RefType::Remote) {
        args.append(QStringLiteral("refs/remotes"));
    }
    if (ref & RefType::Tag) {
        args.append(QStringLiteral("refs/tags"));
        args.append(QStringLiteral("--sort=-taggerdate"));
    }

    if (!setupGitProcess(git, repo, args)) {
        return {};
    }

    startHostProcess(git, QProcess::ReadOnly);
    QList<Branch> branches;
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        const QByteArray gitout = git.readAllStandardOutput();

        QList<strview> splitted;
        for (strview o : ByteArraySplitter(gitout, '\n')) {
            splitted.clear();
            ByteArraySplitter(o, '\0').toContainer(splitted);

            if (splitted.size() != 2) {
                continue;
            }

            if (ref & Head && o.starts_with("refs/heads/")) {
                branches.append(parseLocalBranch(splitted[0]));
            } else if (ref & Remote && o.starts_with("refs/remotes/")) {
                branches.append(parseRemoteBranch(splitted[0]));
            } else if (ref & Tag && o.starts_with("refs/tags/")) {
                static constexpr size_t len = sizeof("refs/tags/") - 1;
                QString name = strview(splitted[0].substr(len)).toString();
                branches.append({.name = name, .remote = {}, .refType = RefType::Tag, .lastCommit = QString()});
            }
            if (!branches.isEmpty()) {
                branches.back().lastActivity = splitted[1].toString();
            }
        }
    }

    // sort the branches, local first, then remote
    std::stable_sort(branches.begin(), branches.end(), [](const Branch &l, const Branch &r) {
        return l.refType < r.refType;
    });

    return branches;
}

QList<GitUtils::Branch> GitUtils::getAllLocalBranchesWithLastCommitSubject(const QString &repo)
{
    // git for-each-ref --format '%(refname)' --sort=-committerdate ...
    QProcess git;

    QStringList args{QStringLiteral("for-each-ref"),
                     QStringLiteral("--format"),
                     QStringLiteral("%(refname)%00%(contents:subject)%00%(committerdate:relative)"),
                     QStringLiteral("--sort=-committerdate"),
                     QStringLiteral("refs/heads")};

    if (!setupGitProcess(git, repo, args)) {
        return {};
    }

    startHostProcess(git, QProcess::ReadOnly);
    QList<Branch> branches;
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        const QByteArray gitout = git.readAllStandardOutput();

        QList<strview> tokens;
        for (strview row : ByteArraySplitter(gitout, '\n')) {
            tokens.clear();
            ByteArraySplitter(row, '\0').toContainer(tokens);
            if (tokens.size() != 3) {
                continue;
            }

            branches << GitUtils::Branch{
                .name = parseLocalBranch(tokens[0]).name,
                .remote = QString(),
                .refType = GitUtils::Head,
                .lastCommit = tokens[1].toString(),
                .lastActivity = tokens[2].toString(),
            };
        }
    }

    return branches;
}

QList<GitUtils::Branch> GitUtils::getAllBranches(const QString &repo)
{
    return getAllBranchesAndTags(repo, static_cast<RefType>(RefType::Head | RefType::Remote));
}

GitUtils::CommitMessage GitUtils::getLastCommitMessage(const QString &repo)
{
    // git log -1 --pretty=%B
    QProcess git;
    if (!setupGitProcess(git, repo, {QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--pretty=%B")})) {
        return {};
    }

    startHostProcess(git, QProcess::ReadOnly);
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        if (git.exitCode() != 0 || git.exitStatus() != QProcess::NormalExit) {
            return {};
        }

        QList<QByteArray> output = git.readAllStandardOutput().split('\n');
        if (output.isEmpty()) {
            return {};
        }

        QString msg = QString::fromUtf8(output.at(0));
        QString desc;
        if (output.size() > 1) {
            desc = std::accumulate(output.cbegin() + 1, output.cend(), QString(), [](const QString &line, const QByteArray &ba) {
                return QString(line + QString::fromUtf8(ba) + QStringLiteral("\n"));
            });
            desc = desc.trimmed();
        }
        return {msg, desc};
    }
    return {};
}

GitUtils::Result GitUtils::deleteBranches(const QStringList &branches, const QString &repo)
{
    QStringList args = {QStringLiteral("branch"), QStringLiteral("-D")};
    args << branches;

    QProcess git;
    if (!setupGitProcess(git, repo, args)) {
        return {};
    }

    startHostProcess(git, QProcess::ReadOnly);
    if (git.waitForStarted() && git.waitForFinished(-1)) {
        QString out = QString::fromLatin1(git.readAllStandardError()) + QString::fromLatin1(git.readAllStandardOutput());
        return {.error = out, .returnCode = git.exitCode()};
    }

    return {.error = QString(), .returnCode = -1};
}
