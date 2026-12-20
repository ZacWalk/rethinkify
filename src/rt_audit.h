// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The contract drafted by the design owner (rethinkify-design.md, sections 3.1 and 5). The owner refines this header
// and keeps its functions; a change to one is asked of the design owner first.

// Purpose: /audit and /audit-json (review_audit.cpp): the review run over each repository's recent commits, each read against
// its first parent, and the report /audit makes of it - the findings by kind, every warning, the most complex functions
// written and a few cautions of each kind, commit by commit - or the JSON lines of the same findings. These are console modes:
// the text they produce is written by rt_cli.

#ifndef RT_AUDIT_H
#define RT_AUDIT_H

#include "rt_base.h"

#include "rt_git.h"
#include "rt_review_model.h"
#include "rt_signals.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Writes the audit report of the workspace's recent commits into arena, as text (json false) or as JSON lines (json true):
// rt_audit_run_with with thirty commits and no since date.
dd_status rt_audit_run(bool json, dd_arena* arena, dd_string* report);

// What the audit modes read from their arguments: the newest commits of each repository reviewed (thirty when zero), and the
// date git log's --since is given (empty for none).
typedef struct rt_audit_options
{
	uint32_t commits;
	dd_string since;
} rt_audit_options;

// Reviews the recent commits of the workspace's git repositories (rt_workspace_scan made the table) and writes the report
// into arena. DD_NOT_FOUND when git is not on the PATH.
dd_status rt_audit_run_with(const rt_audit_options* options, bool json, dd_arena* arena, dd_string* report);

// ---- The review over history (review_commits), for the run and the tests ------------------------------------------------

// The limits of a run (review::audit_limits).
typedef struct rt_audit_limits
{
	uint32_t max_commits;          // 30
	uint32_t max_files_per_commit; // 40
	uint64_t max_file_bytes;       // 512 KiB: a larger text is reviewed as too large to read
} rt_audit_limits;

rt_audit_limits rt_audit_default_limits(void);

// Reads the text of path at rev ("<hash>" or "<hash>^"), made in arena. False where there is no such file. A text over
// max_bytes may be left unread: too_large is then true and the text empty.
typedef bool rt_audit_read_fn(void* ctx, dd_string rev, dd_string path, uint64_t max_bytes, dd_arena* arena,
                              dd_string* text, bool* too_large);

// What a commit's review may ask beyond the commit's own texts (review::audit_context). It does not ask whether an include
// resolves: a sibling library's headers then are not its headers now.
typedef struct rt_audit_context
{
	dd_view_string roots;                 // commits with no parent, full or abbreviated: passed over
	rt_signal_paths_fn tests_referencing; // test files in the workspace today that name an identifier; null for none
	void* tests_ctx;
} rt_audit_context;

// One commit's review (review::commit_review). Its strings and its model lie in the arena the review was made in.
typedef struct rt_commit_review
{
	dd_string repository;
	dd_string hash;
	dd_string author;
	dd_string subject;
	uint32_t day;
	rev_model result;
} rt_commit_review;

// The reviews of a run, newest first within each repository; grown in the arena the reviews are made in.
typedef struct rt_audit_reviews
{
	rt_commit_review* p;
	size_t len;
	size_t cap;
} rt_audit_reviews;

// Reviews the newest commits of a repository's history, each against its first parent, reading texts through read, and adds
// them to reviews: a file the commit added has no baseline, and one it deleted no current text. ctx may be null.
dd_status rt_audit_review_commits(const dd_block* histories, const rt_git_repo_info* repo, rt_audit_read_fn* read,
                                  void* read_ctx, const rt_audit_limits* lim, const rt_audit_context* ctx,
                                  dd_arena* arena, rt_audit_reviews* reviews);

// What /audit prints (audit_markdown): the findings by kind, every warning but complexity's, the most complex functions the
// commits wrote, and a few cautions of each kind, commit by commit. Written into arena.
dd_status rt_audit_markdown(const rt_commit_review* reviews, size_t count, dd_string folder, size_t repositories,
                            double seconds, dd_arena* arena, dd_string* out);

// Every finding a line of JSON (audit_json_lines): repository, commit, its day, author and subject, path, line, kind,
// severity, symbol, message and evidence. Written into arena.
dd_status rt_audit_json_lines(const rt_commit_review* reviews, size_t count, dd_arena* arena, dd_string* out);

#endif
