// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The contract drafted by the design owner (rethinkify-design.md, sections 2.6, 3.1 and 5), refined by WP9: the
// signals are views into the analysis arena, and the cross-file queries are callbacks the review job supplies.

// Purpose: the review signals (review_signals.cpp): the scanner, the line comparison, the function pairing, the checks, the
// clone finder and the moved tests, for one file and for a whole change. Each text is scanned once and parsed once per
// analysis. The internal parts (rt_sig_scan.c, rt_sig_checks.c, rt_sig_clone.c) and rt_sig_internal.h belong to this
// package and are not included elsewhere.

#ifndef RT_SIGNALS_H
#define RT_SIGNALS_H

#include "rt_base.h"

#include "rt_code.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// How serious a signal is (review_signals.h's level).
typedef enum rt_signal_level
{
	RT_SIGNAL_INFO = 0,
	RT_SIGNAL_CAUTION,
	RT_SIGNAL_WARNING,
} rt_signal_level;
enum
{
	RT_SIGNAL_LEVEL_COUNT = RT_SIGNAL_WARNING + 1,
};

// The 28 kinds of signal, in the order of review_signals.h's signal_kind.
typedef enum rt_signal_kind
{
	RT_SIG_COMPLEXITY_UP = 0,
	RT_SIG_COMPLEX_FUNCTION,
	RT_SIG_LONG_FUNCTION,
	RT_SIG_DEEP_NESTING,
	RT_SIG_HOLLOWED_BODY,
	RT_SIG_ASSERTIONS_REMOVED,
	RT_SIG_TEST_SKIPPED,
	RT_SIG_MATCHER_LOOSENED,
	RT_SIG_EXPECTATION_EDITED,
	RT_SIG_TEST_SPECIAL_CASE,
	RT_SIG_ASSERTION_FREE_TEST,
	RT_SIG_MOCK_HEAVY_TEST,
	RT_SIG_TEST_DELETED,
	RT_SIG_ERROR_SWALLOWED,
	RT_SIG_SUPPRESSION_ADDED,
	RT_SIG_STUB_ADDED,
	RT_SIG_TODO_ADDED,
	RT_SIG_SECRET_ADDED,
	RT_SIG_HARDCODED_VALUE,
	RT_SIG_NARRATION_COMMENTS,
	RT_SIG_NAMING_DRIFT,
	RT_SIG_IMPORT_UNRESOLVED,
	RT_SIG_CODE_COPIED,
	RT_SIG_CODE_MOVED,
	RT_SIG_UNTESTED_CHANGE,
	RT_SIG_LARGE_CHANGE,
	RT_SIG_DEPENDENCY_ADDED,
	RT_SIG_DEPENDENCY_UNVERIFIED,
} rt_signal_kind;
enum
{
	RT_SIGNAL_KIND_COUNT = RT_SIG_DEPENDENCY_UNVERIFIED + 1,
};

// The longest evidence a signal keeps, in bytes (review_signals.h: at most 120 bytes).
enum
{
	RT_SIGNAL_EVIDENCE_MAX = 120,
};

// One finding. Its text lies in the analysis arena, valid until that arena is restored.
typedef struct rt_signal
{
	rt_signal_kind kind;
	rt_signal_level level;
	int32_t line;         // 0-based line in the current text; -1 for the file as a whole
	int32_t other_line;   // code_copied and code_moved: the other place's line, 0-based; -1 for none
	dd_string symbol;     // the function concerned, when there is one; empty otherwise
	dd_string message;    // short human text, e.g. "build_dsm complexity 12 -> 41"
	dd_string evidence;   // the matched source text, trimmed, at most RT_SIGNAL_EVIDENCE_MAX bytes
	dd_string other_path; // code_copied and code_moved: the other place's path, as the inputs give it
} rt_signal;

// The thresholds of the checks (review_signals.h's limits).
typedef struct rt_signal_limits
{
	int32_t complexity;         // a function over this is complex
	int32_t complexity_rise;    // a rise at least this large is reported
	int32_t function_lines;     // a function over this many lines is long
	int32_t nesting;            // a branch nested at least this deep is reported
	int32_t large_change_lines; // a file changed by more lines than this is reported as a large change
} rt_signal_limits;

// The limits the review uses (review_signals.h's defaults: 15, 5, 80, 4 and 400).
rt_signal_limits rt_signal_default_limits(void);

