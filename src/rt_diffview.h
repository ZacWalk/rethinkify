// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The diff view - the side-by-side view of a file against its baseline (view_diff.cpp), on libdesktop's UI_DIFF.

#ifndef RT_DIFFVIEW_H
#define RT_DIFFVIEW_H

#include "rt_base.h"

#include "libdesktop/ui.h"

#include <stdint.h>

// Binds the current Changes model (rt_changes_current) to control id of view.
void rt_diffview_sync(ui_view* view, uint32_t id);

// Handles UI_DIFF events (SELECT, OPEN, CONTEXT, VIEW). UI_DEFAULT when not for it.
uint32_t rt_diffview_event(ui_view* view, const ui_event* e, ui_reply* reply);

// Scrolls the diff to a 0-based line of the working text.
void rt_diffview_reveal(int32_t line);

// Frees the buffers and hunk arena held for UI_DIFF; called when the documents view closes.
void rt_diffview_free(void);

#endif
