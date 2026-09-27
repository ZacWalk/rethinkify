// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The Files tab's folder tree (view_list_files.h) as the sidebar's stock UI_LIST (UI_LIST_TREE, RT_SIDE_FILES): its rows,
// and the file operations the tree offers. The rows are rebuilt by rt_tree_populate from the workspace's listing; the tree keeps the key of the row chosen,
// a hash of its path, which a rebuild keeps.

#ifndef RT_TREE_H
#define RT_TREE_H

#include "rt_base.h"

#include "rt_sidebar.h"

#include "libdesktop/sys/settings.h"
#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A row of the tree: its key (a hash of its path, which a rebuild keeps), the listing's record it shows, its depth, and its
// flags.
typedef struct rt_tree_row
{
	uint64_t key;
	uint32_t entry; // the index of the listing's record (rt_workspace_files_in)
	uint32_t depth;
	uint32_t flags;   // RT_TREE_ROW_*
	uint32_t project; // 0, or the project's index plus one
} rt_tree_row;

enum
{
	RT_TREE_ROW_FOLDER = 1u << 0,   // a folder
	RT_TREE_ROW_LAZY = 1u << 1,     // a folder whose entries the listing has not read yet
	RT_TREE_ROW_EXPANDED = 1u << 2, // a folder shown open, its entries below it
	RT_TREE_ROW_ROOT = 1u << 3,     // the workspace folder, not a listing entry
};

// The tree's state (rt_app.tree): the rows of the last populate and the records bound from them, the cursor, the folders
// shown open, and the delete question in progress.
typedef struct rt_tree_state
{
	rt_tree_row* rows; // in the build arena; rebuilt by rt_tree_populate
	size_t row_count;
	const dd_block* projects; // the detection whose project indices the rows name
	rt_side_record* records;  // the records of the last bind, one for each row, in the build arena; the control writes
							  // their state bytes, so the selection is read from them
	size_t record_count;
	uint64_t cursor;         // the key of the cursor's row; zero for none
	uint64_t collapsed_root; // a project at the workspace root starts open
	uint64_t reveal_key;     // a selection to reveal after binding its newly opened ancestors
	uint64_t* expanded;      // the keys of the folders shown open, in text
	size_t expanded_count;
	size_t expanded_cap;
	dd_arena text;  // what outlives a call: the open folders, the question's path
	dd_arena build; // the rows and their records, restored to build_mark by rt_tree_populate
	dd_arena_mark build_mark;
	dd_arena call; // what a call returns (rt_tree_target, the copy path), valid until the next call
	dd_arena_mark call_mark;
	bool ready;  // the arenas are set up
	bool asking; // the delete question is shown
	bool ask_folder;
	dd_string ask_rel; // its path, in text
} rt_tree_state;

// Rebuilds the rows from the workspace's folder listing (the files the index and the listing hold).
dd_status rt_tree_populate(void);
dd_status rt_tree_save_layout(sys_settings* ini);
dd_status rt_tree_restore_layout(const sys_settings* ini, dd_string root);

// A snapshot of the changed files below folder, including paths absent from the disk listing.
dd_status rt_tree_changes(dd_string folder, dd_arena* arena, ui_binding* out, bool* incomplete);

// The rows of the last populate, valid until the next one: the key, the path relative to the root ('/' between parts), the name,
// the depth, and whether a folder, lazy or open. The strings lie in the listing, valid while it is.
typedef struct rt_tree_row_view
{
	uint64_t key;
	dd_string path;
	dd_string name;
	uint32_t depth;
	bool folder;
	bool lazy;
	bool expanded;
} rt_tree_row_view;
size_t rt_tree_row_count(void);
bool rt_tree_row_at(size_t index, rt_tree_row_view* out);

// The current project on this row (not merely a project containing the row).
bool rt_tree_project_of(uint64_t key, size_t* index);

// Populates the rows and binds them to the sidebar's tree, each a record with its name, git's marks as its badge, its
// depth and whether it is a folder; the cursor's record is focused and selected, and an open folder expanded. The rows selected in
// the records bound last stay selected (rt_tree_keep_selection).
void rt_tree_bind(void);

// Marks the records of the rows selected in before as selected, matching by key: records[j] belongs to rows[j]. A rebuild gives
// each record its state from the cursor alone, so this puts back the selection the control holds, by key.
void rt_tree_keep_selection(const rt_side_record* before, size_t before_count, const rt_tree_row* rows,
                            size_t row_count, rt_side_record* records);

// The tree control's events, from rt_sidebar_fn: a selection opens the file it reaches; Enter or a double click opens the
// row (a folder opens or shuts, a file opens with the keyboard); a folder's chevron opens or shuts it, reading a lazy one;
// Copy copies the selected paths; the right button opens the Files menu. view may be null,
// as a test sends one. UI_DEFAULT for an event that is not the tree's.
uint32_t rt_tree_event(ui_view* view, const ui_event* e, ui_reply* reply);

// Closes every folder (the menu's Collapse Folders).
void rt_tree_collapse_all(void);

// The absolute path of the row with key, in the call arena; empty when no row has it. Valid until the next call.
dd_string rt_tree_path_of(uint64_t key);

// The row the tree's commands act on: the selected row, or the active file when none is selected. False when neither exists.
bool rt_tree_target(dd_string* path, bool* is_folder);

// The file or folder the file commands act on (C++ target_item): the Files row the keyboard holds while the list has it, else
// the active document when its path is saved. False when neither is. Copy Path, Relative Path and Reveal act on it.
bool rt_tree_command_target(dd_string* path, bool* is_folder);

// The file operations on the command target. Each answers DD_OK when it began. Delete asks first (rt_main_ask) and moves the
// row to the wastebasket on Yes; it acts on the Files cursor, which the list holds when it is asked.
dd_status rt_tree_delete_target(void);
dd_status rt_tree_reveal_target(void);
dd_status rt_tree_copy_target_path(bool relative);

// Show in Files: selects the row of path and reveals it, as C++'s show_folder_in_files does.
void rt_tree_select_path(dd_string path);

// Up: selects in Files the folder that holds the file or folder shown, as clicking it does; again, the folder above that.
// It can while there is one within the workspace.
bool rt_tree_can_parent(void);
void rt_tree_select_parent(void);

// Frees the tree's arenas at exit; the state is left as it was before the window started, and the next use makes them
// again.
void rt_tree_free(void);

#endif
