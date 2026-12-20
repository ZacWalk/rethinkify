// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The geometry cases of tests.cpp, on the base's rectangles and points, and the host's facts.

#include "rt_util.h"

#include "rt_test_support.h"

static void should_core_pointi_ops(rt_test_run* run)
{
	const ld_point a = {3, 4};
	const ld_point moved = ld_point_offset(a, (ld_size){1, 2});
	rt_test_expect_equal_i64(run, 4, moved.x, dd_string_cstr("the x of a point moved by a size"));
	rt_test_expect_equal_i64(run, 6, moved.y, dd_string_cstr("the y of a point moved by a size"));
	const ld_point b = {3, 4};
	rt_test_expect_true(run, a.x == b.x && a.y == b.y, dd_string_cstr("equal points"));
	rt_test_expect_true(run, !(a.x == 1 && a.y == 2), dd_string_cstr("different points"));
}

static void should_core_sizei_ops(rt_test_run* run)
{
	rt_test_expect_true(run, ld_size_is_empty((ld_size){0, 5}), dd_string_cstr("a size with no width is empty"));
	rt_test_expect_true(run, !ld_size_is_empty((ld_size){10, 20}), dd_string_cstr("a size with both is not"));
}

static void should_core_recti_ops(rt_test_run* run)
{
	const ld_rect r = {10, 20, 110, 120};
	rt_test_expect_equal_i64(run, 100, r.right - r.left, dd_string_cstr("width"));
	rt_test_expect_equal_i64(run, 100, r.bottom - r.top, dd_string_cstr("height"));
	rt_test_expect_true(run, ld_rect_contains(r, (ld_point){50, 50}), dd_string_cstr("a point inside"));
	rt_test_expect_true(run, !ld_rect_contains(r, (ld_point){0, 0}), dd_string_cstr("a point outside"));
	rt_test_expect_true(run, !ld_rect_contains(r, (ld_point){200, 200}), dd_string_cstr("a point far outside"));

	const ld_rect offset = ld_rect_offset(r, (ld_point){5, 10});
	rt_test_expect_equal_i64(run, 15, offset.left, dd_string_cstr("offset left"));
	rt_test_expect_equal_i64(run, 30, offset.top, dd_string_cstr("offset top"));

	const ld_rect inflated = ld_rect_inflate(r, (ld_size){2, 2});
	rt_test_expect_equal_i64(run, 8, inflated.left, dd_string_cstr("inflated left"));
	rt_test_expect_equal_i64(run, 18, inflated.top, dd_string_cstr("inflated top"));
	rt_test_expect_equal_i64(run, 112, inflated.right, dd_string_cstr("inflated right"));
	rt_test_expect_equal_i64(run, 122, inflated.bottom, dd_string_cstr("inflated bottom"));

	const ld_rect a = {0, 0, 10, 10};
	const ld_rect b = {5, 5, 15, 15};
	const ld_rect c = {20, 20, 30, 30};
	rt_test_expect_true(run, ld_rect_intersects(a, b), dd_string_cstr("overlapping rectangles"));
	rt_test_expect_true(run, !ld_rect_intersects(a, c), dd_string_cstr("separate rectangles"));
}

static void should_name_the_host_line_ending_and_case_rule(rt_test_run* run)
{
	const rt_line_ending expected = rt_host_is_windows() ? RT_EOL_DOS : RT_EOL_UNIX;
	rt_test_expect_equal_i64(run, expected, rt_default_line_ending(), dd_string_cstr("the default line ending"));
	rt_test_expect_true(run, rt_host_is_windows() == rt_host_names_fold_case() || !rt_host_is_windows(),
	                    dd_string_cstr("Windows folds case"));
}

static void should_core_pointi_ops_case(dd_test* t)
{
	rt_test_case(t, should_core_pointi_ops);
}

static void should_core_sizei_ops_case(dd_test* t)
{
	rt_test_case(t, should_core_sizei_ops);
}

static void should_core_recti_ops_case(dd_test* t)
{
	rt_test_case(t, should_core_recti_ops);
}

static void should_name_the_host_line_ending_and_case_rule_case(dd_test* t)
{
	rt_test_case(t, should_name_the_host_line_ending_and_case_rule);
}

static const dd_test_case cases[] = {
	{"should_core_pointi_ops", should_core_pointi_ops_case},
	{"should_core_sizei_ops", should_core_sizei_ops_case},
	{"should_core_recti_ops", should_core_recti_ops_case},
	{"should_name_the_host_line_ending_and_case_rule", should_name_the_host_line_ending_and_case_rule_case},
};

const dd_test_suite rt_util_suite = {"util", cases, sizeof cases / sizeof cases[0]};
