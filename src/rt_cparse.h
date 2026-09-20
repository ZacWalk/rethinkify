// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.3 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the C and C++ declaration parser (cpp_index.cpp's declaration parser). One text yields its declarations, scopes,
// includes, macros and conditional branches. rt_cparse_request parses the active and the modified documents (RT_JOB_SYMBOLS).

#ifndef RT_CPARSE_H
#define RT_CPARSE_H

#include "rt_base.h"

#include "rt_index.h"
#include "rt_job.h"
#include "rt_lex.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The symbols of one text. The views lie in the arena the parse used, valid until that arena is restored.
typedef struct rt_parsed_file
{
	rt_symbol_view symbols;   // the declarations, in order of appearance
	rt_include_view includes; // the #include directives, in order
} rt_parsed_file;

// The overlay of unsaved documents (rt_app.symbols): the newest RT_JOB_SYMBOLS result, the symbols of the active and the modified
// documents, in a block of its own. One job runs at a time, on its strand, with its own parse worker.
typedef struct rt_cparse_job
{
	rt_input input; // the snapshot of the documents' paths and texts: the job's reference
	rt_jobs* jobs;
	sys_pool* pool;
	rt_index_worker* worker; // the state's parse worker; one job runs at a time on the strand
} rt_cparse_job;

typedef struct rt_cparse_state
{
	const dd_block* symbols; // the overlay block of the newest result; replaced on the UI thread
	rt_cparse_job jobs[RT_JOB_QUEUE_MAX];
	rt_index_worker worker;
	uint32_t generation; // the newest request; a result with another generation is dropped
	bool running;        // a RT_JOB_SYMBOLS job is out
	bool again;          // a request found no free job: it is made again when the running job's result arrives
	const struct rt_doc* asked_doc; // the active document at the newest request, and its revision then
	uint64_t asked_revision;
} rt_cparse_state;

// Parses text, the C or C++ source of file (its position in the list), into out. Names are interned in names, the caller's table,
// which the parse extends. Temporary storage comes from scratch, and the symbols and includes are copied into store. on_ident,
// when not null, is called with each identifier the parse reads that is no keyword (the reverse index's identifiers).
dd_status rt_cparse_file(dd_string text, uint32_t file, rt_names* names, rt_ident_fn on_ident, void* ident_ctx,
                         dd_arena* scratch, dd_arena* store, rt_parsed_file* out);

// Starts RT_JOB_SYMBOLS over copies of the active document and of every modified document. The newest result is both the symbols
// panel's source and the overlay of unsaved documents that rt_index's queries consult first, so one job serves both.
dd_status rt_cparse_request(void);

// Whether the overlay is up to date: no request is out or waiting to be made, and the active document has not changed since
// the newest request. An edit leaves it false until the symbols are asked for again and their result arrives.
bool rt_cparse_settled(void);

// Asks for the symbols again when the active document, or its text, has changed since the newest request (rt_ui_sync).
dd_status rt_cparse_refresh(void);

// RT_JOB_SYMBOLS: the symbols have arrived. A result with a stale generation is dropped; the block is freed either way.
void rt_cparse_job_done(rt_ticket ticket, const dd_block* result);

// Frees the overlay block and the parse worker's arenas: at exit, after rt_jobs_stop, when no job runs.
void rt_cparse_free(void);

#endif
