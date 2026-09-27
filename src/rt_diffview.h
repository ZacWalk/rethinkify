// This file is part of Rethinkify, a fast, simple code browser.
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

// The next sync scrolls to the cursor's row, though the cursor was there already or the file's changes were only read again.
void rt_diffview_reveal_change(void);

// Round the model of one file being replaced by a newer one: keep before it goes, restore once the new rows are in place.
// The cursor's line, the current change and what is scrolled into view stay as they were.
void rt_diffview_keep(void);
void rt_diffview_restore(void);

// The 0-based line of the working text at the diff's cursor, or -1 when the cursor is on no row.
int32_t rt_diffview_line(void);

// The 0-based line of the working text a shown row stands for: a removed row stands for the line after it, or the last
// line. -1 when there is no working text.
int32_t rt_diffview_line_at(const ui_diff_state* st, size_t row);

// The line the view shows of the file with this path key: the cursor's while it is in view, else the first one. -1 when
// the view holds no changes of that file.
int32_t rt_diffview_shown_line(uint64_t key);

// Frees the buffers and hunk arena held for UI_DIFF; called when the documents view closes.
void rt_diffview_free(void);

#endif
