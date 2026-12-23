/*
    SPDX-FileCopyrightText: 2026 Waqar Ahmed <waqar.17a@gmail.com>
    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#pragma once

#include "gitannotationmodel.h"

template<typename T>
class QList;

namespace KTextEditor
{
class View;
}

/**
 * Show the removed and added lines of @p changes in a popup below @p line of @p view.
 * The popup closes on Escape or a click outside it.
 */
void showGitChangePopup(KTextEditor::View *view, int line, const QList<GitAnnotationModel::Change> &changes);
