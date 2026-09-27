// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the window, on libdesktop's views. The main window has four slots - the title bar above, the status bar below,
// the sidebar at the left with its splitter, and the documents in what is left - and each shows one view, a constant
// definition and a block of rt_app's. What a module changes it marks with rt_flow_invalidate; the mark posts RT_POST_SYNC
// once, and the sync writes each marked view's block, rebinds its collections and refreshes the commands' states. A worker
// reaches the window through rt_ui_post; the shell's timers are the documents view's. Every view hands a command, a menu's
// dynamic rows, a disabled command's reason and the close question to rt_ui_common.

#ifndef RT_UI_H
#define RT_UI_H

#include "rt_base.h"

#include "libdesktop/platform.h"
#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stdint.h>

// The main window's slots.
typedef enum rt_slot
{
	RT_SLOT_TITLE = 1,
	RT_SLOT_STATUS,
	RT_SLOT_SIDEBAR,
	RT_SLOT_DOCS,
	RT_SLOT_COMMITS,
	RT_SLOT_FILES,
	RT_SLOT_PATCH,
} rt_slot;

// What a post to the documents view says (UI_EV_POSTED's token). The file dialogs answer with their own tokens.
typedef enum rt_post
{
	RT_POST_SYNC = 1,     // the views' blocks are out of date: rt_ui_sync
	RT_POST_JOB_DONE,     // a job delivered: the payload is its rt_job_kind, as an int64_t
	RT_POST_OPEN_FILE,    // the Open File dialog's answer
	RT_POST_OPEN_FOLDER,  // the Open Folder dialog's answer
	RT_POST_SAVE_AS,      // the Save As dialog's answer
	RT_POST_LIST_ADDRESS, // the address box's list is to open: rt_address_list, sent to the status bar
} rt_post;

// A question's answer (rt_main_ask): the button pressed, or what a close from outside means for its style.
typedef enum rt_answer
{
	RT_ANSWER_OK = 1,
	RT_ANSWER_CANCEL,
	RT_ANSWER_YES,
	RT_ANSWER_NO,
} rt_answer;

// The buttons a question shows. A close from outside answers OK, No, Cancel and No (Later) for each.
typedef enum rt_ask
{
	RT_ASK_OK = 0,
	RT_ASK_YES_NO,
	RT_ASK_YES_NO_CANCEL,
	RT_ASK_DOWNLOAD_LATER, // Download answers Yes, Later answers No
} rt_ask;

typedef void (*rt_answer_fn)(void* ctx, rt_answer answer);

// The sidebar's width at the start, its least and its most, in dips.
enum
{
	RT_SIDEBAR_WIDTH = 300,
	RT_SIDEBAR_MIN = 160,
	RT_SIDEBAR_MAX = 900,
};

// The application's tables (pf_config.ui): the commands and their states, the menus. Filled at the first call; static
// data for the run.
const ui_app_def* rt_ui_app(void);

// The views, which live in rt_app's members for the run. Each is shown once the window is open.
ui_view* rt_ui_title_view(void);
ui_view* rt_ui_status_view(void);
ui_view* rt_ui_sidebar_view(void);
ui_view* rt_ui_docs_view(void);

// The main window's ui, or null when it is not open.
ui_window* rt_ui_window(void);

// Opens the main window - drawn caption, drops accepted; offscreen for an agent's unseen session - at placement (null
// for the platform's), and shows the four views in their slots.
dd_status rt_ui_open(bool offscreen, const pf_placement* placement);

// Writes the blocks of the views the invalid bits name (rt_flow.h's RT_INVALID_*), rebinds their collections and the
// document, refreshes the commands' states and clears the bits. The UI thread; nothing when the window is not open.
void rt_ui_sync(void);

// Marks that a sync is due, posting RT_POST_SYNC once until it runs. The UI thread.
void rt_ui_request_sync(void);

// Posts token with value (a job's kind) to the documents view. Any thread. DD_NOT_FOUND when the window is not open.
dd_status rt_ui_post(uint64_t token, int64_t value);

// Starts the shell's timer (rt_app.h's RT_ACT_SHELL_TIMER_*) every interval_ms on the documents view; 0 stops it.
dd_status rt_ui_timer(uint32_t timer, uint32_t interval_ms);

// The same timer, kept in step with the flag armed that the caller holds for it: rt_ui_timer_arm starts it every tick_ms
// unless armed is already set, and sets armed when it starts; rt_ui_timer_disarm stops it when armed is set, and clears
// armed. A caller that arms on one event and disarms on another keeps no branch of its own for either.
void rt_ui_timer_arm(bool* armed, uint32_t timer, uint32_t tick_ms);
void rt_ui_timer_disarm(bool* armed, uint32_t timer);

// What every view does with what is not its own: a command (rt_cmd_run_id, then the menus' own rows), a menu's dynamic
// rows (rt_menu_answer), why a command is disabled, the close question, a post and a timer. UI_DEFAULT when e is none of
// these.
uint32_t rt_ui_common(ui_view* view, const ui_event* e, ui_reply* reply);

// The sidebar's width, as a share of the window's (the C++ panel ratio), and setting it.
double rt_ui_sidebar_ratio(void);
void rt_ui_set_sidebar_ratio(double ratio);

// Marks a modal question as open or closed: the agent's input waits while one is (rt_mcp.c).
void rt_ui_set_modal(bool open);
bool rt_ui_modal(void);

#endif
