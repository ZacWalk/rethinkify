// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: search in files (app.cpp's search and view_list_search.h's data). The query the search box holds is debounced for
// RT_SEARCH_DEBOUNCE_MS, then the workspace's files are scanned by RT_JOB_SEARCH, with the result capped at
// RT_SEARCH_RESULTS_MAX. The scan reads a snapshot made on the UI thread: an open document is searched as its lines were at
// the start, never as the window edits them, and a file is read from disk by the worker. The workspace symbol list is quick
// open's (rt_quick.h), not this module's.

#ifndef RT_SEARCH_H
#define RT_SEARCH_H

#include "rt_base.h"

#include "rt_job.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// How a search matches workspace files.
typedef enum rt_search_mode
{
	RT_SEARCH_TEXT = 0, // case-insensitive substring across all text files
	RT_SEARCH_WORD,     // case-insensitive whole-word across all text files
	RT_SEARCH_REFS,     // identifier references (C/C++ lexer + enclosing symbol; exact whole-word elsewhere)
} rt_search_mode;

// A source location and a separate preview in the answer block (rt_search_hit_text).
typedef struct rt_search_hit
{
	uint32_t file;   // the file's index in the answer
	uint32_t line;   // 0-based
	uint32_t column; // 0-based byte column in the original line
	uint32_t length; // bytes
	dd_ref text;     // the line as the panel shows it: trimmed, and clipped to a window round the match
	dd_ref detail;   // enclosing symbol name in RT_SEARCH_REFS, empty otherwise
} rt_search_hit;

typedef struct rt_search_job
{
	rt_input* input;
	rt_input* index; // retained symbol index for RT_SEARCH_REFS, or null
	uint32_t generation;
} rt_search_job;

// The most files whose collapsed groups the search keeps (rt_search_state.collapsed): the oldest is forgotten past it.
#define RT_SEARCH_COLLAPSED_MAX 4096

// The open documents a search reads, slot by slot: each one's path key and the revision of its text. A query that extends
// the shown one narrows to the files those results hit only while the open documents are as the results read them, so an
// edit to an open document they did not hit is searched again.
typedef struct rt_search_texts
{
	bool open[RT_RESIDENT_DOCUMENTS];
	uint64_t keys[RT_RESIDENT_DOCUMENTS];
	uint64_t revisions[RT_RESIDENT_DOCUMENTS];
} rt_search_texts;

// The search state (rt_app.search): the query, the text and generation of the shown results, and the answer.
typedef struct rt_search_state
{
	dd_arena text;                  // the query and the texts searched for, growable
	bool text_ready;                // the text arena is made on first use: a zeroed arena has no storage
	dd_string query;                // the text the search box holds; empty for none
	rt_search_mode mode;            // the active matching mode (Text, Word, Refs)
	dd_string searched;             // the text the shown results are for; empty for none
	rt_search_mode searched_mode;   // the mode the shown results were run in
	uint32_t searched_content;      // the content generation the shown results were read at
	rt_search_texts searched_texts; // the open documents as the shown results read them
	dd_string started;              // the text of the search in flight
	rt_search_mode started_mode;    // the mode of the search in flight
	uint32_t started_content;       // the content generation the search in flight reads
	rt_search_texts started_texts;  // the open documents as the search in flight reads them
	uint32_t content_generation;    // bumped by rt_search_note_changed: a reread, a change on disk, a new listing
	const dd_block* hits;           // the newest answer (RSRC): its hits and the paths of their files
	size_t hit_count;
	bool capped;                       // the scan stopped at RT_SEARCH_RESULTS_MAX
	uint32_t generation;               // the newest request; an answer with another generation is dropped
	uint64_t due_ms;                   // when the debounce ends
	bool pending;                      // a search is due, and waits for the debounce
	rt_input inputs[RT_JOB_QUEUE_MAX]; // the searches started and not yet taken, in a ring by count
	rt_search_job jobs[RT_JOB_QUEUE_MAX];
	uint32_t started_count; // searches accepted so far
	size_t selected;        // the hit the step last opened (F3 and Shift+F3); SIZE_MAX for none yet
	uint64_t
		query_version; // bumped when the application sets the query, so the box takes the new text; typing does not
	uint64_t cursor;   // the results list's cursor and anchor, as the list's row keys (rt_searchview); 0: none
	uint64_t anchor;
	dd_arena rows;           // the list's keys and strings, reset by each build
	dd_arena_mark rows_base; // the rows arena's state before its first build
	bool rows_ready;
	uint64_t collapsed[RT_SEARCH_COLLAPSED_MAX]; // hashes of the relative paths of the files whose groups are collapsed
	size_t collapsed_count;
} rt_search_state;

// Sets the query and restarts the debounce (RT_ACT_SHELL_TIMER_SEARCH). An empty text clears the results.
dd_status rt_search_request(dd_string text);
// Sets the mode and query; when immediate is true, starts the search without waiting for the typing debounce.
dd_status rt_search_run(dd_string text, rt_search_mode mode, bool immediate);
// Sets the query from the Search tab's box as the user types it. The box keeps its own text, so the query version does not
// change, and the box's caret stays where it is.
dd_status rt_search_typed(dd_string text);
// The active mode and the mode of the currently shown results. Changing the mode re-runs any non-empty query.
rt_search_mode rt_search_get_mode(void);
rt_search_mode rt_search_shown_mode(void);
dd_status rt_search_set_mode(rt_search_mode mode);

// UI thread: the debounce timer fired (RT_ACT_SHELL_TIMER_SEARCH). Starts the search once the delay has passed.
void rt_search_timer(void);

// UI thread: the content changed (a document read again, a file changed on disk, a new listing): the shown results are no
// longer narrowed from. An edit to an open document needs no call: a search compares the documents' revisions itself.
void rt_search_note_changed(void);

// RT_JOB_SEARCH: the hits have arrived. A result of another generation, or a stale ticket, is freed.
void rt_search_job_done(rt_ticket ticket, const dd_block* result);

// The number of hits of the newest answer, and whether the scan stopped at the cap.
size_t rt_search_count(void);
bool rt_search_capped(void);

// The hit at index; false when index is out of range.
bool rt_search_at(size_t index, rt_search_hit* out);

// The text of a hit, its optional detail (enclosing symbol in Refs mode), and the path of a file of the newest answer.
dd_string rt_search_hit_text(const rt_search_hit* hit);
dd_string rt_search_hit_detail(const rt_search_hit* hit);
dd_string rt_search_file_path(uint32_t file);

// Frees the search's memory at exit, after the jobs have stopped: its texts, the newest answer and the list's rows. The
// state is left as it was before the first search.
void rt_search_free(void);

#endif
