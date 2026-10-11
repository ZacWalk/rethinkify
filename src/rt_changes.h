// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: Changes - a file against its baseline, which is HEAD, the checkpoint or the disk (app_changes.cpp). It keeps the
// baseline as an input snapshot of its job, the diff's generation, and steps through the changes and the changed files.

#ifndef RT_CHANGES_H
#define RT_CHANGES_H

#include "rt_base.h"

#include "rt_job.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The packed result of an RT_JOB_CHANGES run (magic RCHG): the side-by-side rows, both sides' lines and where each change
// starts. Its refs resolve against the block, which the UI thread keeps while it is the current result.
typedef struct rt_changes_model
{
	dd_block block;  // the header, first in the block
	dd_ref path;     // the file's path, as the run was started with
	dd_span rows;    // rt_diff_row records
	dd_span changes; // uint32_t records: the first row of each change
	dd_span left;    // dd_ref records: each baseline line, without its line break
	dd_span right;   // dd_ref records: each working line, without its line break
	dd_span keys;    // uint64_t records: each row's key in the list (its index plus one)
	uint32_t row_count;
	uint32_t change_count;
	uint32_t left_count;
	uint32_t right_count;
	uint32_t added;   // the rows that add or change a line of the working text (C++ diff_model::added)
	uint32_t removed; // the rows that remove or change a line of the baseline (C++ diff_model::removed)
	uint32_t flags;   // RT_CHANGES_* flags
	uint32_t against; // RT_CHANGES_AGAINST_*: what the rows are compared with
} rt_changes_model;

enum
{
	RT_CHANGES_HEAD_MISSING = 1u << 0, // the baseline is missing: the file is not in HEAD, or it is gone from the disk
	RT_CHANGES_UNSAVED = 1u << 1,      // the working text has edits that are not saved
	RT_CHANGES_GIT_FAILED = 1u << 2,   // git could not read the baseline: the result has no rows
	RT_CHANGES_WORKING_MISSING = 1u << 3,   // the working file was deleted
	RT_CHANGES_BASELINE_NOT_TEXT = 1u << 4, // a deleted file's baseline is not UTF-8 text
};

enum
{
	RT_CHANGES_AGAINST_HEAD = 0,   // HEAD, when no checkpoint is kept
	RT_CHANGES_AGAINST_CHECKPOINT, // the checkpoint's text, or what git had at its commit
	RT_CHANGES_AGAINST_DISK,       // the file on disk
};

// One RT_JOB_CHANGES run from its start until its take: the request it reads, whose one reference the job holds.
typedef struct rt_changes_run
{
	rt_input input;      // the request block (RCHI), released by rt_job_take
	uint32_t generation; // the ticket's generation
	bool used;           // started and not yet taken
} rt_changes_run;

// The change the cursor goes to when a file's changes arrive.
typedef enum rt_changes_landing
{
	RT_CHANGES_LAND_NONE, // the cursor stays where the view puts it
	RT_CHANGES_LAND_FIRST,
	RT_CHANGES_LAND_LAST,
	RT_CHANGES_LAND_AFTER,  // the first change at landing_line or after it, else the last
	RT_CHANGES_LAND_BEFORE, // the last change that begins before landing_line, else the first
} rt_changes_landing;

// The Changes state (rt_app.changes): the file, the view's flags, the newest run and the current result. Run n is kept in
// slot n % RT_JOB_QUEUE_MAX; a slot is reused only after its take, since the job queue bounds the runs not yet taken.
typedef struct rt_changes_state
{
	dd_arena text; // the path the changes are of, copied; growable, restored to text_mark for a new path
	dd_arena_mark text_mark;
	dd_string path;    // a view into text; empty for none
	dd_arena scratch;  // the job's scratch: used by the strand alone, and restored after each run
	dd_arena proc;     // rt_proc_run's scratch
	dd_arena build;    // the UI thread's scratch for a request and a message, restored after each use
	bool shown;        // the Changes view is the document pane
	bool against_disk; // the baseline is the disk file (else HEAD or the checkpoint)
	bool automatic;    // follows the active document, independent of the review checkpoint
	bool timer;
	uint64_t revision;          // buffer revision requested for the automatic comparison
	bool pending;               // the file is not read yet: the run waits for its load
	rt_changes_landing landing; // where the cursor goes once the shown file's changes arrive
	int32_t landing_line;       // 0-based, of the working text
	uint32_t generation;        // the newest run started; zero when none is wanted (Changes is closed)
	uint32_t started;           // runs accepted so far
	rt_input model;             // shared by the source gutter and both diff layouts
	rt_changes_run runs[RT_JOB_QUEUE_MAX];
} rt_changes_state;

