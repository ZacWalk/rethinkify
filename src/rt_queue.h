// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. Purpose: the Review queue (view_list_changes.h) on the sidebar's Review page: the files to review
// and the reviewed ones, as a tree of two groups over rt_review's entries, under the review's summary line. The
// queue keeps which groups are folded, the cursor and the anchor, and the arena its records lie in.

#ifndef RT_QUEUE_H
#define RT_QUEUE_H

#include "rt_base.h"

#include "libdesktop/ui.h"

#include <stdbool.h>

// Writes the summary line into the sidebar's block and binds the queue's records (rt_sidebar_sync).
void rt_queue_bind(void);

// The queue's events: a row selected, opened, a group folded or unfolded. UI_DEFAULT for what is not the queue's.
uint32_t rt_queue_event(ui_view* view, const ui_event* e, ui_reply* reply);

// Shows the Review queue in the sidebar, or hides it when it is shown (C++'s toggle_changes_panel).
void rt_queue_toggle(void);

// The absolute path of the file with key in the queue; empty for a group's header or a key the queue no longer holds.
dd_string rt_queue_path_of(uint64_t key);

// Runs a row of the queue's right-click menu (rt_sidebar.h's rt_side_op) on the file with key.
void rt_queue_menu_run(uint32_t op, uint64_t key);

// True when the Review queue is shown.
bool rt_queue_shown(void);

// Frees the queue's scratch at exit; the next use makes it again.
void rt_queue_free(void);

// The review's steps, which move what the window shows. Each acts on the file Changes shows against HEAD or the
// checkpoint, else the queue's cursor while the queue is shown, else the document, and selects the row of the file it
// goes to.

// True when Mark Reviewed and Next has a file to mark: one of those is an entry of the review.
bool rt_queue_has_target(void);

// Marks that file reviewed and goes to the first file the queue holds that is not reviewed, in the editor unless Changes
// shows against HEAD or the checkpoint; when none is left, closes Changes and says that is everything. False when there
// is no file to mark, or the mark is refused (which it says).
bool rt_queue_mark_reviewed_next(void);

// Goes to the next (forward) or previous change: in the file shown, and past its last or first one in the next or previous
// changed file, wrapping round the queue. From the source of a changed file, to the change nearest the line being read. The
// change is scrolled to and has the keyboard. False when nothing changed, which it says.
bool rt_queue_step_change(bool forward);

// Goes to the next (forward) or previous changed file in the queue's order, wrapping, and shows its changes (the editor
// when they cannot be shown), at the first one. From the first or the last when the file shown is not an entry. False when nothing changed,
// which it says.
bool rt_queue_step_changed_file(bool forward);

// Where the file shown is among the changed files, in the order rt_queue_step_changed_file goes: *at is its place from 1,
// or 0 when it has not changed, and *count how many have.
void rt_queue_changed_position(size_t* at, size_t* count);

#endif
