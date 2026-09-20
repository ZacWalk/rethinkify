// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: trends from the histories (trends.cpp), week by week (RT_JOB_TRENDS). The job reads each changed file's old and new
// text through one `git cat-file --batch` process per repository, so a long history costs one process rather than one per commit.

#ifndef RT_TRENDS_H
#define RT_TRENDS_H

#include "rt_base.h"

#include "libdesktop/sys/process.h"
#include "rt_git.h"
#include "rt_job.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// One week of trends (trends.h's week). Its Monday is first_day; days are rt_code's, since 1601-01-01.
typedef struct rt_trend_week
{
	uint32_t first_day;
	uint32_t commits;
	uint32_t files;      // file touches
	uint32_t test_files; // test-file touches
	int64_t added;       // numstat lines
	int64_t removed;
	int64_t early_churn;        // lines deleted within 21 days of being added in the same file (numstat proxy)
	int32_t complexity_added;   // sum of rises in function Cognitive Complexity (new functions count their whole value)
	int32_t complexity_removed; // sum of falls, positive (removed functions count their whole value)
	uint32_t complex_functions; // functions new or changed this week that end over the complexity limit
	uint32_t long_functions;    // functions new or changed this week that end over the length limit
	uint32_t duplicate_blocks;  // rise in repeated normalised 4-line blocks within the changed files
	int32_t assertions_added;   // in test files
	int32_t assertions_removed;
	uint32_t reserved;
} rt_trend_week;

// The trends block (RTRD): the model's header, then its weeks, oldest first, every week from the oldest analysed to the newest
// with empty ones included.
typedef struct rt_trends_block
{
	dd_block block;
	uint32_t week_count;
	uint32_t commits_analysed;
	uint32_t files_read; // texts git gave, a changed file's old and new counted apart
	uint32_t truncated;  // a limit stopped the analysis before the history's end
	dd_ref error;        // why it could not run, e.g. git did not start; empty for none
	dd_span weeks;       // rt_trend_week[week_count]
} rt_trends_block;

// The trends state (rt_app.trends): the newest job's block, and the inputs of the jobs not yet taken.
typedef struct rt_trends_state
{
	const dd_block* trends;            // the trends block of the newest job; null until one has arrived
	uint32_t generation;               // the newest job started; a result with another ticket is freed
	uint32_t started;                  // jobs accepted, which number their input slots
	rt_input inputs[RT_JOB_QUEUE_MAX]; // a job's input is in slot started % RT_JOB_QUEUE_MAX until it is taken
} rt_trends_state;

// An abbreviated commit name the reader has asked git for, and the full name it answered: the name is empty for a commit git
// could not name.
typedef struct rt_trends_alias
{
	dd_string rev;
	dd_string name;
} rt_trends_alias;

// The reader of one `git cat-file --batch` process (trends.cpp's batch_process), used by the trends job on its worker. Its
// process and pipes are closed by rt_trends_batch_close.
typedef struct rt_trends_batch_reader
{
	sys_process process;
	dd_arena* scratch;          // the text of each read is made here: the caller restores its mark after the read
	dd_arena alias_text;        // the aliases' strings, growable; freed by rt_trends_batch_close
	rt_trends_alias aliases[8]; // the last few commits asked for and their first parents, oldest first
	uint32_t alias_count;
	uint8_t* buffer; // what git has written and no read has taken yet: [begin, end) of buffer, 64 KiB
	size_t begin;
	size_t end;
	uint32_t objects_read;
	bool failed; // git has gone, or said something no request explains: nothing more is asked of it
	bool open;
} rt_trends_batch_reader;

// Starts RT_JOB_TRENDS over a copy of the histories block (rt_git's), one history per repository. DD_LIMIT when the job queue is
// full; with no histories, nothing starts.
dd_status rt_trends_build(void);

// RT_JOB_TRENDS: the trends block has arrived. The newest replaces the previous one; a result with another ticket is freed.
void rt_trends_job_done(rt_ticket ticket, const dd_block* result);

// The weeks of a trends block, and their number in *count; null, with *count 0, for a null block.
const rt_trend_week* rt_trends_weeks(const dd_block* trends, size_t* count);

