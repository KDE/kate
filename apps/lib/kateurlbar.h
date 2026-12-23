/*
    SPDX-FileCopyrightText: 2022 Waqar Ahmed <waqar.17a@gmail.com>
    SPDX-License-Identifier: LGPL-2.0-or-later
*/
#pragma once

#include <QPointer>
#include <QWidget>

class KateViewManager;
class KateViewSpace;
class QIcon;
class QObject;
class QStackedWidget;
class QUrl;
namespace KTextEditor
{
class Document;
class View;
}

class KateUrlBar : public QWidget
{
    Q_OBJECT
public:
    explicit KateUrlBar(KateViewSpace *parent = nullptr);
    void open();

    class KateViewManager *viewManager();
    class KateViewSpace *viewSpace();
    QIcon separator();

    void updateForDocument(KTextEditor::Document *doc);

private:
    void setupLayout();

    bool onViewChanged(KTextEditor::View *v); // returns true if setVisible and maybeHiddenChanged were called inside this function
    class QStackedWidget *const m_stack;
    class UrlbarContainer *const m_urlBarView;
    class QLabel *const m_untitledDocLabel;
    class KateViewSpace *m_parentViewSpace;

    // document for which the url bar is currently active
    // might be nullptr
    QPointer<KTextEditor::Document> m_currentDoc;

Q_SIGNALS:
    void openUrlRequested(const QUrl &url, Qt::KeyboardModifiers);
    void maybeHiddenChanged(); // "maybe" means it might be called even when isHidden() didn't change
};