// A function's change: its name, scope and place in the current text (the baseline's for a removed one), with its
// complexity, nesting and line count before and after. -1 before means the function is new; -1 after, removed.
typedef struct rt_function_change
{
	dd_string name;
	dd_string scope;
	int32_t line;
	int32_t end_line;
	int32_t old_complexity;
	int32_t new_complexity;
	int32_t old_nesting;
	int32_t new_nesting;
	int32_t old_lines;
	int32_t new_lines;
} rt_function_change;

// A run of lines, 0-based and inclusive.
typedef struct rt_signal_view
{
	const rt_signal* p;
	size_t len;
} rt_signal_view;

typedef struct rt_function_view
{
	const rt_function_change* p;
	size_t len;
} rt_function_view;

// What the analysis says of one file. The signals are in severity order, then by line; the ranges are current-text runs of
// added and changed lines, and baseline-text runs of removed and changed ones.
typedef struct rt_file_report
{
	rt_function_view functions;
	rt_signal_view signals;
	int32_t added_lines;
	int32_t removed_lines;
	int32_t complexity_delta; // the sum of new minus old complexity over the functions
	rt_range_view added_ranges;
	rt_range_view removed_ranges;
} rt_file_report;

// One file of a change, as the review gives it. Its path is workspace-relative with '/' between its parts. An empty baseline
// is a new file, and an empty current text a deleted one.
typedef struct rt_signal_input
{
	dd_string path;
	dd_string baseline;
	dd_string current;
	bool is_new;
	bool is_deleted;
	bool is_test;     // the caller's classification, which the path also gives
	bool is_vendored; // generated, vendored or third-party: its lines are counted, never reviewed
} rt_signal_input;

// The cross-file callbacks. Each writes its answer into arena, valid until arena is restored.
typedef dd_status (*rt_signal_paths_fn)(void* ctx, dd_string text, dd_arena* arena, dd_view_string* out);
typedef bool (*rt_signal_exists_fn)(void* ctx, dd_string rel_path);
typedef bool (*rt_signal_read_fn)(void* ctx, dd_string rel_path, dd_arena* arena, dd_string* text);

// What the workspace answers for the checks that need other files. A null callback skips the check it serves.
typedef struct rt_signal_queries
{
	void* ctx;
	// Workspace-relative test files whose text names an identifier as a whole word (at most 20). Skips untested_change and
	// the move of a test by name.
	rt_signal_paths_fn tests_referencing;
	// Workspace-relative files whose current text contains a needle. Skips code_copied together with read_file.
	rt_signal_paths_fn files_containing;
	// Whether a workspace-relative path exists. Skips import_unresolved.
	rt_signal_exists_fn file_exists;
	// The current text of a workspace-relative file. Skips code_copied together with files_containing.
	rt_signal_read_fn read_file;
	// Whether untested_change is reported: a review of history, whose tests are today's, does not.
	bool report_untested;
	int32_t min_clone_lines;  // a copy or a move shorter than this is not reported (6)
	size_t max_clone_queries; // the files_containing queries a change may make (200)
} rt_signal_queries;

// What an analysis did, for the test that each text is scanned once and parsed once.
typedef struct rt_signal_work
{
	uint32_t scans;
	uint32_t parses;
} rt_signal_work;

// The stable snake_case name of a kind, for agents and the prompt (review_signals.cpp's kind_name), and why a reviewer should
// look, in a few words (why). Static text.
dd_string rt_signal_kind_name(rt_signal_kind kind);
dd_string rt_signal_why(rt_signal_kind kind);

// The line a view shows over a finding: how much it matters, what was found and why it needs a look (message_line), written
// into arena.
dd_status rt_signal_message_line(const rt_signal* signal, dd_arena* arena, dd_string* out);

// A text whose first lines say a tool wrote it: @generated, DO NOT EDIT and the like.
bool rt_signals_looks_generated(dd_string text);

// Analyses one file's change on its own: its own checks, not the whole change's. The report's views lie in arena.
dd_status rt_signals_analyse_file(const rt_signal_input* input, const rt_signal_limits* lim, dd_arena* arena,
                                  rt_signal_work* work, rt_file_report* out);

// Analyses a whole change: each file's own checks, then the copies, moves, untested changes, unresolved imports and large
// changes across the files. Each report is written to reports[i], and its views lie in arena. queries may be null, which
// skips every check that asks the workspace.
dd_status rt_signals_analyse_change(const rt_signal_input* inputs, size_t count, const rt_signal_queries* queries,
                                    const rt_signal_limits* lim, dd_arena* arena, rt_signal_work* work,
                                    rt_file_report* reports);

#endif
