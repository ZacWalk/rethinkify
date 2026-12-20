// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the review's input (app_review.cpp's read side). The UI thread takes a snapshot of the review's candidates - their
// paths, their current text and their baseline source (HEAD or the checkpoint) - and the worker reads the baselines and the
// cross-file queries inside RT_JOB_REVIEW. The review model never reads the window's state.

#ifndef RT_REVIEWINPUTS_H
#define RT_REVIEWINPUTS_H

#include "rt_base.h"

#include "rt_job.h"

#include <stdint.h>

// The review inputs state (rt_app.reviewinputs): the snapshot of the newest review, retained while its job runs.
typedef struct rt_reviewinputs_state
{
	rt_input snapshot;   // the candidates' input snapshot; released when the review's job is taken
	uint32_t generation; // the newest snapshot taken
} rt_reviewinputs_state;

// The most untracked files the review adds from one repository's untracked folders (app_review.cpp's max_untracked_listed).
// The candidate, text and checkpoint limits are RT_REVIEW_CANDIDATES_MAX, RT_REVIEW_TEXT_MAX (rt_base.h).
enum
{
	RT_REVIEW_UNTRACKED_MAX = 300,
};

// One file the review reads. Its strings lie in the job's scratch arena, or in the snapshot block the job holds.
typedef struct rt_review_candidate
{
	dd_string path;      // the file's absolute path
	dd_string rel_path;  // from the workspace's root, with '/'
	dd_string repo_name; // the repository's name, as the tree shows it
	uint32_t code;       // git's letter (M, A, D, R, C, T or U); a space for a file a commit or the checkpoint named
	bool has_baseline;   // the file had a text at its baseline: the checkpoint's kept text, or git's at the rev
	dd_string baseline;  // that text
	bool has_current;    // the file could be read
	dd_string current;   // its text on disk now; empty when too_large
	bool too_large;      // a text is over RT_REVIEW_TEXT_MAX
} rt_review_candidate;

// The review's inputs, filled by rt_reviewinputs_collect: the candidates in repository order, each repository's paths sorted by
// path, at most RT_REVIEW_CANDIDATES_MAX of them; the workspace's root; and the include folders a configure named.
typedef struct rt_review_inputs
{
	dd_string root;
	const dd_string* include_dirs;
	size_t include_count;
	const rt_review_candidate* candidates;
	size_t count;
} rt_review_inputs;

// One repository as the snapshot records it. Its paths are repository-relative, with '/'. A status path ending in '/' is an
// untracked folder, which the collect lists.
typedef struct rt_review_snapshot_repo
{
	dd_string name;
	dd_string path;         // the repository's folder
	dd_string rev;          // the rev a baseline is read at: the checkpoint's head, or HEAD
	const dd_string* files; // status paths
	const uint32_t* codes;  // their git letters
	size_t file_count;
	const dd_string* committed; // paths the commits since the checkpoint touched
	size_t committed_count;
	const dd_string* kept; // paths the checkpoint kept the text of
	size_t kept_count;
} rt_review_snapshot_repo;

// What rt_reviewinputs_pack packs into a snapshot block.
typedef struct rt_review_snapshot_draft
{
	dd_string root;
	dd_string git; // the git executable at the time of the snapshot
	const dd_string* include_dirs;
	size_t include_count;
	const rt_review_snapshot_repo* repos;
	size_t repo_count;
} rt_review_snapshot_draft;

// UI thread: takes the snapshot of the review's candidates into out (rt_input_init). It reads the workspace's repositories and
// their status, the commits since the checkpoint, and the checkpoint (rt_state()->checkpoint.input, null when none). The
// review job holds it while it runs.
dd_status rt_reviewinputs_snapshot(rt_input* out);

// UI thread, and the tests: packs a snapshot of the repositories draft describes into out (rt_input_init).
dd_status rt_reviewinputs_pack(const rt_review_snapshot_draft* draft, rt_input* out);

// Worker, inside RT_JOB_REVIEW: lists the untracked folders, sorts and dedupes each repository's paths, applies the budgets, and
// reads each candidate's baseline (the checkpoint's kept text, else git at the repository's rev) and current text into scratch.
// checkpoint is the review checkpoint's block, or null when none is set, and must outlive the call. Scratch is restored by the
// caller, after the job's result is delivered.
dd_status rt_reviewinputs_collect(const dd_block* snapshot, const dd_block* checkpoint, dd_arena* scratch,
                                  rt_review_inputs* out);

#endif
