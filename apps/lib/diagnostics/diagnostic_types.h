/*
    SPDX-FileCopyrightText: 2019 Mark Nauwelaerts <mark.nauwelaerts@gmail.com>
    SPDX-License-Identifier: MIT
*/
#pragma once

#include <KTextEditor/Range>

#include <QVariantMap>

#include "ktexteditor_utils.h"

enum class DiagnosticSeverity {
    Unknown = 0,
    Error = 1,
    Warning = 2,
    Information = 3,
    Hint = 4,
};

struct SourceLocation {
    QUrl uri;
    KTextEditor::Range range;
};

struct DiagnosticRelatedInformation {
    // empty url / invalid range when absent
    SourceLocation location;
    QString message;
};

struct Diagnostic {
    KTextEditor::Range range;
    DiagnosticSeverity severity;
    QString code;
    QString source;
    QString message;
    QList<DiagnosticRelatedInformation> relatedInformation;

    // it can be used to associate diagnostics to specific tools
    QVariantMap metadata;
};

class FileDiagnostics
{
public:
    /**
     * Default constructed empty diagnostics.
     */
    FileDiagnostics() = default;

    /**
     * Construct file diagnostics for given uri & list of diagnostics
     * @param uri uri for the diagnostics, will be normalized
     * @param diagnostics list of diagnostics for the passed uri
     * @param batch batch for this diagnostics, if any
     */
    FileDiagnostics(const QUrl &uri, const QList<Diagnostic> &diagnostics, int batch = 0)
        : m_uri(Utils::normalizeUrl(uri))
        , m_diagnostics(diagnostics)
        , m_batch(batch)
    {
    }

    constexpr const QUrl &uri() const
    {
        return m_uri;
    }

    constexpr const QList<Diagnostic> &diagnostics() const
    {
        return m_diagnostics;
    }

    constexpr int batch() const
    {
        return m_batch;
    }

    constexpr void setBatch(int batch)
    {
        m_batch = batch;
    }

private:
    /**
     * uri, is normalized
     */
    QUrl m_uri;

    /**
     * list of diagnostics
     */
    QList<Diagnostic> m_diagnostics;

    /**
     * If a provider generates diagnostics in batches, this field will store the order of delivery
     */
    int m_batch = 0;
};

struct DiagnosticFix {
    QString fixTitle;
    std::function<void()> fixCallback;
};
