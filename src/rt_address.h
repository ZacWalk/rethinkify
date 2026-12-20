// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.2), with the modes the
// C++ address box has beyond its prefixes - the breadcrumbs' folder pick, Open Recent and the text entries of a note and of
// a run command - fixed here.

// Purpose: the address box - the completion box in the title bar, its prefix router and the recent entries. The prefix is
// the first character typed: > commands, : a line, @ a symbol in the file, # a workspace symbol, / text in the document,
// % text in the files, ? help, and no prefix for files (rd-app-cmds.md section 6). The answers come from quick open.

#ifndef RT_ADDRESS_H
#define RT_ADDRESS_H

#include "rt_base.h"

#include "rt_job.h"

#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the typed text is asked of.
typedef enum rt_address_prefix
{
	RT_PREFIX_FILE = 0,         // no prefix: files
	RT_PREFIX_COMMAND,          // >
	RT_PREFIX_LINE,             // :
	RT_PREFIX_SYMBOL,           // @
	RT_PREFIX_WORKSPACE_SYMBOL, // #
	RT_PREFIX_DOCUMENT_TEXT,    // /
	RT_PREFIX_TEXT,             // %
	RT_PREFIX_HELP,             // ?
	// The modes that are not typed prefixes: a breadcrumb's folder, Open Recent, and text an action takes on Return. A mode
	// is the whole provider of its session, so the text is not routed by a prefix.
	RT_PREFIX_FOLDER_PICK,
	RT_PREFIX_RECENT_FOLDERS,
	RT_PREFIX_ENTRY,
} rt_address_prefix;

// The text entries Return hands on (the note for the agent, a project's run command). Each keeps what it was opened for.
typedef enum rt_address_entry
{
	RT_ENTRY_NONE = 0,
	RT_ENTRY_NOTE,        // Add Note: the note is for entry_path at entry_line (0-based)
	RT_ENTRY_RUN_COMMAND, // Edit Run Command: the run command of the project at entry_project (rt_projects.h)
} rt_address_entry;

// The address box's state (rt_app.address): what is typed, which query is awaited, and what a mode is for. The strings lie
// in query, made on first use: the folder and the entry's path sit before base, and the typed text after it, so each change
// restores to base.
typedef struct rt_address_state
{
	rt_address_prefix
		prefix; // the provider of the session: a typed prefix routes each query, a mode is the whole of it
	bool open;
	dd_arena query;
	dd_arena_mark base;
	dd_string text;        // what the box shows, prefix included
	dd_string folder;      // the folder a folder pick lists
	dd_string subject;     // the note's file, or the run command's project name
	dd_string command;     // the project's run command as the project has it, or empty
	dd_string placeholder; // the cue of a mode
	dd_string describe;    // what a text entry says it is for
	int32_t entry_line;    // the note's line, 0-based
	size_t entry_project;  // the run command's project
	rt_address_entry entry;
	uint32_t query_number; // the newest query sent: its answer is the one the box shows
	uint64_t version;      // bumped when the app sets the box's text, so the box takes it
	uint64_t begin;        // bumped when a session begins, so the box takes the keyboard
	uint32_t return_focus; // the focus rt_view_focus the keyboard returns to when the box closes
} rt_address_state;

// The prefix the text begins with, and the text after it (rest). Pure: no state is read.
rt_address_prefix rt_address_prefix_of(dd_string text, dd_string* rest);

// Opens the box with the prefix, as a menu item or a key would (Ctrl+P, Ctrl+Shift+P, Ctrl+G, Ctrl+Shift+O, Ctrl+T).
void rt_address_open(rt_address_prefix prefix);

// Opens the box on a breadcrumb's folder: its entries, typed text filtering them (C++ folder_pick).
void rt_address_open_folder(dd_string folder);

// Opens the box on Open Recent's folders (C++ recent_folders).
void rt_address_open_recent(void);

// Opens the box on the document's text, as Find does: "/" and the selection when it is one line, else what was looked for.
void rt_address_open_find(void);

// Opens the box as a text entry: Return hands the text to the entry. A note is for subject (its file) at line (0-based);
// a run command is for the project named subject, at index project, whose run command is command. initial is the text
// the box starts with.
dd_status rt_address_open_entry(rt_address_entry entry, dd_string subject, dd_string command, int32_t line,
                                size_t project, dd_string initial);

// quick open has an answer for query_number; the box shows it when it is the newest query.
void rt_address_answer(uint32_t query_number);

// Closes the box, and the keyboard goes back to where it was when the box opened.
void rt_address_close(void);

// Frees the box's strings at exit; the next session makes them again.
void rt_address_free(void);

// What the title bar's address box and its breadcrumbs' typed path hear (rt_chrome.c): each change is a query, the
// completions are quick open's rows, Return chooses the row the text names (or the first), and Escape closes the box.
// UI_DEFAULT for an event that is not theirs.
uint32_t rt_address_event(ui_view* view, const ui_event* e, ui_reply* reply);

#endif
