// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's state, and the codes its actions carry. There is one struct, rt_app, defined once in rt_app.c
// as a static object and never allocated; rt_state() returns it. Its members are the shared parts below and one member
// per module, added in the order of rethinkify-design.md, section 3.3, each defined in its module's header. Everything a
// user opens - a document, an index, a review, a history - is a block or an arena owned by one of these members, freed
// whole when it is replaced or closed.

#ifndef RT_APP_H
#define RT_APP_H

#include "rt_base.h"

#include "rt_doc.h"
#include "rt_job.h"
#include "rt_settings.h"

#include "rt_flow.h"
#include "rt_main.h"
#include "rt_mcp.h"
#include "rt_cmd.h"
#include "rt_address.h"
#include "rt_quick.h"
#include "rt_chrome.h"
#include "rt_docview.h"
#include "rt_find.h"
#include "rt_edit.h"
#include "rt_changes.h"
#include "rt_diff.h"
#include "rt_sidebar.h"
#include "rt_tree.h"
#include "rt_workspace.h"
#include "rt_git.h"
#include "rt_disk.h"
#include "rt_search.h"
#include "rt_updates.h"
#include "rt_reviewinputs.h"
#include "rt_projects.h"
#include "rt_cmake.h"
#include "rt_deps.h"
#include "rt_trends.h"
#include "rt_index.h"
#include "rt_rindex.h"
#include "rt_cparse.h"
#include "rt_refs.h"
#include "rt_resolve.h"
#include "rt_review.h"
#include "rt_explore.h"
#include "rt_explore_wire.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The window the program shows. It is the only window; a dialog is a root of its build, not a window.
#define RT_WINDOW_MAIN UINT64_C(1)

// The codes an action carries (ui_action.code). The application chooses them; each range belongs to one module, and a
// code is routed by its range in rt_main.c. A module's codes are its base plus an offset it names in its own header.
enum rt_action
{
	RT_ACT_NONE = 0,
	RT_ACT_SHELL = 1000,    // the shell: RT_ACT_SHELL_TIMER_* and RT_ACT_SHELL_JOB_DONE, below
	RT_ACT_CMD = 10000,     // a command: RT_ACT_CMD + its index in the command table (rt_cmd.h)
	RT_ACT_DOC = 20000,     // document views and edit operations (rt_docview.h, rt_edit.h)
	RT_ACT_DIFF = 30000,    // the side-by-side diff (rt_diffview.h)
	RT_ACT_LIST = 35000,    // the file tree, the search panel, the sidebar's tabs (rt_tree.h, rt_searchview.h)
	RT_ACT_REVIEW = 40000,  // the Review queue, notes and the checkpoint (rt_queue.h, rt_review.h)
	RT_ACT_EXPLORE = 45000, // Explore and its lenses (rt_explore_view.h)
	RT_ACT_DIALOG = 50000,  // answers of questions and file dialogs (rt_dialog.h)
	RT_ACT_ADDRESS = 55000, // the address box and quick open (rt_address.h, rt_quick.h)
	RT_ACT_CHROME = 60000,  // the title bar, status bar, breadcrumbs and caption (rt_chrome.h)
	RT_ACT_MENU = 65000,    // menus, right-click menus and popups (rt_menu.h)
	RT_ACT_LIMIT = 70000,
};

// The shell's own actions. Timers post the first three when they fire; a job's worker posts JOB_DONE with its kind as
// the value; the folder watch posts DISK_CHANGED.
enum rt_shell_action
{
	RT_ACT_SHELL_TIMER_SEARCH = RT_ACT_SHELL + 1,
	RT_ACT_SHELL_TIMER_DISK = RT_ACT_SHELL + 2,
	RT_ACT_SHELL_TIMER_REVIEW = RT_ACT_SHELL + 3,
	RT_ACT_SHELL_JOB_DONE = RT_ACT_SHELL + 4,
	RT_ACT_SHELL_DISK_CHANGED = RT_ACT_SHELL + 5,
};

// The documents open now, by slot. A slot is taken by rt_docs_add and given up by rt_docs_remove or by the eviction
// rt_docs_add answers. UI thread only.
typedef struct rt_docs
{
	rt_doc* slot[RT_RESIDENT_DOCUMENTS];
	uint64_t last_use[RT_RESIDENT_DOCUMENTS]; // the clock value of each slot's last use: the least is closed first
	size_t count;
	size_t active;  // the index of the active document in slot; RT_RESIDENT_DOCUMENTS when none is open
	uint64_t clock; // bumped for every use of a document
} rt_docs;

// Adds doc as the active document. A full set evicts the least recently used document that is not active and not modified
// (a modified one only when no other can go), which is returned for the caller to close (rt_doc_free); otherwise the
// result is null. A document already open is made active and nothing is added.
rt_doc* rt_docs_add(rt_docs* docs, rt_doc* doc);
// Makes an open document the active one and the most recently used. False when doc is not open.
bool rt_docs_use(rt_docs* docs, rt_doc* doc);
// Takes an open document out of the set without freeing it. The caller frees it. Null when doc is not open.
rt_doc* rt_docs_remove(rt_docs* docs, rt_doc* doc);
// The open document whose path is path (compared by rt_path_compare), or null.
rt_doc* rt_docs_find(const rt_docs* docs, dd_string path);
rt_doc* rt_docs_active(const rt_docs* docs);

typedef struct rt_app
{
	rt_settings settings;
	rt_session session;
	rt_docs docs;
	rt_jobs jobs;
	// The store rethinkify.ini is read from and written to: the platform's (pf_settings), set at start. Null until then.
	sys_settings* ini;
	// Module state follows: one member per module, in the order of rethinkify-design.md, section 3.3.
	rt_flow_state flow;
	rt_shell_state shell;
	rt_mcp_state agent;
	rt_cmd_state cmd;
	rt_address_state address;
	rt_quick_state quick;
	rt_chrome_state chrome;
	rt_docview_state docview;
	rt_find_state find;
	rt_edit_state edit;
	rt_changes_state changes;
	rt_diff_state diff;
	rt_sidebar_state sidebar;
	rt_tree_state tree;
	rt_workspace_state workspace;
	rt_git_state history;
	rt_disk_state disk;
	rt_search_state search;
	rt_updates_state updates;
	rt_reviewinputs_state reviewinputs;
	rt_projects_state projects;
	rt_cmake_state cmake;
	rt_deps_state deps;
	rt_trends_state trends;
	rt_index_state index;
	rt_rindex_state rindex;
	rt_cparse_state symbols;
	rt_refs_state refs;
	rt_resolve_state resolve;
	rt_review_state review;
	rt_notes_state notes;
	rt_checkpoint_state checkpoint;
	rt_explore_state explore;
	rt_explore_wire_state explore_wire;

} rt_app;

// The one application state. It is a static object in rt_app.c; the call returns its address and allocates nothing.
rt_app* rt_state(void);

#endif
