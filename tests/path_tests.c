// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The file_path and fnv1a cases of tests.cpp, on the path rules, and the rules a path must keep to.

#include "rt_path.h"

#include "rt_test_support.h"

#include "rt_util.h"

#include <string.h>

// The text with its backslashes written as the host's separator, in the case's arena.
static dd_string spelled(rt_test_run* run, const char* windows)
{
	const size_t n = strlen(windows);
	uint8_t* p = dd_arena_alloc_uninit(rt_test_arena(run), n + 1, 1);
	if (p == NULL) return dd_string_cstr(windows);
	for (size_t i = 0; i < n; ++i)
	{
		const char c = windows[i];
		p[i] = (uint8_t)(c == '\\' && !rt_host_is_windows() ? '/' : c);
	}
	p[n] = 0;
	return ld_string_make(p, n);
}

static void should_file_path_ops(rt_test_run* run)
{
	const dd_string readme = dd_string_cstr("readme.txt");
	const dd_string ext = rt_path_extension(readme);
	rt_test_expect_equal_size(run, 6, (size_t)(ext.p - readme.p), dd_string_cstr("find_ext readme.txt"));
	const dd_string cpp = dd_string_cstr("test.cpp");
	rt_test_expect_equal_size(run, 4, (size_t)(rt_path_extension(cpp).p - cpp.p), dd_string_cstr("find_ext test.cpp"));
	rt_test_expect_true(run, rt_path_extension(dd_string_cstr("none")).len == 0, dd_string_cstr("find_ext of none"));

	rt_test_expect_equal_size(run, 3, rt_path_parent(dd_string_cstr("src/file.cpp")).len,
	                          dd_string_cstr("find_last_slash src/file.cpp"));
	rt_test_expect_equal_size(run, 3, rt_path_parent(dd_string_cstr("src\\file.cpp")).len,
	                          dd_string_cstr("find_last_slash src\\file.cpp"));

	dd_string folder;
	dd_status status = rt_path_normalize(dd_string_cstr("C:\\code\\project"), rt_test_arena(run), &folder);
	rt_test_expect_true(run, status == DD_OK, dd_string_cstr("normalize the folder"));
	dd_string combined;
	status = rt_path_join(rt_test_arena(run), folder, dd_string_cstr("file.txt"), &combined);
	rt_test_expect_true(run, status == DD_OK, dd_string_cstr("join"));
	rt_test_expect_equal_string(run, spelled(run, "C:\\code\\project\\file.txt"), combined,
	                            dd_string_cstr("combine_file"));

	rt_test_expect_true(run, rt_path_is_separator('/'), dd_string_cstr("'/' is a separator"));
	rt_test_expect_true(run, rt_path_is_separator('\\'), dd_string_cstr("'\\' is a separator"));
	rt_test_expect_true(run, !rt_path_is_separator('x'), dd_string_cstr("'x' is not"));

	// Either separator in, the host's out.
	rt_test_expect_true(run, rt_path_compare(dd_string_cstr("c:\\folder"), dd_string_cstr("c:/folder")) == 0,
	                    dd_string_cstr("slash vs backslash"));
	dd_string normal;
	rt_test_expect_true(run, rt_path_normalize(dd_string_cstr("c:/folder"), rt_test_arena(run), &normal) == DD_OK,
	                    dd_string_cstr("normalize the foreign separator"));
	rt_test_expect_equal_string(run, spelled(run, "c:\\folder"), normal,
	                            dd_string_cstr("the other separator normalized"));
	rt_test_expect_true(run, rt_path_normalize(dd_string_cstr("c:\\folder\\"), rt_test_arena(run), &normal) == DD_OK,
	                    dd_string_cstr("normalize a trailing separator"));
	rt_test_expect_equal_string(run, spelled(run, "c:\\folder"), normal, dd_string_cstr("trailing separator stripped"));

	const dd_string root = rt_host_is_windows() ? dd_string_cstr("C:\\") : dd_string_cstr("/");
	rt_test_expect_true(run, rt_path_normalize(root, rt_test_arena(run), &normal) == DD_OK,
	                    dd_string_cstr("normalize root"));
	rt_test_expect_equal_string(run, root, normal, dd_string_cstr("root preserved"));
}

static void should_fnv1a_hash(rt_test_run* run)
{
	const uint64_t h1 = rt_path_key(dd_string_cstr("hello"));
	const uint64_t h2 = rt_path_key(dd_string_cstr("HELLO"));
	const uint64_t h3 = rt_path_key(dd_string_cstr("world"));
	rt_test_expect_true(run, rt_host_names_fold_case() ? h1 == h2 : h1 != h2,
	                    dd_string_cstr("the key of one name in two cases follows the host's case rule"));
	rt_test_expect_true(run, h1 != h3, dd_string_cstr("different names have different keys"));
}

