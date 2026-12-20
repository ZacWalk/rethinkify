// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.6, 3.1, 3.2 and 3.3), with the
// accessors WP3, WP4, WP5 and WP10 consume. Names that other packages hold are kept.

// Purpose: the review model (review_model.cpp and the model side of app_review.cpp). The changed files become entries, each in
// one group (needs eyes, skim or reviewed), with its priority, findings and dependencies; the notes the user wrote; the checkpoint
// of the reviewed state; and the review prompt. RT_JOB_REVIEW builds the model from rt_reviewinputs' snapshot and rt_signals; the
// model is one packed block (magic RREV) per generation, immutable once delivered. Its UI is rt_queue's; its own actions are in
// RT_ACT_REVIEW's range after the queue.

#ifndef RT_REVIEW_H
#define RT_REVIEW_H

#include "rt_base.h"

#include "rt_job.h"
#include "rt_signals.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The group an entry is in (review_model.h's group). Marked reviewed, as its text is now, it is reviewed whatever it found.
typedef enum rt_review_group
{
	RT_REVIEW_NEEDS_EYES = 0, // the review found something to look at
	RT_REVIEW_SKIM,           // changed, with nothing found
	RT_REVIEW_REVIEWED,       // marked reviewed, as the text is now
	RT_REVIEW_GROUP_COUNT,
} rt_review_group;

// The queue's header text for a group (review_model.cpp's group_name). Static text.
dd_string rt_review_group_name(rt_review_group group);

// One entry as the Review queue draws it. Its strings lie in the review block, valid until the review's next generation. The
// group is computed at the call, with the reviewed marks then.
typedef struct rt_review_entry_view
{
	dd_string path;     // absolute, as the candidate gave it: the key rt_review_contains takes
	dd_string rel_path; // from the workspace's root, '/' separated
	dd_string repo_name;
	rt_review_group group;
	int32_t priority;
	rt_signal_level worst; // the highest finding level; info when none
	int32_t warnings;      // the counts behind the marks
	int32_t cautions;
	int32_t finding_count; // warnings + cautions
	int32_t added_lines;
	int32_t removed_lines;
	int32_t complexity_delta;
	bool is_new;
	bool is_deleted;
	bool is_binary;
} rt_review_entry_view;

// One finding of an entry: its signal, with every field the signal has (signal.line is 0-based, -1 for the file as a whole).
// rt_signal_message_line(&view.signal, arena, &out) gives the line a view shows over it.
typedef struct rt_review_finding_view
{
	rt_signal signal;
} rt_review_finding_view;

// A reviewed mark: the file's path key, and the text it was marked with. A mark lapses when the file's text changes again.
typedef struct rt_review_mark
{
	dd_string key;
	uint64_t text_hash;
} rt_review_mark;

// The review state (rt_app.review): the newest model block and when the next review is due, with the reviewed marks.
typedef struct rt_review_state
{
	const dd_block* block; // the packed RREV model of the newest review; null until one lands
	size_t entry_count;
	uint32_t generation;  // the newest review requested; a result with another generation is dropped
	uint64_t due_ms;      // when the debounce ends; zero when no review is pending
	bool running;         // a RT_JOB_REVIEW job is out
	dd_arena marks_arena; // the marks' keys, growable
	rt_review_mark* marks;
	size_t mark_count;
	size_t mark_cap;
} rt_review_state;

// A note the user writes on a line, for the agent (review_model.h's note). Its strings lie in the notes arena.
typedef struct rt_note
{
	uint32_t id;
	dd_string path; // the absolute path
	dd_string rel_path;
	int32_t line; // 0-based; -1 for the file
	dd_string text;
	dd_string context; // the line's text when the note was written, which the prompt quotes
} rt_note;

// The notes state (rt_app.notes): the notes the user wrote, in their own arena.
typedef struct rt_notes_state
{
	dd_arena arena; // the notes' text and their records, growable
	rt_note* items;
	size_t count;
	size_t cap;
	uint32_t next_id; // the id the next note takes
} rt_notes_state;

// The checkpoint state (rt_app.checkpoint): the checkpoint block read by RT_JOB_CHECKPOINT, counted; null when none is set.
// WP5 reads its block on the UI thread through this input.
typedef struct rt_checkpoint_state
{
	rt_input* input;
	uint32_t generation;
	bool running; // a RT_JOB_CHECKPOINT job is out
} rt_checkpoint_state;

// Starts the review (RT_JOB_REVIEW) from the candidates' snapshot. DD_LIMIT when the job queue is full.
dd_status rt_review_build(void);

// Restarts the review's debounce (RT_ACT_SHELL_TIMER_REVIEW); a change in the workspace calls it, and so does a dependency
// verdict's arrival.
void rt_review_restart(void);

// Drops the old workspace's review and notes, and invalidates any results still on their way.
void rt_review_reset_workspace(void);

// UI thread: the review timer fired (polled every RT_REVIEW_TICK_MS). Starts rt_review_build once the delay has passed.
void rt_review_timer(void);