// What one run reads: the UI thread gives it to RT_JOB_CHANGES as a request block (magic RCHI), and rt_changes_compute works
// from that block alone, on a worker. Each string is copied into the block.
typedef struct rt_changes_input
{
	dd_string path;       // the file the changes are of
	dd_string repo;       // the repository's folder, which holds the file; empty when none
	dd_string relative;   // the file's path inside the repository, with '/' separators
	dd_string git;        // the git executable
	dd_string rev;        // the revision the baseline is read at: HEAD, or the commit the checkpoint kept
	dd_string checkpoint; // the text the checkpoint kept for the file; empty when it kept none
	bool has_checkpoint_text;
	bool has_checkpoint;  // a checkpoint is set: the baseline is named "the checkpoint"
	bool against_disk;    // the baseline is the file on disk
	bool unsaved;         // the working text has edits that are not saved
	bool working_missing; // there is no working file, so the right side is empty
	dd_string working;    // the working text: every line followed by its line feed
} rt_changes_input;

// Packs in into a request block (magic RCHI), which the caller owns until it hands it to a run. Null when refused.
dd_status rt_changes_pack_input(const rt_changes_input* in, const dd_block** out);

// Makes the result of a request block: the baseline from git (through the seam run_process), the checkpoint's text or the
// file on disk, the side-by-side rows and the lines of both sides, packed as an rt_changes_model (magic RCHG). It reads only
// its input and writes only the two arenas: scratch holds the work, and proc is the scratch that rt_proc_run restores when
// it returns, so it must not hold anything the work keeps. A worker may run it. The result is the caller's to free.
dd_status rt_changes_compute(dd_arena* scratch, dd_arena* proc, const dd_block* input, const dd_block** out);

// Shows the changes of path against HEAD, the checkpoint, or the disk when against_disk (C++ show_changes and
// show_disk_changes). A deleted file has an empty right side; otherwise the run starts when the document is read.
dd_status rt_changes_show(dd_string path, bool against_disk);

// Shows the changes of path against HEAD or the checkpoint, and puts the cursor on the change landing names as soon as they
// are known, with the keyboard in the comparison. line (0-based) is what AFTER and BEFORE go by.
dd_status rt_changes_show_at(dd_string path, rt_changes_landing landing, int32_t line);

// True while the shown file's changes are awaited and the cursor has a change to go to.
bool rt_changes_landing_pending(void);
bool rt_changes_can_show_git(dd_string path);

// Whether the active document's changes can be shown: not when it is binary, UTF-16 or read in part.
bool rt_changes_document_has(void);
void rt_changes_sync_document(void);
void rt_changes_timer(void);
void rt_changes_set_markers(bool markers);

// How the active document's changes show: marks in the source's margin, or one of the two diffs.
typedef enum rt_changes_layout_id
{
	RT_CHANGES_MARKERS,
	RT_CHANGES_INLINE,
	RT_CHANGES_SIDE_BY_SIDE,
} rt_changes_layout_id;
rt_changes_layout_id rt_changes_layout(void);

// Keeps the layout in the settings and shows the document in it; a diff leaves Edit for Read.
void rt_changes_set_layout(rt_changes_layout_id layout);

// False where no layout applies: the history, a folder's list, and a file with nothing to compare.
bool rt_changes_layout_available(void);

// Starts an RT_JOB_CHANGES run for the shown file: its working text and its baseline's source. It waits for the file's
// load when the file is not read yet (rt_changes_pending), and WP2 and WP5 call it again when the file or the repository
// changes.
dd_status rt_changes_refresh(void);

// Steps the diff's cursor to the next (forward) or previous change of the shown file, and gives the diff the keyboard. Past
// either end it wraps when wrap is set, else it stays and answers false, as it does when Changes is not shown or the file has
// no change. The step across files is the queue's (rt_queue_step_change).
bool rt_changes_step(bool forward, bool wrap);

// RT_JOB_CHANGES, on the UI thread, for each delivery oldest first (rt_job_take has released the run's input). A result
// whose generation is not the newest, or whose Changes is closed, is freed with ld_block_free; the newest becomes the
// current result, retained until it is replaced or Changes closes.
void rt_changes_job_done(rt_ticket ticket, const dd_block* result);

// Opens the working line of the row (0-based) of the current result, and Changes gives way to the editor (C++
// on_open_line): Enter or a double click in the diff view.
void rt_changes_open_row(size_t row);

// Closes Changes: the document pane returns to the active document, and the current result is released.
void rt_changes_close(void);

// True while Changes is the document pane (rt_chrome_document_pane builds the diff view then).
bool rt_changes_shown(void);

// The file Changes shows; empty when none.
dd_string rt_changes_path(void);

// The file on screen: the one Changes shows, which may be deleted, else the document. Empty when neither shows one.
dd_string rt_changes_file_shown(void);

// The current result for the shown file, or null when none has arrived yet.
const rt_changes_model* rt_changes_current(void);

// True while the shown file waits for its text to be read.
bool rt_changes_pending(void);

// Frees the Changes state at exit, after the jobs have stopped (they release the runs' requests): the current result and
// the arenas. Changes is then closed, and its arenas are made again on the next use.
void rt_changes_free(void);

#endif
