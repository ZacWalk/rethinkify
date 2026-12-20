// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The diff cases of tests.cpp ("should line up two versions side by side"), and the cases of the line diff's own: its steps,
// the edit limit, the line ids that review signals diff, and the changed middle of a replaced line.

#include "rt_diff.h"

#include "rt_test_support.h"

#include <stdint.h>

// The rows as text, in the form the C++ test prints them: "0=0 1~1 2- +3", a kept, a changed, a removed and an added row.
static void add_number(ld_string_buf* b, int32_t value)
{
	ld_string_buf_add_u64(b, (uint64_t)value);
}

static dd_string rows_text(rt_test_run* run, rt_diff_rows rows)
{
	dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), 4096);
	ld_string_buf b = ld_string_buf_make(storage);
	for (size_t i = 0; i < rows.len; ++i)
	{
		const rt_diff_row row = rows.p[i];
		if (i != 0) ld_string_buf_add(&b, dd_string_cstr(" "));
		if (row.kind == RT_DIFF_SAME)
		{
			add_number(&b, row.left);
			ld_string_buf_add(&b, dd_string_cstr("="));
			add_number(&b, row.right);
		}
		else if (row.kind == RT_DIFF_CHANGED)
		{
			add_number(&b, row.left);
			ld_string_buf_add(&b, dd_string_cstr("~"));
			add_number(&b, row.right);
		}
		else if (row.kind == RT_DIFF_REMOVED)
		{
			add_number(&b, row.left);
			ld_string_buf_add(&b, dd_string_cstr("-"));
		}
		else
		{
			ld_string_buf_add(&b, dd_string_cstr("+"));
			add_number(&b, row.right);
		}
	}
	return ld_string_buf_text(&b);
}

// The rows of two texts, in the case's arena. False, with the failure recorded, when they could not be made.
static bool rows_of_texts(rt_test_run* run, const char* before, const char* after, size_t max_edits, rt_diff_rows* rows)
{
	const dd_string a = dd_string_cstr(before);
	const dd_string b = dd_string_cstr(after);
	const dd_status st = max_edits == RT_DIFF_MAX_EDITS
	                         ? rt_diff_side_by_side(rt_test_arena(run), a, b, rows)
	                         : rt_diff_side_by_side_max(rt_test_arena(run), a, b, max_edits, rows);
	if (st == DD_OK) return true;
	rt_test_expect_true(run, false, dd_string_cstr("the rows could not be made"));
	return false;
}

static void should_line_up_two_versions_side_by_side(rt_test_run* run)
{
	rt_diff_rows rows;
	if (!rows_of_texts(run, "a\nb\nc\nd\ne\n", "a\nB\nc\ne\nf\n", RT_DIFF_MAX_EDITS, &rows)) return;
	if (!rt_test_expect_equal_string(run, dd_string_cstr("0=0 1~1 2=2 3- 4=3 +4"), rows_text(run, rows),
	                                 dd_string_cstr("kept, replaced, removed and added")))
		return;

	size_t starts[8];
	const size_t count = rt_diff_change_starts(rows, starts, 8);
	if (!rt_test_expect_equal_size(run, 3, count, dd_string_cstr("the number of changes"))) return;
	if (!rt_test_expect_equal_size(run, 1, starts[0], dd_string_cstr("the first change starts at row 1"))) return;
	if (!rt_test_expect_equal_size(run, 3, starts[1], dd_string_cstr("the second change starts at row 3"))) return;
	rt_test_expect_equal_size(run, 5, starts[2], dd_string_cstr("the third change starts at row 5"));

	if (!rows_of_texts(run, "a\nb\nc\nd\ne\n", "a\nb\n", RT_DIFF_MAX_EDITS, &rows)) return;
	rt_test_expect_equal_string(run, dd_string_cstr("0=0 1=1 2- 3- 4-"), rows_text(run, rows),
	                            dd_string_cstr("what both start with is kept"));
}

static void should_show_a_replaced_block_as_replaced_past_the_edit_limit(rt_test_run* run)
{
	rt_diff_rows rows;
	if (!rows_of_texts(run, "x\ny", "p\nq\nr", 1, &rows)) return;
	rt_test_expect_equal_string(run, dd_string_cstr("0~0 1~1 +2"), rows_text(run, rows),
	                            dd_string_cstr("too different to align, all of one replaced by all of the other"));
}

static void should_keep_the_lines_both_texts_share_at_the_ends(rt_test_run* run)
{
	rt_diff_rows rows;
	if (!rows_of_texts(run, "a\nb\nc\n", "a\nX\nc\n", RT_DIFF_MAX_EDITS, &rows)) return;
	rt_test_expect_equal_string(run, dd_string_cstr("0=0 1~1 2=2"), rows_text(run, rows),
	                            dd_string_cstr("the first and last lines are kept, the middle one replaced"));
}