// RT_JOB_REVIEW: the model has arrived. A result with a stale generation is dropped; the block is freed either way.
void rt_review_job_done(rt_ticket ticket, const dd_block* result);

// The group of entry, or RT_REVIEW_SKIM for an entry out of range.
rt_review_group rt_review_group_of(size_t entry);

// The number of entries, and the entry at index in the model's order (most in need of eyes first). False when index is out of
// range.
size_t rt_review_entry_count(void);
bool rt_review_entry_at(size_t index, rt_review_entry_view* out);
// The entry at path (the match rt_review_contains makes), as rt_review_entry_at gives it. False when path is not an entry.
bool rt_review_entry_of(dd_string path, rt_review_entry_view* out);

// The findings of the entry at path, every level, in report order (severity, then line). Returns the total; writes at most cap of
// them into out, which may be null when cap is 0. Zero when path is not an entry.
size_t rt_review_findings_of(dd_string path, rt_review_finding_view* out, size_t cap);
// The function changes of the entry at path, in order. Returns the total; writes at most cap into out (null when cap is 0).
size_t rt_review_functions_of(dd_string path, rt_function_change* out, size_t cap);
/* Lines the review added or changed since its baseline, until the next review result. */
rt_range_view rt_review_added_ranges(dd_string path);

// Whether path is an entry of the review (the match review_entry(path) makes).
bool rt_review_contains(dd_string path);

// Writes the review prompt for the notes and findings into arena (byte-identical to the C++ prompt, rd-review section 2.6). The
// baseline is what the changes are since: "HEAD", or the checkpoint's label (rt_review_baseline_label).
dd_status rt_review_prompt(dd_arena* arena, dd_string* prompt);

// Writes the label of the baseline for the prompt's first sentence: "HEAD", "the checkpoint at HH:MM" for a checkpoint set today,
// or "the checkpoint on Ddd HH:MM" for an earlier one, in local time.
dd_status rt_review_baseline_label(dd_arena* arena, dd_string* label);

// The reviewed marks: whether path is marked reviewed as its text is now, and marking or unmarking it.
bool rt_review_is_reviewed(dd_string path);
dd_status rt_review_set_reviewed(dd_string path, bool reviewed);

// Starts RT_JOB_CHECKPOINT, which lists the untracked folders the draft names and reads the texts a checkpoint keeps. The
// "set checkpoint" action calls it, with the draft rt_review_checkpoint_save builds.
dd_status rt_review_checkpoint(void);

// The "set checkpoint" action: copies each repository's HEAD and the paths its status names, then starts
// rt_review_checkpoint. It lists no folder and reads no file.
dd_status rt_review_checkpoint_save(void);

// RT_JOB_CHECKPOINT: the checkpoint block has arrived. A result with a stale generation is dropped; the block is freed either way.
void rt_review_checkpoint_job_done(rt_ticket ticket, const dd_block* result);

// Clears the review checkpoint: the review shows the changes against HEAD again.
dd_status rt_review_checkpoint_clear(void);

// True when a review checkpoint is set (C++'s checkpoint has a value).
bool rt_review_has_checkpoint(void);

// The readers of a checkpoint block, which WP5 uses on the worker and WP4 on the UI thread through the state. A repository's HEAD
// is kept by its path, with '/' between its parts. A kept file can be present (even with empty text) or absent at the
// checkpoint. The lookup returns false only when the checkpoint did not record that path.
bool rt_review_checkpoint_head(const dd_block* checkpoint, dd_string repo_path, dd_string* head);
size_t rt_review_kept_count(const dd_block* checkpoint);
bool rt_review_kept_at(const dd_block* checkpoint, size_t index, dd_string* key);
bool rt_review_kept_text(const dd_block* checkpoint, dd_string path, dd_string* text, bool* exists);
// The path key of path: '/' between its parts (review_model.cpp's path_key). Written into arena when a copy is needed.
dd_status rt_review_path_key(dd_arena* arena, dd_string path, dd_string* key);
// The UI thread's readers over the state's checkpoint (WP4's Changes baseline).
bool rt_review_checkpoint_text(dd_string path, dd_string* text);
bool rt_review_checkpoint_head_of(dd_string repo, dd_string* oid);

// Adds a note on the zero-based line of path with text, optionally returning its id. The prompt quotes the line from
// the open document, including unsaved edits; a file not open or a line not present has no quoted context.
dd_status rt_review_note_add(dd_string path, int32_t line, dd_string text, uint32_t* id);

// Removes the note with id; false when there is none.
bool rt_review_note_remove(uint32_t id);

// Removes every note.
void rt_review_clear_notes(void);

// True when the review has a finding to step through: an entry that needs eyes and is not marked reviewed. The steps
// through the findings and Mark Reviewed and Next are the queue's (rt_queue.h), since they move what the window shows.
bool rt_review_has_findings(void);

// Frees the review's blocks, notes, marks and checkpoint. Called at shutdown, after rt_jobs_stop, since no delivery reaches a
// module then: the references the module retained for its jobs are released here.
void rt_review_stop(void);

#endif
