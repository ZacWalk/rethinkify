// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. Purpose: the Search tab (view_list_search.h) on the sidebar's Search page: the query box, the count line,
// and the hits of the newest answer as a tree grouped by file. A file's group stays collapsed across searches, kept by the
// file's path, as C++ keeps it.

#ifndef RT_SEARCHVIEW_H
#define RT_SEARCHVIEW_H

#include "rt_base.h"
#include "rt_search.h"

#include "libdesktop/ui.h"

#include <stdbool.h>

// Opens the Search tab, optionally sets mode + query and starts searching immediately, and focuses the query box when requested.
void rt_searchview_show(dd_string query, rt_search_mode mode, bool focus_query);

// Writes the query box (when the application set the query) and the count line into the sidebar's block, and binds the
// results (rt_sidebar_sync).
void rt_searchview_bind(void);

// The Search page's events: the query typed, a hit selected or opened, a group folded. UI_DEFAULT for others.
uint32_t rt_searchview_event(ui_view* view, const ui_event* e, ui_reply* reply);

// Every file's group expanded or collapsed (Expand All, Collapse All), and the search run again (Refresh Search).
void rt_searchview_expand_all(bool expanded);
void rt_searchview_refresh(void);

// Steps the Search tab's selection to the next result (forward) or the previous one, and opens it, as F3 and Shift+F3 do
// while the panel shows. False when there is no result to step to.
bool rt_searchview_step(bool forward);

// The file of the record with key - a file's group or one of its hits - as the answer names it; empty for none.
dd_string rt_searchview_path_of(uint64_t key);

// True when key is a file's group, and then whether the group shows its hits.
bool rt_searchview_is_group(uint64_t key);
bool rt_searchview_expanded(uint64_t key);

// Runs a row of the Search tab's right-click menu (rt_sidebar.h's rt_side_op) on the record with key (0: none).
void rt_searchview_menu_run(uint32_t op, uint64_t key);

#endif
