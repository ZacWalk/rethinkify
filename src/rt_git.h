// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.5, 2.8 and 3.1). The owner
// refines this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: git's read-only runs, the five argument lists the program uses (git_history.cpp, workspace.cpp and trends.cpp),
// and the git log stream (git_history.cpp): one `git log` run per repository (RT_JOB_HISTORY) is parsed line by line into the
// histories block - interned paths, churn, days, bursts and temporal couples. The block is read through the accessors below.
// Git is only read: no argument list here writes anything.

#ifndef RT_GIT_H
#define RT_GIT_H

#include "rt_base.h"

#include "rt_code.h"
#include "rt_job.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The git state (rt_app.history): the histories of the newest run, and the git executable.
typedef struct rt_git_state
{
	const dd_block* histories; // RGIT: every repository's history, from the newest run; null until one has run
	uint32_t generation;       // the newest run requested; a result with another generation is dropped
	bool located;              // the executable has been looked for
	dd_arena text;             // the executable's path, growable
	dd_string git;             // the path in text; empty when none was found
	// The inputs of the runs started and not yet taken. A run's input lives in the slot of the count of runs started before
	// it, modulo RT_JOB_QUEUE_MAX: the runs not yet taken are consecutive, so their slots never collide.
	rt_input inputs[RT_JOB_QUEUE_MAX];
	uint32_t started;
} rt_git_state;

// ---- History browser: worker reads, independent of Explore's churn and coupling history ---------------------------------------

typedef struct rt_git_source
{
	dd_string name;
	dd_string path;
} rt_git_source;

typedef struct rt_git_reader
{
	dd_string git;
	bool (*cancelled)(void* ctx); // optional; checked between processes and while reading their output
	void* ctx;
} rt_git_reader;

typedef struct rt_git_entry
{
	dd_ref name;
	dd_ref repo; // repository folder
	dd_ref hash; // full object id
	dd_ref author;
	dd_ref subject;
	int64_t timestamp;
} rt_git_entry;

typedef struct rt_git_file
{
	dd_ref path;
	dd_ref old_path; // source of a rename, otherwise empty
	char status;
} rt_git_file;

// One result per call, released with rt_block_free. Increase limit for a longer newest-first prefix.
dd_status rt_git_timeline(const rt_git_reader* reader, const rt_git_source* repos, size_t count, uint32_t limit,
                          const dd_block** out);
const rt_git_entry* rt_git_entries(const dd_block* result, size_t* count);
bool rt_git_more(const dd_block* result);

// Compare with the first parent, or the empty tree for a root. Pass both paths of the selected file to rt_git_patch.
dd_status rt_git_changed_files(const rt_git_reader* reader, dd_string repo, dd_string hash, const dd_block** out);
const rt_git_file* rt_git_files(const dd_block* result, size_t* count);
dd_status rt_git_patch(const rt_git_reader* reader, dd_string repo, dd_string hash, dd_string path, dd_string old_path,
                       const dd_block** out);
dd_string rt_git_patch_text(const dd_block* result);

// ---- Argument lists (strictly read-only; byte-identical to the C++ lists) ----------------------------------------------------

// The argument lists of the seven runs, built in arena. Each string of a list lies in the arena.
dd_status rt_git_status_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
dd_status rt_git_numstat_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
dd_status rt_git_show_arguments(dd_string repo, dd_string path, dd_string rev, dd_arena* arena, dd_slice_string* args);
dd_status rt_git_log_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
dd_status rt_git_log_since_arguments(dd_string repo, uint32_t max_commits, dd_string since, dd_arena* arena,
                                     dd_slice_string* args);
dd_status rt_git_batch_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
// The audit's two reads: the commits with no parent (rev-list --max-parents=0 HEAD), and the files git tracks (ls-files).
dd_status rt_git_root_commits_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
dd_status rt_git_files_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);

// Whether a folder is on a Windows drive as WSL mounts one, /mnt/c or /mnt/c/...: a checkout Git for Windows made, whose
// working files have the line endings its own default, core.autocrlf=true, gave them.
bool rt_git_on_windows_drive(dd_string folder);

// The git executable: found once on the PATH and kept, or set by a test. Empty when none is found.
dd_status rt_git_locate(void);
dd_string rt_git_executable(void);
dd_status rt_git_set_executable(dd_string path);

// ---- cat-file --batch answers (the reader itself is WP6's) ---------------------------------------------------------------

typedef struct rt_git_batch_header
{
	dd_string object; // the request as git echoes it
	dd_string type;   // blob, tree, commit or tag; empty when missing
	uint64_t size;
	bool missing; // git has no such object, or the name is ambiguous
} rt_git_batch_header;

// Reads one header line of `git cat-file --batch`. False for a line that is none of the forms git writes.
bool rt_git_parse_batch_header(dd_string line, rt_git_batch_header* out);

// ---- The histories block (RGIT) -----------------------------------------------------------------------------------------

// One commit: its hash (up to 12 characters), author and subject, its day (rt_code_unix_to_day), and its touches.
typedef struct rt_git_commit
{
	dd_ref hash;
	dd_ref author;
	dd_ref subject;
	int64_t timestamp;
	uint32_t day;
	uint32_t first_touch;
	uint32_t touch_count;
	int32_t total_added;
	int32_t total_removed;
} rt_git_commit;