static void should_show_an_empty_side_as_all_added_or_removed(rt_test_run* run)
{
	rt_diff_rows rows;
	if (!rows_of_texts(run, "", "a\nb\n", RT_DIFF_MAX_EDITS, &rows)) return;
	if (!rt_test_expect_equal_string(run, dd_string_cstr("+0 +1"), rows_text(run, rows),
	                                 dd_string_cstr("an empty baseline adds every line")))
		return;
	if (!rows_of_texts(run, "a\n", "", RT_DIFF_MAX_EDITS, &rows)) return;
	rt_test_expect_equal_string(run, dd_string_cstr("0-"), rows_text(run, rows),
	                            dd_string_cstr("an empty working text removes every line"));
}

static void should_read_crlf_lines_as_their_lf_lines(rt_test_run* run)
{
	rt_diff_rows rows;
	if (!rows_of_texts(run, "a\r\nb\r\n", "a\nb\n", RT_DIFF_MAX_EDITS, &rows)) return;
	rt_test_expect_equal_string(run, dd_string_cstr("0=0 1=1"), rows_text(run, rows),
	                            dd_string_cstr("a carriage return before a line feed is not part of the line"));
}

static void should_step_through_a_line_diff_with_each_line_place(rt_test_run* run)
{
	rt_diff_edits edits;
	const dd_status st = rt_diff_lines(rt_test_arena(run), dd_string_cstr("a\nb\nc"), dd_string_cstr("a\nc\nd"), &edits);
	if (st != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the steps could not be made"));
		return;
	}
	if (!rt_test_expect_equal_size(run, 4, edits.len, dd_string_cstr("the number of steps"))) return;
	const rt_diff_edit* e = edits.p;
	rt_test_expect_true(run,
	                    e[0].kind == RT_DIFF_SAME && e[0].before == 0 && e[0].after == 0 &&
	                        e[1].kind == RT_DIFF_REMOVED && e[1].before == 1 && e[1].after == -1 &&
	                        e[2].kind == RT_DIFF_SAME && e[2].before == 2 && e[2].after == 1 &&
	                        e[3].kind == RT_DIFF_ADDED && e[3].before == -1 && e[3].after == 2,
	                    dd_string_cstr("kept a, removed b, kept c, added d, each with its line numbers"));
}

static void should_mark_only_the_changed_middle_of_a_line(rt_test_run* run)
{
	const rt_diff_ends ends = rt_diff_common_ends(dd_string_cstr("int two;"), dd_string_cstr("int deux;"));
	rt_test_expect_true(run, ends.prefix == 4 && ends.suffix == 1,
	                    dd_string_cstr("a replaced line marks only what changed"));
}

static void should_never_split_a_character_in_a_changed_middle(rt_test_run* run)
{
	const rt_diff_ends ends = rt_diff_common_ends(dd_string_cstr("caf\xC3\xA9 x"), dd_string_cstr("caf\xC3\xA8 x"));
	rt_test_expect_true(run, ends.prefix == 3 && ends.suffix == 2, dd_string_cstr("never in the middle of a character"));
}

// A line id is a line: two sequences of ids give the rows their texts give, for many small pairs of sequences.
static uint64_t next_random(uint64_t* state)
{
	*state = *state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
	return *state >> 33;
}

static dd_string text_of_ids(dd_arena* arena, const uint32_t* ids, size_t count)
{
	dd_slice_u8 storage = dd_arena_bytes(arena, count * 3 + 1);
	size_t len = 0;
	for (size_t i = 0; i < count; ++i)
	{
		storage.p[len++] = 'L';
		storage.p[len++] = (uint8_t)('0' + ids[i]);
		storage.p[len++] = '\n';
	}
	return ld_string_make(storage.p, len);
}

