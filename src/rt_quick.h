// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1), with the answer's
// shape fixed here: the rows are records of a packed block whose text is held by refs, so an answer is one block and a row
// is read through rt_quick_text.

// Purpose: quick open's providers and their ranking - files, commands, lines, symbols, workspace symbols, text, folders and
// repositories - over the file catalog. A query is answered on the UI thread from the state it reads: the catalog, the
// recent lists, the menu's commands, the active document's text and the index. Its answer is one packed block that the
// address box reads by row. (Design §2.8 names RT_JOB_QUICK for this; the answer is computed synchronously until a snapshot
// of these inputs is cheaper than the ranking, see the report.)

#ifndef RT_QUICK_H
#define RT_QUICK_H

#include "rt_base.h"

#include "rt_address.h"
#include "rt_job.h"

#include "libdesktop/base.h"
#include "libdesktop/text/fuzzy.h"
#include "libdesktop/text/buffer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The codes of quick open are RT_QUICK_ACT_BASE + offset, in the RT_ACT_ADDRESS range after the box (rt_address.h).
enum
{
	RT_QUICK_ACT_BASE = 56000,
	// The rows one answer may hold (the C++ '/' list is its largest, at 1000 matches and a plus sign).
	RT_QUICK_ROWS_MAX = 1000,
	// The most file rows quick open lists for a query (max_file_results), and the recent files it shows (max_recent_shown).
	RT_QUICK_FILE_ROWS = 60,
	RT_QUICK_RECENT_ROWS = 20,
	RT_QUICK_SYMBOL_ROWS = 100,
};

// What choosing a row does.
typedef enum rt_quick_kind
{
	RT_QUICK_FILE = 0,     // target: the file's index in the catalog; the line and column to go to, when given
	RT_QUICK_PATH,         // a whole path typed: path is it; target 1 for a folder, which becomes the workspace
	RT_QUICK_FOLDER,       // a folder: path is it; it becomes the workspace (Open Recent, recent folders)
	RT_QUICK_FOLDER_ENTRY, // an entry of a breadcrumb's folder: edit_text is what the box shows; target 1 for a folder
	RT_QUICK_OPEN_FOLDER,  // "Open Folder...": the folder picker
	RT_QUICK_REPOSITORY,   // path is the repository's folder: it is shown in the Files tab
	RT_QUICK_COMMAND,      // target: the command's index in the table (rt_cmd.h)
	RT_QUICK_LINE,         // line and column: go to them in the active document
	RT_QUICK_SYMBOL,       // line, column and length in the active document (a declaration or a heading)
	RT_QUICK_WORKSPACE_SYMBOL, // path is the file; line, column and length in it
	RT_QUICK_MATCH,            // line, column and length of a match in the active document: target is its ordinal
	RT_QUICK_TEXT_SEARCH,      // search in files for edit_text
	RT_QUICK_PREFIX,           // help: edit_text is the prefix the box takes on Return
	RT_QUICK_ENTRY,            // a text entry: its label is the text Return hands on
	RT_QUICK_MESSAGE,          // a row that only says what is the case: no action
} rt_quick_kind;

// One row of an answer, as the answer block packs it. Its texts are refs: rt_quick_text reads them from the block.
typedef struct rt_quick_row
{
	dd_ref label;       // the primary text
	dd_ref description; // dimmed after the label: a folder, a scope, a status, a path
	dd_ref right;       // right-aligned: a command's keys, a line's number
	dd_ref path;        // the absolute path a file, folder, repository or declaration row opens; empty for others
	dd_ref section;     // a heading the row sits under, or empty
	dd_ref edit_text;   // what previewing or accepting the row puts in the box; empty for none
	dd_span spans;      // the label's matched runs, as rt_quick_span records; empty for none
	uint32_t spans_count;
	uint32_t kind;            // rt_quick_kind
	uint32_t target;          // see rt_quick_kind
	int32_t line;             // 0-based; -1 for none
	int32_t column;           // 0-based; -1 for none
	int32_t length;           // bytes; 0 for none
	int32_t score;            // what the rows were ranked by
	uint32_t icon;            // rt_icon
	uint32_t accept_on_enter; // 1: Return accepts the row as Tab does, rather than choosing it
} rt_quick_row;