// One file a commit touched: its path's id in the repository, and the lines it added and removed.
typedef struct rt_git_touch
{
	uint32_t path;
	int32_t added;
	int32_t removed;
} rt_git_touch;

// A file's churn across the history.
typedef struct rt_git_churn
{
	uint32_t commits;
	uint32_t recent_commits_90d;
	int64_t added;
	int64_t removed;
	uint32_t first_day;
	uint32_t last_day;
} rt_git_churn;

// One day with commits: its commits, the distinct files touched, the lines, and the files by category.
typedef struct rt_git_day
{
	int64_t added;
	int64_t removed;
	uint32_t day;
	uint32_t commits;
	uint32_t files_touched;
	uint32_t first_commit;
	uint32_t commit_count;
	uint32_t category_touches[RT_CODE_COUNT];
} rt_git_day;

// A burst of commits across consecutive active days, labelled by the area it changed most.
typedef struct rt_git_burst
{
	dd_ref label;
	dd_ref oldest_hash;
	dd_ref newest_hash;
	int64_t added;
	int64_t removed;
	uint32_t first_day; // the oldest day
	uint32_t last_day;  // the newest day
	uint32_t commits;
	uint32_t files_touched;
} rt_git_burst;

// Two files that repeatedly change in the same commits.
typedef struct rt_git_couple
{
	uint32_t path_a;
	uint32_t path_b;
	uint16_t shared_commits;
	uint16_t reserved;
	float strength; // shared commits over the smaller churn count
} rt_git_couple;

// A repository's history: its refs name the arrays, which lie in the block.
typedef struct rt_git_repo_info
{
	dd_ref name;
	dd_ref path;
	dd_span paths;      // dd_ref per path id: the repository-relative path, with '/'
	dd_span sorted;     // uint32 path ids, ordered by path, for lookups
	dd_span commits;    // rt_git_commit, newest first
	dd_span touches;    // rt_git_touch
	dd_span churn;      // rt_git_churn per path id
	dd_span days;       // rt_git_day, newest first
	dd_span bursts;     // rt_git_burst, newest first
	dd_span couples;    // rt_git_couple, strongest first
	dd_span sums;       // uint32 per path id: the total co-change weight
	uint32_t truncated; // the log reached its commit limit
	uint32_t reserved;
} rt_git_repo_info;

// The histories block's header. Its repository records follow, at repos.
typedef struct rt_git_block
{
	dd_block block;
	uint32_t repo_count;
	uint32_t reserved;
	dd_span repos;
} rt_git_block;

// The repositories of a histories block, and each one's arrays. Pointers lie in the block and last while it does.
size_t rt_git_repo_count(const dd_block* histories);
const rt_git_repo_info* rt_git_repo_at(const dd_block* histories, size_t index);
const rt_git_repo_info* rt_git_repo_named(const dd_block* histories, dd_string path);
dd_string rt_git_path_at(const dd_block* histories, const rt_git_repo_info* repo, uint32_t path);
const rt_git_commit* rt_git_commits(const dd_block* histories, const rt_git_repo_info* repo, size_t* count);
const rt_git_touch* rt_git_touches(const dd_block* histories, const rt_git_repo_info* repo, size_t* count);
const rt_git_churn* rt_git_churn_of(const dd_block* histories, const rt_git_repo_info* repo, dd_string path);
const rt_git_day* rt_git_days(const dd_block* histories, const rt_git_repo_info* repo, size_t* count);
const rt_git_day* rt_git_day_of(const dd_block* histories, const rt_git_repo_info* repo, uint32_t day);
const rt_git_burst* rt_git_bursts(const dd_block* histories, const rt_git_repo_info* repo, size_t* count);
const rt_git_couple* rt_git_couples(const dd_block* histories, const rt_git_repo_info* repo, size_t* count);

// ---- Running git log (RT_JOB_HISTORY) -------------------------------------------------------------------------------------

// The parser of one git log stream. Its tables live in the arena given to rt_git_parser_init, which the caller restores.
typedef struct rt_git_parser rt_git_parser;

// Starts a parser for the repository named name at path, with its tables in arena.
dd_status rt_git_parser_init(rt_git_parser** parser, dd_arena* arena, dd_string name, dd_string path);

// Reads one line of git log output (with or without its break). False when the line is none of the output's forms.
bool rt_git_parse_line(rt_git_parser* parser, dd_string line);

// Ends the parse: the commits are sorted newest first, and churn, days, bursts and temporal couples are computed. max_commits
// is the limit the run used (zero for none). today is the day the clock reads, in rt_code's unit.
dd_status rt_git_parser_finish(rt_git_parser* parser, uint32_t max_commits, int32_t today);

// Packs the histories of parsers (finished) into one block, freed by rt_block_free on the UI thread.
dd_status rt_git_pack(rt_git_parser* const* parsers, size_t count, const dd_block** out);

// Starts the git log run of every repository of the workspace (RT_JOB_HISTORY). DD_LIMIT when the job queue is full.
dd_status rt_git_history(void);

// RT_JOB_HISTORY: a histories block has arrived. A result with a stale generation is dropped; the block is freed either way.
void rt_git_job_done(rt_ticket ticket, const dd_block* result);

// Forgets the histories, on a folder change.
void rt_git_reset(void);

#endif