static void should_give_line_ids_the_rows_their_texts_give(rt_test_run* run)
{
	uint64_t state = 7;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	bool same = true;
	for (int32_t trial = 0; same && trial < 300; ++trial)
	{
		uint32_t before[12];
		uint32_t after[12];
		const size_t n = (size_t)(next_random(&state) % 13);
		const size_t m = (size_t)(next_random(&state) % 13);
		for (size_t i = 0; i < n; ++i) before[i] = (uint32_t)(next_random(&state) % 4);
		for (size_t i = 0; i < m; ++i) after[i] = (uint32_t)(next_random(&state) % 4);

		const dd_arena_mark mark = dd_arena_save(&scratch);
		rt_diff_rows by_text;
		rt_diff_rows by_id;
		const dd_status a = rt_diff_side_by_side(&scratch, text_of_ids(&scratch, before, n),
		                                         text_of_ids(&scratch, after, m), &by_text);
		const dd_status b = rt_diff_side_by_side_keys(&scratch, ld_view_u32_make(before, n),
		                                              ld_view_u32_make(after, m), &by_id);
		same = a == DD_OK && b == DD_OK && by_text.len == by_id.len;
		for (size_t i = 0; same && i < by_text.len; ++i)
			same = by_text.p[i].left == by_id.p[i].left && by_text.p[i].right == by_id.p[i].right &&
			       by_text.p[i].kind == by_id.p[i].kind;
		dd_arena_restore(&scratch, mark);
	}
	dd_arena_free(&scratch);
	rt_test_expect_true(run, same, dd_string_cstr("the rows of line ids are the rows of their texts"));
}

static void should_count_the_runs_of_changes(rt_test_run* run)
{
	rt_diff_rows rows;
	if (!rows_of_texts(run, "a\nb\nc\nd\ne\n", "a\nB\nc\ne\nf\n", RT_DIFF_MAX_EDITS, &rows)) return;
	size_t starts[1] = {0};
	rt_test_expect_equal_size(run, 3, rt_diff_change_count(rows), dd_string_cstr("the runs of changes"));
	rt_test_expect_equal_size(run, 3, rt_diff_change_starts(rows, starts, 1), dd_string_cstr("runs past the room given"));
	rt_test_expect_equal_size(run, 1, starts[0], dd_string_cstr("the room given is filled from the start"));
}

static void should_line_up_two_versions_side_by_side_case(dd_test* t)
{
	rt_test_case(t, should_line_up_two_versions_side_by_side);
}

static void should_show_a_replaced_block_as_replaced_past_the_edit_limit_case(dd_test* t)
{
	rt_test_case(t, should_show_a_replaced_block_as_replaced_past_the_edit_limit);
}

static void should_keep_the_lines_both_texts_share_at_the_ends_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_lines_both_texts_share_at_the_ends);
}

static void should_show_an_empty_side_as_all_added_or_removed_case(dd_test* t)
{
	rt_test_case(t, should_show_an_empty_side_as_all_added_or_removed);
}

static void should_read_crlf_lines_as_their_lf_lines_case(dd_test* t)
{
	rt_test_case(t, should_read_crlf_lines_as_their_lf_lines);
}

static void should_step_through_a_line_diff_with_each_line_place_case(dd_test* t)
{
	rt_test_case(t, should_step_through_a_line_diff_with_each_line_place);
}

static void should_mark_only_the_changed_middle_of_a_line_case(dd_test* t)
{
	rt_test_case(t, should_mark_only_the_changed_middle_of_a_line);
}

static void should_never_split_a_character_in_a_changed_middle_case(dd_test* t)
{
	rt_test_case(t, should_never_split_a_character_in_a_changed_middle);
}

static void should_give_line_ids_the_rows_their_texts_give_case(dd_test* t)
{
	rt_test_case(t, should_give_line_ids_the_rows_their_texts_give);
}

static void should_count_the_runs_of_changes_case(dd_test* t)
{
	rt_test_case(t, should_count_the_runs_of_changes);
}

static const dd_test_case cases[] = {
	{"should_line_up_two_versions_side_by_side", should_line_up_two_versions_side_by_side_case},
	{"should_show_a_replaced_block_as_replaced_past_the_edit_limit", should_show_a_replaced_block_as_replaced_past_the_edit_limit_case},
	{"should_keep_the_lines_both_texts_share_at_the_ends", should_keep_the_lines_both_texts_share_at_the_ends_case},
	{"should_show_an_empty_side_as_all_added_or_removed", should_show_an_empty_side_as_all_added_or_removed_case},
	{"should_read_crlf_lines_as_their_lf_lines", should_read_crlf_lines_as_their_lf_lines_case},
	{"should_step_through_a_line_diff_with_each_line_place", should_step_through_a_line_diff_with_each_line_place_case},
	{"should_mark_only_the_changed_middle_of_a_line", should_mark_only_the_changed_middle_of_a_line_case},
	{"should_never_split_a_character_in_a_changed_middle", should_never_split_a_character_in_a_changed_middle_case},
	{"should_give_line_ids_the_rows_their_texts_give", should_give_line_ids_the_rows_their_texts_give_case},
	{"should_count_the_runs_of_changes", should_count_the_runs_of_changes_case},
};

const dd_test_suite rt_diff_suite = {"diff", cases, sizeof cases / sizeof cases[0]};
