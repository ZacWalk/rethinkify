// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.4 and 3.1). The owner
// refines this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the reverse index (reverse_index.cpp): identifier postings and trigrams over the workspace's files, built
// once per scan in RT_JOB_REVERSE into one packed block. Its queries name the files that hold an identifier, or that
// may hold a text, and return views into the block.

#ifndef RT_RINDEX_H
#define RT_RINDEX_H

#include "rt_base.h"

#include "rt_index.h"
#include "rt_job.h"

#include <stdbool.h>
#include <stdint.h>

// Reads source files for one thread, as the index's parse workers do. The text of a read lives until the next read on
// the same reader, which frees it.
typedef struct rt_source_reader
{
	rt_index_worker worker; // the reader's buffers and scratch arena; the store is not used
	dd_arena_mark keep;     // the scratch's mark below the buffers: a read restores to it, so the buffers stay
} rt_source_reader;

// Makes a reader with no memory yet: its first read makes the buffers.
void rt_source_reader_init(rt_source_reader* reader);

// Reads path, at most RT_INDEXED_SOURCE_MAX bytes, into text. DD_NO_MEMORY when memory is refused. Any other status
// means the file has no text (it is empty, too large or unreadable), so it contributes nothing.
dd_status rt_source_read(rt_source_reader* reader, dd_string path, dd_string* text);

// Frees the reader's memory, and with it the texts it returned.
void rt_source_reader_free(rt_source_reader* reader);

// One thread's state for the reverse index: its source reader, the arenas a file's parse uses and restores after each
// file, the lists a build keeps until it is packed, and the stamp tables, made once and reset by a stamp.
typedef struct rt_rindex_worker
{
	rt_source_reader reader;
	dd_arena temp;          // the parse's scratch, restored after each file
	dd_arena file;          // the parse's names and store, restored after each file
	dd_arena lists;         // the identifiers and trigrams of the files a build indexes
	dd_arena tables;        // the stamp tables
	uint32_t* ident_stamps; // a slot whose stamp is not the current file's is empty
	uint64_t* ident_keys;
	uint32_t* trigram_stamps;
	uint32_t* trigram_keys;
	uint32_t stamp; // the current file's stamp
	bool ready;     // the arenas and the tables are made
} rt_rindex_worker;

// The workers of a build: one per participant of its pool, at most RT_INDEX_WORKERS, kept across builds.
typedef struct rt_rindex_builder
{
	rt_rindex_worker workers[RT_INDEX_WORKERS];
} rt_rindex_builder;

// One RT_JOB_REVERSE job: its input (the sources), the handles its worker needs, and the state's builder it builds with, as
// rt_index_job has them.
typedef struct rt_rindex_job
{
	rt_input input;
	rt_jobs* jobs;
	sys_pool* pool;
	rt_rindex_builder* builder;
} rt_rindex_job;

// The reverse index state (rt_app.rindex): the newest build, held in an rt_input as rt_index_state holds the symbol
// index. Its builder serves one build at a time, as the job strand runs them.
typedef struct rt_rindex_state
{
	rt_input* input; // the input of the newest build; null until the first build lands
	rt_input versions[RT_INDEX_VERSIONS];
	rt_rindex_job jobs[RT_JOB_QUEUE_MAX];
	rt_rindex_builder builder;
	uint32_t generation; // the newest build requested; a result with another generation is dropped
	uint32_t published;
	uint32_t paired_index; // symbol ticket started from the same ordered source list
	bool building;         // a RT_JOB_REVERSE job is out
} rt_rindex_state;

// Builds the reverse index of sources into one block, which the caller frees with rt_block_free, on builder's workers
// and pool (null for one participant). A file's id is its position in sources; a file that cannot be read contributes
// nothing. One build at a time per builder. DD_LIMIT when the pool has more participants than RT_INDEX_WORKERS.
dd_status rt_rindex_build_in(rt_rindex_builder* builder, rt_source_view sources, sys_pool* pool, const dd_block** out);

// rt_rindex_build_in on the shared builder, under a lock: the console and the tests use it.
dd_status rt_rindex_scan(rt_source_view sources, sys_pool* pool, const dd_block** out);

// Frees a builder's workers' memory. No build may be running on it.
void rt_rindex_builder_free(rt_rindex_builder* builder);

// Frees the builders' memory and releases the state's reference to the newest build. Called at shutdown, after the jobs
// have stopped and the other readers have released theirs, so that every version is free.
void rt_rindex_stop(void);

// The files that contain identifier, ascending by file id, in scratch (the view lasts until scratch is restored). An
// identifier of fewer than two bytes, or one no file holds, gives an empty view. A 64-bit hash collision adds a file,
// so a caller verifies. DD_INVALID_ARGUMENT for a block that is not a reverse index.
dd_status rt_rindex_files_with_in(const dd_block* rindex, dd_string identifier, dd_arena* scratch, rt_u32_view* out);

// The files that may hold text, ascending: those that hold all of its trigrams, from the twelve rarest lists. False,
// with no narrowing, when text is under three bytes, has no trigram, or cannot be checked (no reverse index, or no
// memory); true, with an empty view, when a trigram no file holds.
bool rt_rindex_candidates_in(const dd_block* rindex, dd_string text, dd_arena* scratch, rt_u32_view* out);

// The number of files a block was built from: every file id it names is below it. Zero for a null block.
size_t rt_rindex_file_count_in(const dd_block* rindex);
// The distinct identifiers and trigrams of a block (ident_term_count, trigram_term_count), for /index. Zero for null.
size_t rt_rindex_ident_count_in(const dd_block* rindex);
size_t rt_rindex_trigram_count_in(const dd_block* rindex);

// Null unless both builds from the current listing have landed. Retain before handing to a job. UI thread.
rt_input* rt_rindex_input(void);

// Starts RT_JOB_REVERSE over the sources, in order, as rt_index_build starts RT_JOB_INDEX. DD_LIMIT when RT_JOB_QUEUE_MAX jobs wait.
// UI thread.
dd_status rt_rindex_build(rt_source_view sources);

// RT_JOB_REVERSE: a build has arrived. A result with a stale generation is dropped; the block is freed either way. UI thread.
void rt_rindex_job_done(rt_ticket ticket, const dd_block* result);

#endif
