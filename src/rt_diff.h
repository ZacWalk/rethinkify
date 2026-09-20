// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The contract drafted by the design owner (rethinkify-design.md, sections 2.1 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: Myers' line diff and the side-by-side model the diff view draws (diff.cpp, view_diff.cpp). The model is a packed
// list of rows, each pairing a line of the baseline with a line of the working text, or a filler, in one arena.

#ifndef RT_DIFF_H
#define RT_DIFF_H

#include "rt_base.h"

#include <stddef.h>
#include <stdint.h>

// One row of the side-by-side model. left and right are 0-based lines, or -1 for the filler on that side. kind is one of
// RT_DIFF_SAME, RT_DIFF_CHANGED, RT_DIFF_ADDED and RT_DIFF_REMOVED.
enum
{
	RT_DIFF_SAME = 0,
	RT_DIFF_CHANGED = 1,
	RT_DIFF_ADDED = 2,
	RT_DIFF_REMOVED = 3,
};

typedef struct rt_diff_row
{
	int32_t left;
	int32_t right;
	uint8_t kind;
} rt_diff_row;

// A run of rows: the model the view reads, in the arena it was made in.
typedef struct rt_diff_rows
{
	const rt_diff_row* p;
	size_t len;
} rt_diff_rows;

// The diff state (rt_app.diff): the rows of the Changes view's model, how many change runs they hold, the run the change
// cursor is at (an index into the change starts), and the row the list's cursor is on. Both cursors are RT_DIFF_NO_CHANGE
// (SIZE_MAX) when they are on none.
#define RT_DIFF_NO_CHANGE SIZE_MAX
typedef struct rt_diff_state
{
	rt_diff_rows rows;
	size_t change_count;
	size_t current_change;
	size_t cursor_row;
} rt_diff_state;

// One step of a line diff: a line kept, removed from the baseline, or added in the working text. before and after are
// 0-based lines, or -1 for the side the step does not have.
typedef struct rt_diff_edit
{
	uint8_t kind; // RT_DIFF_SAME, RT_DIFF_REMOVED or RT_DIFF_ADDED
	int32_t before;
	int32_t after;
} rt_diff_edit;

// The steps of a diff, in order, in the arena they were made in.
typedef struct rt_diff_edits
{
	const rt_diff_edit* p;
	size_t len;
} rt_diff_edits;

// Myers' line diff of before and after. A text's lines are the bytes between its line feeds, with one carriage return
// before a feed dropped; a final feed ends the last line rather than starting another, so "a\n" is one line and "" none.
// The steps are written to out, in order, the common prefix and suffix included; storage comes from arena.
dd_status rt_diff_lines(dd_arena* arena, dd_string before, dd_string after, rt_diff_edits* out);

// The side-by-side model of before and after, in arena. Rows are in order; a change is a run of removed and added lines.
dd_status rt_diff_side_by_side(dd_arena* arena, dd_string before, dd_string after, rt_diff_rows* out);

// rt_diff_side_by_side with max_edits in place of RT_DIFF_MAX_EDITS: the same algorithm, for a caller that bounds it.
dd_status rt_diff_side_by_side_max(dd_arena* arena, dd_string before, dd_string after, size_t max_edits,
                                   rt_diff_rows* out);

// The side-by-side model of two sequences of line ids, in arena: the rows rt_diff_side_by_side gives for lines whose
// texts are the ids' texts, the same order, kinds and indices, with RT_DIFF_MAX_EDITS. Two entries are the same line
// exactly when their ids are equal (review_signals.cpp interns each line's text to an id and diffs the ids).
dd_status rt_diff_side_by_side_keys(dd_arena* arena, dd_view_u32 before, dd_view_u32 after, rt_diff_rows* out);

// The most edits Myers' algorithm looks for (diff.h's max_edits). Beyond it the rows show every line of before as removed
// and every line of after as added, which is what the C++ program does.
enum
{
	RT_DIFF_MAX_EDITS = 2000,
};

// What two changed lines share, as bytes: at the start and at the end, ending at a character, so that a view marks the
// middle, which is what changed.
typedef struct rt_diff_ends
{
	size_t prefix;
	size_t suffix;
} rt_diff_ends;

rt_diff_ends rt_diff_common_ends(dd_string a, dd_string b);

// The lines of text as the diff splits it: views of text, one for each line, in arena. A line feed ends a line and a carriage
// return before it is not part of the line; a final line feed ends the last line rather than starting another.
dd_status rt_diff_split(dd_arena* arena, dd_string text, const dd_string** lines, size_t* count);

// The number of runs of changed rows (where each change starts), in rows.
size_t rt_diff_change_count(rt_diff_rows rows);

// Writes the index of the first row of each run of changed rows to out, at most cap of them, and returns the number of
// runs. A run is a row that is not the same after one that is the same, or the first row.
size_t rt_diff_change_starts(rt_diff_rows rows, size_t* out, size_t cap);

#endif