// A run of matched bytes in a row's label, as the fuzzy matcher reports it.
typedef txt_fuzzy_span rt_quick_span;

// The quick-open state (rt_app.quick): the catalog and the answer, both packed blocks, the query the answer is for, and
// the scratch arena a query builds its rows in (restored when the query ends).
typedef struct rt_quick_state
{
	const dd_block* catalog;  // the file catalog, packed by rt_quick_catalog_refresh (RQCT)
	uint32_t listing_version; // the listing's version (rt_workspace_files_version) the catalog was made from
	bool cataloged;           // the catalog answers listing_version; false until it is made, and after rt_quick_free
	const dd_block* answer;   // the newest answer (RQAN), read by the box until the next answer
	uint32_t query_number;    // the newest query the box asked for
	uint32_t answered;        // the query the answer is for
	dd_arena scratch;         // rows, scores and text of the query in progress
} rt_quick_state;

// Rebuilds the catalog from the workspace's files (rt_workspace_files) when the listing has changed. Called before a query.
dd_status rt_quick_catalog_refresh(void);

// Answers a query under prefix for text, numbered query_number, at once on the UI thread, and hands the answer to the box
// (rt_address_answer). It has no ticket: the answer is the block of this call, and the previous answer is freed here.
// folder is the folder a folder pick lists, or the entry's file, and empty otherwise. DD_NO_MEMORY when the answer cannot
// be packed; the previous answer stays.
dd_status rt_quick_query(rt_address_prefix prefix, dd_string text, dd_string folder, uint32_t query_number);

// The rows of the newest answer, in order; *count receives their number. They are valid until the next answer.
const rt_quick_row* rt_quick_rows(size_t* count);

// The message the newest answer says when it has no rows, or empty.
dd_string rt_quick_message(void);

// What the newest answer is for: the query it answers, the row the box chooses first (-1 for the first, where it chooses
// one), and its message. Read on the UI thread.
void rt_quick_answer_info(uint32_t* query, int32_t* selected, dd_string* message);

// A query that names a place in a file as well: "app.cpp:42" or "app.cpp:42:7", as quick open reads it. pattern is the
// text before the numbers; line and column are 1-based, zero when none.
void rt_quick_parse_position(dd_string text, dd_string* pattern, int32_t* line, int32_t* column);

// The text a ref of the newest answer holds: a row's label, description, section or edit text. Empty for an empty ref.
dd_string rt_quick_text(dd_ref ref);

// The matched runs of a row's label, in the newest answer; *count receives their number. Empty for none.
const rt_quick_span* rt_quick_spans(const rt_quick_row* row, size_t* count);

// A result of RT_JOB_QUICK, which quick open no longer starts: a result whose ticket is not current is freed, and a
// current one is kept as the answer. Kept for the shell's dispatch of the kind.
void rt_quick_job_done(rt_ticket ticket, const dd_block* result);

// The match of a '/' search, as a record of its own: its line, its byte column and its length.
typedef struct rt_quick_match
{
	int32_t line;
	int32_t column;
	int32_t length;
} rt_quick_match;

// Every match of text in the lines, in order and never overlapping, at most limit of them: smart case, as the editor's find
// has it. Returns the number found; out may be null to count without writing.
size_t rt_quick_find_text(const dd_string* lines, size_t count, dd_string text, size_t limit, rt_quick_match* out);

// The match after the selection, or before it going back, wrapping at either end; -1 for none (quick open's next_match).
int32_t rt_quick_next_match(const rt_quick_match* matches, size_t count, txt_selection selection, bool forward);

// Releases the catalog, answer block and scratch arena held for quick open.
void rt_quick_free(void);

#endif