static void should_name_a_paths_leaf_parent_and_root(rt_test_run* run)
{
	const dd_string path = rt_host_is_windows() ? spelled(run, "C:\\a\\b.txt") : dd_string_cstr("/a/b.txt");
	rt_test_expect_equal_string(run, dd_string_cstr("b.txt"), rt_path_leaf(path), dd_string_cstr("the leaf"));
	rt_test_expect_equal_string(run, rt_host_is_windows() ? spelled(run, "C:\\a") : dd_string_cstr("/a"),
	                            rt_path_parent(path), dd_string_cstr("the parent"));
	rt_test_expect_true(run, rt_path_is_root(rt_host_is_windows() ? spelled(run, "C:\\") : dd_string_cstr("/")),
	                    dd_string_cstr("a drive root is a root"));
	rt_test_expect_true(run, !rt_path_is_root(path), dd_string_cstr("a file is not a root"));
	rt_test_expect_true(run, rt_path_is_absolute(path), dd_string_cstr("a path from the top is absolute"));
	rt_test_expect_true(run, !rt_path_is_absolute(dd_string_cstr("relative\\path")),
	                    dd_string_cstr("a relative path is not"));
}

static void should_judge_containment_on_a_separator(rt_test_run* run)
{
	rt_test_expect_true(run, rt_path_contains(spelled(run, "C:\\photo"), spelled(run, "C:\\photo\\x.jpg")),
	                    dd_string_cstr("a file inside a folder"));
	rt_test_expect_true(run, rt_path_contains(spelled(run, "C:\\photo"), spelled(run, "C:\\photo")),
	                    dd_string_cstr("a folder contains itself"));
	rt_test_expect_true(run, !rt_path_contains(spelled(run, "C:\\photo"), spelled(run, "C:\\photos\\x.jpg")),
	                    dd_string_cstr("a sibling with a longer name is not inside"));
}

static void should_refuse_a_path_that_cannot_be_used(rt_test_run* run)
{
	rt_test_expect_true(run, !rt_path_is_usable(dd_string_cstr("")), dd_string_cstr("an empty path"));
	rt_test_expect_true(run, rt_path_is_usable(dd_string_cstr("C:\\a")), dd_string_cstr("a short path"));
	static const uint8_t with_nul[] = {'C', ':', 0, 'a'};
	rt_test_expect_true(run, !rt_path_is_usable(ld_string_make(with_nul, sizeof with_nul)), dd_string_cstr("a NUL"));
	uint8_t* long_text = dd_arena_alloc_uninit(rt_test_arena(run), RT_PATH_MAX + 1, 1);
	if (long_text == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the text does not fit"));
		return;
	}
	memset(long_text, 'a', RT_PATH_MAX + 1);
	rt_test_expect_true(run, !rt_path_is_usable(ld_string_make(long_text, RT_PATH_MAX + 1)),
	                    dd_string_cstr("a path past the limit"));
}

static void should_file_path_ops_case(dd_test* t)
{
	rt_test_case(t, should_file_path_ops);
}

static void should_fnv1a_hash_case(dd_test* t)
{
	rt_test_case(t, should_fnv1a_hash);
}

static void should_name_a_paths_leaf_parent_and_root_case(dd_test* t)
{
	rt_test_case(t, should_name_a_paths_leaf_parent_and_root);
}

static void should_judge_containment_on_a_separator_case(dd_test* t)
{
	rt_test_case(t, should_judge_containment_on_a_separator);
}

static void should_refuse_a_path_that_cannot_be_used_case(dd_test* t)
{
	rt_test_case(t, should_refuse_a_path_that_cannot_be_used);
}

static const dd_test_case cases[] = {
	{"should_file_path_ops", should_file_path_ops_case},
	{"should_fnv1a_hash", should_fnv1a_hash_case},
	{"should_name_a_paths_leaf_parent_and_root", should_name_a_paths_leaf_parent_and_root_case},
	{"should_judge_containment_on_a_separator", should_judge_containment_on_a_separator_case},
	{"should_refuse_a_path_that_cannot_be_used", should_refuse_a_path_that_cannot_be_used_case},
};

const dd_test_suite rt_path_suite = {"path", cases, sizeof cases / sizeof cases[0]};
