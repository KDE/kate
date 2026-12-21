/*
    SPDX-FileCopyrightText: 2011-21 Kåre Särs <kare.sars@iki.fi>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "SearchOpenFiles.h"

SearchOpenFiles::SearchOpenFiles(QObject *parent)
    : QObject(parent)
{
    m_nextRunTimer.setInterval(0);
    m_nextRunTimer.setSingleShot(true);
    connect(&m_nextRunTimer, &QTimer::timeout, this, [this]() {
        doSearchNextFile(m_nextLine);
    });
}

bool SearchOpenFiles::isSearching() const
{
    return !m_cancelSearch;
}

void SearchOpenFiles::startSearch(const QList<KTextEditor::Document *> &list, const QRegularExpression &regexp)
{
    if (m_nextFileIndex != -1) {
        return;
    }

    m_docList = list;
    m_nextFileIndex = 0;
    m_regExp = regexp;
    m_cancelSearch = false;
    m_terminateSearch = false;
    m_statusTime.restart();
    m_nextLine = 0;
    m_nextRunTimer.start(0);
}

void SearchOpenFiles::terminateSearch()
{
    cancelSearch();
    m_terminateSearch = true;
    m_nextFileIndex = -1;
    m_nextLine = -1;
    m_nextRunTimer.stop();
}

void SearchOpenFiles::cancelSearch()
{
    m_cancelSearch = true;
    releaseMultiLineBuffers();
}

void SearchOpenFiles::releaseMultiLineBuffers()
{
    m_fullDoc.clear();
    m_lineStart = QList<int>();
}

void SearchOpenFiles::doSearchNextFile(int startLine)
{
    if (m_cancelSearch || m_nextFileIndex >= m_docList.size()) {
        m_nextFileIndex = -1;
        m_cancelSearch = true;
        m_nextLine = -1;
        Q_EMIT searchDone();
        return;
    }

    // NOTE The document managers signal documentWillBeDeleted() must be connected to
    // cancelSearch(). A closed file could lead to a crash if it is not handled.
    int line = searchOpenFile(m_docList[m_nextFileIndex], m_regExp, startLine);
    if (line == 0) {
        // file searched go to next
        m_nextFileIndex++;
        if (m_nextFileIndex == m_docList.size()) {
            m_nextFileIndex = -1;
            m_cancelSearch = true;
            Q_EMIT searchDone();
            // done, running again would only emit searchDone() a second time
            return;
        }
        m_nextLine = 0;
    } else {
        m_nextLine = line;
    }
    m_nextRunTimer.start();
}

int SearchOpenFiles::searchOpenFile(KTextEditor::Document *doc, const QRegularExpression &regExp, int startLine)
{
    if (m_statusTime.elapsed() > 100) {
        m_statusTime.restart();
        Q_EMIT searching(doc->url().toString());
    }

    if (regExp.patternOptions().testFlag(QRegularExpression::MultilineOption) && regExp.pattern().contains(QLatin1String("\\n"))) {
        const int nextLine = searchMultiLineRegExp(doc, regExp, startLine);
        // Only a running timer-driven search will resume. Search while typing stops after one pass.
        if (nextLine == 0 || !isSearching()) {
            releaseMultiLineBuffers();
        }
        return nextLine;
    }

    return searchSingleLineRegExp(doc, regExp, startLine);
}

int SearchOpenFiles::searchSingleLineRegExp(KTextEditor::Document *doc, const QRegularExpression &regExp, int startLine)
{
    QElapsedTimer time;

    time.start();
    int resultLine = 0;
    QList<KateSearchMatch> matches;
    for (int line = startLine; line < doc->lines(); line++) {
        if (time.elapsed() > 100) {
            // qDebug() << "Search time exceeded" << time.elapsed() << line;
            resultLine = line;
            break;
        }
        const auto lineStr = doc->line(line);
        auto it = regExp.globalMatch(lineStr);
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            if (match.capturedLength() == 0) {
                continue;
            }
            const int column = match.capturedStart();
            const int endColumn = column + match.capturedLength();
            const auto [preContextStart, postContextLen] = MatchModel::contextLengths(lineStr.size(), column, endColumn);
            QString preContext = lineStr.mid(preContextStart, column - preContextStart);
            QString postContext = lineStr.mid(endColumn, postContextLen);

            matches.push_back(KateSearchMatch{.preMatchStr = preContext,
                                              .matchStr = match.captured(),
                                              .postMatchStr = postContext,
                                              .replaceText = QString(),
                                              .range = KTextEditor::Range{line, column, line, endColumn},
                                              .checked = true,
                                              .matchesFilter = true});
        }
    }

    // Q_EMIT all matches batched
    Q_EMIT matchesFound(doc->url(), matches, doc);

    return resultLine;
}

int SearchOpenFiles::searchMultiLineRegExp(KTextEditor::Document *doc, const QRegularExpression &regExp, int inStartLine)
{
    int column = 0;
    int startLine = 0;
    QElapsedTimer time;
    time.start();
    QRegularExpression tmpRegExp = regExp;

    if (inStartLine == 0) {
        // Copy the whole file to a temporary buffer to be able to search newlines
        m_fullDoc.clear();
        m_lineStart.clear();
        m_lineStart << 0;
        for (int i = 0; i < doc->lines(); i++) {
            m_fullDoc += doc->line(i) + u'\n';
            m_lineStart << m_fullDoc.size();
        }
        if (!regExp.pattern().endsWith(u'$')) {
            // if regExp ends with '$' leave the extra newline at the end as
            // '$' will be replaced with (?=\\n), which needs the extra newline
            m_fullDoc.remove(m_fullDoc.size() - 1, 1);
        }
    } else {
        if (inStartLine > 0 && inStartLine < m_lineStart.size()) {
            column = m_lineStart[inStartLine];
            startLine = inStartLine;
        } else {
            return 0;
        }
    }

    if (regExp.pattern().endsWith(u'$')) {
        QString newPatern = tmpRegExp.pattern();
        newPatern.replace(QStringLiteral("$"), QStringLiteral("(?=\\n)"));
        tmpRegExp.setPattern(newPatern);
    }

    int resultLine = 0;
    QList<KateSearchMatch> matches;
    auto it = tmpRegExp.globalMatch(m_fullDoc, column);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        if (match.capturedLength() == 0) {
            continue;
        }
        column = match.capturedStart();
        // search for the line number of the match
        int i;
        startLine = -1;
        for (i = 1; i < m_lineStart.size(); i++) {
            if (m_lineStart[i] > column) {
                startLine = i - 1;
                break;
            }
        }
        if (startLine == -1) {
            break;
        }

        int startColumn = (column - m_lineStart[startLine]);
        int endLine = startLine + match.captured().count(u'\n');
        int lastNL = match.captured().lastIndexOf(u'\n');
        int endColumn = lastNL == -1 ? startColumn + match.captured().length() : match.captured().length() - lastNL - 1;

        int preContextStart = qMax(0, startColumn - MatchModel::PreContextLen);
        QString preContext = doc->line(startLine).mid(preContextStart, startColumn - preContextStart);
        QString postContext = doc->line(endLine).mid(endColumn, MatchModel::PostContextLen);

        matches.push_back(KateSearchMatch{.preMatchStr = preContext,
                                          .matchStr = match.captured(),
                                          .postMatchStr = postContext,
                                          .replaceText = QString(),
                                          .range = KTextEditor::Range{startLine, startColumn, endLine, endColumn},
                                          .checked = true,
                                          .matchesFilter = true});

        if (time.elapsed() > 100) {
            // qDebug() << "Search time exceeded" << time.elapsed() << line;
            resultLine = startLine;
            break;
        }
    }

    // Q_EMIT all matches batched
    Q_EMIT matchesFound(doc->url(), matches, doc);

    return resultLine;
}

#include "moc_SearchOpenFiles.cpp"