// The header of a trends block: the counts, and its error text in the block, which is empty for none. Null for a null block.
const rt_trends_block* rt_trends_header(const dd_block* trends);

// Opens a batch reader on repo, whose texts are made in scratch. git is the executable (rt_git_executable). DD_NOT_FOUND when git
// did not start.
dd_status rt_trends_batch_open(dd_string git, dd_string repo, dd_arena* scratch, rt_trends_batch_reader* reader);

// Reads the blob of path at rev (batch_process::read): found is false where git has no such object, or where it is larger than
// max_bytes, or where the reader has failed. The text lies in the reader's scratch until the caller restores it.
dd_status rt_trends_batch_read(rt_trends_batch_reader* reader, dd_string rev, dd_string path, uint64_t max_bytes,
                               dd_string* text, bool* found);

// rt_trends_batch_read that tells a blob over max_bytes from a missing one: found is true for it, with size its bytes and the
// text empty. size is zero where found is false.
dd_status rt_trends_batch_read_sized(rt_trends_batch_reader* reader, dd_string rev, dd_string path, uint64_t max_bytes,
                                     dd_string* text, bool* found, uint64_t* size);

// Ends the process and releases the reader.
void rt_trends_batch_close(rt_trends_batch_reader* reader);

// ---- The analysis (trends::build), for the job and the tests ------------------------------------------------------------

// What one analysis looks at (trends::limits); a maximum of 0 is no limit.
typedef struct rt_trends_limits
{
	uint32_t max_commits;          // 200
	uint32_t max_files_per_commit; // 40
	uint64_t max_file_bytes;       // 512 KiB
	uint32_t max_weeks;            // 26
	int32_t complexity;            // 15: a function over this Cognitive Complexity is complex
	int32_t function_lines;        // 80: a function over this many lines is long
} rt_trends_limits;

// The limits the program uses.
rt_trends_limits rt_trends_default_limits(void);

// The text of path at rev ("<rev>:<path>"), made in scratch, which the caller restores: false where there is no such object,
// or where it is too large.
typedef bool rt_trends_read_fn(void* ctx, dd_string rev, dd_string path, dd_arena* scratch, dd_string* text);

// Polled between commits: true stops the analysis.
typedef bool rt_trends_cancel_fn(void* ctx);

// One analysis (trends::model): its weeks, oldest first, and its error text, both in the arena the analysis was given.
typedef struct rt_trends_model
{
	rt_trend_week* weeks;
	size_t week_count;
	uint32_t commits_analysed;
	uint32_t files_read;
	bool truncated;
	dd_string
		error; // empty for none; "cancelled" when cancel stopped it, "git did not start" from rt_trends_measure_git
} rt_trends_model;

// The trends of repo, one history of histories, read through read (null reads nothing: only the numstat counts), within lim
// (null for the defaults), polling cancel (null for never). The model lies in arena. DD_NO_MEMORY when arena refuses.
dd_status rt_trends_measure(const dd_block* histories, const rt_git_repo_info* repo, rt_trends_read_fn* read,
                            void* read_ctx, const rt_trends_limits* lim, rt_trends_cancel_fn* cancel, void* cancel_ctx,
                            dd_arena* arena, rt_trends_model* out);

// rt_trends_measure reading through one batch reader on the repository's folder, with git the executable. A git that does
// not start is the model's error, "git did not start"; an empty history needs no git.
dd_status rt_trends_measure_git(const dd_block* histories, const rt_git_repo_info* repo, dd_string git,
                                const rt_trends_limits* lim, dd_arena* arena, rt_trends_model* out);

// Several repositories' models summed week by week (trends::merge), into arena. One repository git could not read leaves the
// others' trends; the error is the first model's when every one failed.
dd_status rt_trends_merge(const rt_trends_model* models, size_t count, dd_arena* arena, rt_trends_model* out);

// The trends block (RTRD) of a model, from the allocator in use; freed with rt_block_free. Null when refused.
const dd_block* rt_trends_pack(const rt_trends_model* model);

#endif
