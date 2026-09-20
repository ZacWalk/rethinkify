// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The sidebar (sidebar_nav.h) as one view in the window's sidebar slot: its tabs - Review, Files and Search -
// over a switch of three pages. Files holds the workspace tree (rt_tree.c), Search the query box, the count line and
// the results (rt_searchview.c), Review the summary line and the queue (rt_queue.c). Each collection is a stock UI_TREE
// over records of one shape, rebound by the sync. The state keeps the tab shown,
// whether the Sidebar Overview is, and the category and day filters.

#ifndef RT_SIDEBAR_H
#define RT_SIDEBAR_H

#include "rt_base.h"

#include "rt_code.h"

#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stdint.h>

// The sidebar's tabs; each is also the page the switch shows.
typedef enum rt_sidebar_tab
{
	RT_TAB_FILES = 0,
	RT_TAB_SEARCH,
	RT_TAB_REVIEW,
} rt_sidebar_tab;

// The sidebar view's controls (ui_def.id).
typedef enum rt_side_id
{
	RT_SIDE_COLUMN = 1,
	RT_SIDE_TABS,
	RT_SIDE_TAB_REVIEW,
	RT_SIDE_TAB_FILES,
	RT_SIDE_TAB_SEARCH,
	RT_SIDE_PAGES,
	RT_SIDE_OVERVIEW,
	RT_SIDE_FILTER,
	RT_SIDE_FILTER_LABEL,
	RT_SIDE_FILTER_CLEAR,
	RT_SIDE_FILES = RT_SIDE_FILTER_CLEAR + 2,
	RT_SIDE_QUERY,
	RT_SIDE_SEARCH_COUNT,
	RT_SIDE_RESULTS,
	RT_SIDE_REVIEW_SUMMARY,
	RT_SIDE_REVIEW,
	RT_SIDE_FILES_SCROLL,
	RT_SIDE_RESULTS_SCROLL,
	RT_SIDE_REVIEW_SCROLL,
} rt_side_id;

enum
{
	RT_SIDE_RENAME = 256, // the rename's text in the tree, as C++'s edit takes it
	RT_SIDE_QUERY_TEXT = 512,
	RT_SIDE_LINE = 160,
};

// One record of the sidebar's trees: the workspace, the search results or the review queue.
typedef struct rt_side_record
{
	uint64_t key;
	dd_string title;
	dd_string badge; // the trailing marks: git's counts and letter, a hit count, the findings
	uint32_t depth;
	uint32_t icon;
	uint8_t state; // UI_ITEM_*: the control's, written again from the module's selection at each bind
	uint8_t has_children;
	uint8_t reserved[6];
} rt_side_record;

// The field tables over rt_side_record.
typedef enum rt_side_fields
{
	RT_SIDE_FIELDS_TREE,   // key, title, badge, icon, state, depth and has_children
	RT_SIDE_FIELDS_RENAME, // and the title renamed in place
} rt_side_fields;

// The sidebar view's block: ui_view first, then each control's state and buffers.
typedef struct rt_sidebar_view
{
	ui_view view;
	ui_box_state column;
	ui_tabs_state tabs;
	ui_switch_state pages;
	ui_scroll_state files_scroll;
	ui_canvas_state overview;
	ui_box_state filter_row;
	ui_label_state filter_label;
	char filter_text[RT_SIDE_LINE];
	ui_button_state filter_clear;
	ui_tree_state files;
	char rename_text[RT_SIDE_RENAME];
	ui_edit_state query;
	char query_text[RT_SIDE_QUERY_TEXT];
	char query_undo[RT_SIDE_QUERY_TEXT];
	ui_label_state search_count;
	char search_count_text[RT_SIDE_LINE];
	ui_scroll_state results_scroll;
	ui_tree_state results;
	ui_label_state review_summary;
	char review_summary_text[RT_SIDE_LINE];
	ui_scroll_state review_scroll;
	ui_tree_state review;
} rt_sidebar_view;

// The sidebar state (rt_app.sidebar).
typedef struct rt_sidebar_state
{
	rt_sidebar_view view;
	rt_sidebar_tab tab;
	bool overview; // View/SidebarOverview
	rt_code_category filter_category;
	int32_t filter_day;     // 0 for no day filter; a day as rt_code_unix_to_day counts them
	bool projects_expanded; // View/ProjectsExpanded
} rt_sidebar_state;

// The rows of the sidebar's right-click menus that are its own (rt_menu.c answers RT_SECTION_SIDE with them, as
// RT_MENU_CMD_SIDE rows whose item is the op). Each acts on the record the menu was opened for.
typedef enum rt_side_op
{
	RT_SIDE_OP_COLLAPSE_FOLDERS = 1, // the files: every folder closed
	RT_SIDE_OP_COPY,                 // a hit's location or a file's path, a group's or the queue's file's path
	RT_SIDE_OP_TOGGLE,               // a search group expanded or collapsed
	RT_SIDE_OP_OPEN,                 // a hit opened at its match; the queue's file in the editor
	RT_SIDE_OP_REVEAL,               // the record's file shown in the file manager
	RT_SIDE_OP_EXPAND_ALL,           // every search group expanded
	RT_SIDE_OP_COLLAPSE_ALL,         // every search group collapsed
	RT_SIDE_OP_REFRESH_SEARCH,       // the search run again
	RT_SIDE_OP_SHOW_CHANGES,         // the queue's file's changes
	RT_SIDE_OP_TOGGLE_REVIEWED,      // the queue's file marked reviewed, or not
} rt_side_op;

// Runs a row of the sidebar's right-click menu on record item of the list side (an rt_side_id).
void rt_sidebar_menu_run(rt_side_op op, uint32_t side, uint64_t item);

// The path of record item of the list side, for the menu's rows; empty when it has none. Valid until the list's next
// bind.
dd_string rt_sidebar_record_path(uint32_t side, uint64_t item);

// Sets the view's definition into its block; called once before the view is shown.
void rt_sidebar_init(void);
void rt_sidebar_free(void);

// The view's callback, which rt_ui_open shows in the sidebar slot.
uint32_t rt_sidebar_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

// Writes the block and rebinds the collections the invalid bits name (rt_flow.h's RT_INVALID_LISTS and
// RT_INVALID_REVIEW). Called by rt_ui_sync.
void rt_sidebar_sync(uint32_t bits);

// Binds count records to the collection id of the sidebar view with the fields named. DD_NOT_FOUND when the view is not
// shown.
// Copies rows and strings for the control to borrow. If requested, bound receives the mutable rows until the next bind.
dd_status rt_sidebar_bind(uint32_t id, const rt_side_record* records, uint32_t count, rt_side_fields fields,
                          rt_side_record** bound);

// The state byte of a record at a bind (UI_ITEM_*): selected, focused (the cursor) and open.
uint8_t rt_sidebar_item_state(bool selected, bool focused, bool open);

// Shows tab, and asks for a sync.
void rt_sidebar_select(rt_sidebar_tab tab);

// Shows or hides the Sidebar Overview (View/SidebarOverview).
void rt_sidebar_set_overview(bool on);

// Puts the sidebar back to its start: the Files tab, no overview, and no filter.
void rt_sidebar_reset(void);
// Clears the category and day filters, which belong to the workspace they were set in.
void rt_sidebar_clear_filter(void);

// The health band of a score: 0 healthy (9 and up), 1 moderate (7 to 9), 2 complex (4 to 7), 3 at risk (under 4), as C++
// sidebar_overview::health_band has them.
int rt_sidebar_health_band(float score);

// The colour of a health band (C++ band_color).
ui_color rt_sidebar_band_colour(int band);

#endif
