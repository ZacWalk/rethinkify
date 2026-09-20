// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP2. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.3). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: what the user opens and where they have been. Documents are opened, activated, closed, saved and reloaded here
// (the least recently used clean one is closed when the set is full, rt_docs_add). It keeps Back and Forward, the workspace
// folder, the view mode, the focus and the zoom, the save question that a close or an open of another folder may raise, and
// asks for a build when they change. The paths it keeps are views into flow.text, an arena it compacts itself.

#ifndef RT_FLOW_H
#define RT_FLOW_H

#include "rt_base.h"

#include "rt_doc.h"
#include "rt_job.h"
#include "rt_ui.h"

#include "libdesktop/platform/data.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the content pane shows (app.h's view_content).
typedef enum rt_view_content
{
	RT_VIEW_NONE = 0,
	RT_VIEW_EDIT_TEXT,
	RT_VIEW_MARKDOWN,
	RT_VIEW_HEX,
	RT_VIEW_CSV,
} rt_view_content;

// The content beside the files, or the search results (app.h's view_mode is content x {files, search}).
typedef struct rt_view_mode
{
	rt_view_content content;
	bool search;
} rt_view_mode;

// Where the keyboard is (app.h's view_focus).
typedef enum rt_view_focus
{
	RT_FOCUS_TEXT = 0,
	RT_FOCUS_LIST,
	RT_FOCUS_ADDRESS,
	RT_FOCUS_DIFF,
	RT_FOCUS_EXPLORE,
} rt_view_focus;

// Which pane the zoom keys change (app.h's zoom_target).
typedef enum rt_zoom_target
{
	RT_ZOOM_TEXT = 0,
	RT_ZOOM_LIST,
} rt_zoom_target;

// One Back or Forward entry (app.h's visited_location): where the user was and what they had on screen. Strings live in
// flow.text, valid until the flow compacts it.
typedef struct rt_visited
{
	dd_string path;
	int32_t line;   // 0-based; -1 for none
	int32_t column; // 0-based; -1 for none
	bool changes;
	bool folder;
	int32_t panel;   // the sidebar tab, as rt_sidebar_tab
	int32_t finding; // the finding chosen; -1 for none
	bool explore;
	uint8_t lens;      // rt_explore_lens
	uint8_t color;     // rt_explore_color
	uint8_t dep_scope; // rt_explore_dep_scope
	bool changes_as_map;
	dd_string focus_file;  // the Dependencies pivot's file; empty for none
	dd_string zoom_folder; // the Map's folder, relative to the workspace; empty for the root
} rt_visited;

// What a repaint request names: the parts whose state changed since the last build. The build reads them; a build changes
// nothing, so these only say that one is due.
enum
{
	RT_INVALID_TITLE = 1u << 0,
	RT_INVALID_DOCUMENT = 1u << 1,
	RT_INVALID_STATUS = 1u << 2,
	RT_INVALID_LISTS = 1u << 3,
	RT_INVALID_REVIEW = 1u << 4,
	RT_INVALID_EXPLORE = 1u << 5,
	RT_INVALID_ALL = RT_INVALID_TITLE | RT_INVALID_DOCUMENT | RT_INVALID_STATUS | RT_INVALID_LISTS | RT_INVALID_REVIEW |
	                 RT_INVALID_EXPLORE,
};

// What the save question continues with once it is answered (C++ prompt_save_all_modified's callers).
typedef enum rt_after
{
	RT_AFTER_NONE = 0,
	RT_AFTER_CLOSE,       // the window closes
	RT_AFTER_OPEN_FOLDER, // the folder rt_flow_pending_folder names is opened
} rt_after;

// The flow's state (rt_app.flow).
typedef struct rt_flow_state
{
	dd_arena text; // the paths the flow keeps: history, the pending folder, the load and a question; compacted
	rt_visited history[RT_HISTORY_ENTRIES];
	size_t history_count;
	size_t history_at;        // Back entries are history[0 .. history_at); Forward follows, nearest first
	dd_string root;           // the workspace folder, a view into root_text; empty when none
	dd_arena root_text;       // the folder's copy: rt_flow_root's view lasts until the folder changes
	dd_string load_path;      // the path of the newest RT_JOB_LOAD request
	rt_doc* load_doc;         // the open document a reload refills; null for an open
	dd_string pending_folder; // the folder an open waits for the save question to answer
	dd_string changes_folder; // the Navigate folder list, in text; empty while viewing a file
	rt_after pending;         // the continuation of the save question; RT_AFTER_NONE when none is asked
	rt_doc* question_doc;     // the document an overwrite or a discard question is about; null when none is asked
	dd_string question_path;  // the path an overwrite question saves to, in text
	uint64_t question_fingerprint;
	rt_doc* save_as_doc;
	rt_view_mode mode;
	rt_view_focus focus;
	rt_view_focus last_focus;
	rt_zoom_target zoom;
	uint32_t invalid; // the RT_INVALID_* bits set since the last build
	bool navigating;  // Navigate (on) or Edit (off), as C++'s _navigating: the views read it
	bool full_screen;
	bool started;
	dd_arena scratch; // RT_JOB_LOAD's scratch: used by the strand alone, restored after each read
	// The RT_JOB_LOAD requests in flight, in the slot of their generation: each holds its request block until its result is
	// handled, and the job's own reference is released by the take.
	rt_input loads[RT_JOB_QUEUE_MAX];
	bool obsolete[RT_JOB_QUEUE_MAX]; // a save, close or newer disk check superseded this read
	uint32_t verifying;              // the one manual refresh read in flight; zero for none
} rt_flow_state;

// Startup opens an explicit folder as the workspace, or an explicit file within the session's containing workspace,
// its containing Git repository, or its parent. With no argument, use the saved folder or current directory. An agent
// never resumes the saved document.
dd_status rt_flow_start(dd_string argument, bool agent);

// Opens path as the active document at a 0-based line and column (-1 for none), recording the visit in the history. A
// document already open is made active; another is read by a RT_JOB_LOAD job and made active when the job's result arrives.
dd_status rt_flow_open_path(dd_string path, int32_t line, int32_t column);
void rt_flow_show_folder(dd_string path);

// Opens folder as the workspace (Open Folder): the open documents are asked about first when any is modified. The folder's
// last document is then opened, as C++ does.
dd_status rt_flow_open_folder(dd_string folder);

// Makes folder the workspace root, as C++'s set_root: the history and the review's state reset when the folder changes.
dd_status rt_flow_set_root(dd_string folder);

// The workspace folder, or empty when none is open. A view, valid until the folder changes.
dd_string rt_flow_root(void);

// Makes the document in slot the active one, and the most recently used.
void rt_flow_activate(size_t slot);

// Closes the document in slot and frees it. A modified document is the save question's to answer first.
dd_status rt_flow_close(size_t slot);

// Saves the active document to path, or to its own path when path is empty (Save and Save As).
dd_status rt_flow_save_active(dd_string path);

// Whether a save of the active document to path would be refused, checked before an edit: DD_OK when the save may be made, or
// the status that refuses it (see rt_flow.c). Nothing is written and nothing changes.
dd_status rt_flow_save_preflight(dd_string path);

// Saves every modified open document to its own path. DD_OK, or DD_IO with the message bar naming the failure.
dd_status rt_flow_save_all(void);

// True when an open document has changes not saved.
bool rt_flow_any_modified(void);

// Rereads the document in slot from disk, through a RT_JOB_LOAD job; a modified document is the reload's to discard.
dd_status rt_flow_reload(size_t slot);

// Asks the save question before continuing with after, when a document is modified. True when the question is asked (the
// caller stops, and rt_flow_answer_save continues); false when nothing is modified and the caller goes on at once.
bool rt_flow_request_save(rt_after after);

// The continuation the save question waits on, and the folder an open of RT_AFTER_OPEN_FOLDER names.
rt_after rt_flow_pending(void);
dd_string rt_flow_pending_folder(void);

// The save question's answer: RT_ANSWER_YES saves all, RT_ANSWER_NO discards them, anything else keeps them. Then it runs
// the continuation the question asked, or drops it when the answer keeps the documents.
void rt_flow_answer_save(rt_answer answer);

// Runs a continuation: RT_AFTER_CLOSE leaves full screen and closes the window, RT_AFTER_OPEN_FOLDER opens the pending folder.
void rt_flow_run_after(rt_after after);

// Navigate (on) or Edit (off) mode, as C++'s set_navigating: the document views read the flow's navigating state.
void rt_flow_set_navigating(bool on);

// Shows About as a read-only Markdown document with no file on disk.
dd_status rt_flow_show_generated(dd_string content);

// Records the current place as a Back and Forward entry, unless a Back or Forward is running.
void rt_flow_record(void);

// Moves one entry back or forward; false when there is none.
bool rt_flow_back(void);
bool rt_flow_forward(void);
bool rt_flow_can_back(void);
bool rt_flow_can_forward(void);

// Notes that the parts in bits changed and asks the UI for a sync (rt_ui_request_sync). The title is set at once.
void rt_flow_invalidate(uint32_t bits);

// Sets the status bar's message (C++ set_message) through the chrome: the text is copied.
void rt_flow_message(dd_string text);

// Sets the window title from the active document and the workspace folder, as C++'s update_title does.
void rt_flow_update_title(void);

// RT_JOB_LOAD: a document read has arrived. Takes the result, or frees it when it is no longer the newest request.
void rt_flow_job_done(rt_ticket ticket, const dd_block* result);

// Frees the flow's memory at exit, after the jobs have stopped: the requests it still holds, its paths and its scratch. No
// path, history or load is left; the documents themselves are the shell's to free.
void rt_flow_free(void);

// A file dialog answered (RT_POST_OPEN_FILE, _OPEN_FOLDER, _SAVE_AS): opens or saves the path chosen.
void rt_flow_dialog_done(rt_post token, const pf_paths_block* block);

// Opens path and selects the range of length bytes that starts at a 0-based line and column, as C++'s open_location does
// with a length. -1 for line or column names none; a length of 0 selects nothing.
dd_status rt_flow_open_range(dd_string path, int32_t line, int32_t column, int32_t length);

// The File menu's commands. New makes an untitled document; the dialogs answer as RT_POST_*; a folder is opened after
// the save question is answered when documents are modified.
dd_status rt_flow_new_document(void);
void rt_flow_show_open_file(void);
void rt_flow_show_open_folder(void);
void rt_flow_show_save_as(void);

// Rereads the active document from disk; a modified one is asked about first (C++ reload_from_disk).
dd_status rt_flow_reload_active(void);

// The search panel: on shows the Search tab and its results, off the Files tab (C++ set_mode with_search).
void rt_flow_set_search(bool on);

// The window's full screen state, kept in flow.full_screen and applied to the window (C++ set_full_screen).
void rt_flow_set_full_screen(bool full);

// The keyboard goes to focus; a list or the text when the address box closes (C++ set_focus).
void rt_flow_set_focus(rt_view_focus focus);

// Refreshes the working tree, open documents, indexes and search, regardless of keyboard focus.
void rt_flow_refresh_focused(void);

// Zoom of the text or list pane, in steps of RT_FONT_STEP points (C++ on_zoom and zoom_percent). The percent is the size
// as a percent of its default. A zoom that cannot move by delta_steps is refused by rt_flow_zoom_can.
int32_t rt_flow_zoom_percent(rt_zoom_target target);
void rt_flow_zoom_step(rt_zoom_target target, int32_t delta_steps);
bool rt_flow_zoom_can(rt_zoom_target target, int32_t delta_steps);
void rt_flow_zoom_reset(rt_zoom_target target);

#endif
