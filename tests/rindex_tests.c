// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Tests of the reverse index (rt_rindex.c): the files that hold an identifier and the candidates of a text, the empty
// cases, and the same block for one participant and for several.

#include "rt_rindex.h"

#include "rt_test_support.h"

#include "libdesktop/sys/pool.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// a.cpp declares alpha_helper, calls body_only_callee from a body, and has secret_comment_only in a comment. b.cpp has
// body_only_callee in a string, calls alpha_helper and defines beta_worker.
static const dd_string rindex_file_a = DD_STR("// secret_comment_only\n"
                                              "int alpha_helper(int x) {\n"
                                              "\treturn body_only_callee(x) + 1;\n"
                                              "}\n");
static const dd_string rindex_file_b = DD_STR("const char* s = \"body_only_callee\";\n"
                                              "void beta_worker() {\n"
                                              "\talpha_helper(42);\n"
                                              "}\n");

// Writes text to a file of the run's, and names it as a source.
static bool write_source(rt_test_run* run, dd_string name, dd_string text, rt_source* source)
{
	dd_string path;
	if (!rt_test_file(run, name, &path) || !rt_test_write_file(run, path, dd_string_bytes(text)))
	{
		return false;
	}
	source->path = path;
	source->size = text.len;
	return true;
}

// The answers for the two fixture files. A case stops at its first failure.
static void check_fixture_index(rt_test_run* run, const dd_block* block)
{
	dd_arena* scratch = rt_test_arena(run);
	rt_u32_view files = {0};
	dd_status status = rt_rindex_files_with_in(block, dd_string_cstr("alpha_helper"), scratch, &files);
	if (!rt_test_expect_true(run, status == DD_OK, dd_string_cstr("the identifier query answers")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 2, files.len, dd_string_cstr("alpha_helper is in both files")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 0, files.p[0], dd_string_cstr("alpha_helper lists file 0 first")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 1, files.p[1], dd_string_cstr("alpha_helper lists file 1 second")))
	{
		return;
	}

	status = rt_rindex_files_with_in(block, dd_string_cstr("body_only_callee"), scratch, &files);
	if (!rt_test_expect_true(run, status == DD_OK, dd_string_cstr("the identifier query answers")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 1, files.len,
	                               dd_string_cstr("body_only_callee is in one body, not in a string")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 0, files.p[0], dd_string_cstr("body_only_callee is in file 0")))
	{
		return;
	}

	status = rt_rindex_files_with_in(block, dd_string_cstr("secret_comment_only"), scratch, &files);
	if (!rt_test_expect_true(run, status == DD_OK, dd_string_cstr("the identifier query answers")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 0, files.len, dd_string_cstr("an identifier in a comment is not indexed")))
	{
		return;
	}

	const bool narrowed = rt_rindex_candidates_in(block, dd_string_cstr("BETA_WORK"), scratch, &files);
	if (!rt_test_expect_true(run, narrowed && files.len == 1, dd_string_cstr("BETA_WORK narrows to one file")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 1, files.p[0], dd_string_cstr("BETA_WORK is in file 1")))
	{
		return;
	}

	const bool absent = rt_rindex_candidates_in(block, dd_string_cstr("zz_nonexistent_token_99"), scratch, &files);
	if (!rt_test_expect_true(run, absent && files.len == 0, dd_string_cstr("an absent trigram gives no candidates")))
	{
		return;
	}

	const bool narrowed_short = rt_rindex_candidates_in(block, dd_string_cstr("ab"), scratch, &files);
	rt_test_expect_true(run, !narrowed_short, dd_string_cstr("a text under three bytes does not narrow"));
}

// The answers for a source with nothing to index, and for one that cannot be read: both keep their ids, and neither
// lists anything.
static void check_empty_index(rt_test_run* run, const dd_block* block)
{
	dd_arena* scratch = rt_test_arena(run);
	if (!rt_test_expect_equal_size(run, 2, rt_rindex_file_count_in(block),
	                               dd_string_cstr("both sources keep their ids")))
	{
		return;
	}
	rt_u32_view files = {0};
	const dd_status status = rt_rindex_files_with_in(block, dd_string_cstr("named"), scratch, &files);
	if (!rt_test_expect_true(run, status == DD_OK && files.len == 0, dd_string_cstr("a comment names no identifier")))
	{
		return;
	}
	const bool absent = rt_rindex_candidates_in(block, dd_string_cstr("zzz"), scratch, &files);
	rt_test_expect_true(run, absent && files.len == 0, dd_string_cstr("an absent trigram gives no candidates"));
}

static void should_build_and_query_reverse_index(rt_test_run* run)
{
	rt_source sources[2];
	if (!write_source(run, dd_string_cstr("a.cpp"), rindex_file_a, &sources[0]))
	{
		return;
	}
	if (!write_source(run, dd_string_cstr("b.cpp"), rindex_file_b, &sources[1]))
	{
		return;
	}
	const rt_source_view view = {sources, 2};
	const dd_block* block = NULL;
	const dd_status status = rt_rindex_scan(view, NULL, &block);
	if (rt_test_expect_true(run, status == DD_OK && block != NULL, dd_string_cstr("the reverse index is built")))
	{
		check_fixture_index(run, block);
	}
	rt_block_free(block);
	rt_rindex_stop();
}

static void should_build_the_same_reverse_index_for_any_participants(rt_test_run* run)
{
	// Three leading punctuation bytes share a bucket. Repeat its keys across files in reverse lexical order.
	uint8_t text[3 * 26 * 26 * 6 + 128];
	size_t n = rindex_file_a.len;
	memcpy(text, rindex_file_a.p, n);
	for (int a = '#'; a >= '!'; --a)
		for (int b = 'z'; b >= 'a'; --b)
			for (int c = 'z'; c >= 'a'; --c)
			{
				text[n++] = '/';
				text[n++] = '/';
				text[n++] = (uint8_t)a;
				text[n++] = (uint8_t)b;
				text[n++] = (uint8_t)c;
				text[n++] = '\n';
			}
	rt_source sources[3];
	const dd_string body = dd_string_make(text, n);
	if (!write_source(run, dd_string_cstr("a.cpp"), body, &sources[0]) ||
	    !write_source(run, dd_string_cstr("b.cpp"), body, &sources[1]) ||
	    !write_source(run, dd_string_cstr("c.cpp"), body, &sources[2]))
	{
		return;
	}
	const rt_source_view view = {sources, 3};
	const dd_block* single = NULL;
	dd_status status = rt_rindex_scan(view, NULL, &single);
	if (!rt_test_expect_true(run, status == DD_OK && single != NULL,
	                         dd_string_cstr("one participant builds the index")))
	{
		rt_block_free(single);
		rt_rindex_stop();
		return;
	}
	sys_pool* pool = dd_arena_alloc(rt_test_arena(run), sizeof *pool, 8);
	dd_error error;
	const bool started = pool != NULL && sys_pool_start(pool, 4, &error) == DD_OK;
	const dd_block* several = NULL;
	if (started)
	{
		status = rt_rindex_scan(view, pool, &several);
		sys_pool_stop(pool);
	}
	const bool same = started && status == DD_OK && single != NULL && several != NULL &&
	                  single->size == several->size && memcmp(single, several, single->size) == 0;
	rt_test_expect_true(run, started, dd_string_cstr("a four-participant pool starts"));
	rt_test_expect_true(run, same, dd_string_cstr("one participant and four build the same bytes"));
	rt_u32_view files = {0};
	const bool found = rt_rindex_candidates_in(single, dd_string_cstr("!az"), rt_test_arena(run), &files);
	rt_test_expect_true(run, found && files.len == 3 && files.p[0] == 0 && files.p[1] == 1 && files.p[2] == 2,
	                    dd_string_cstr("equal trigrams keep ascending file IDs"));
	rt_block_free(several);
	rt_block_free(single);
	rt_rindex_stop();
}

static void should_index_a_file_with_no_identifiers_as_an_empty_block(rt_test_run* run)
{
	const dd_string numbers = DD_STR("1 + 2;\n// named here\n");
	rt_source sources[2];
	if (!write_source(run, dd_string_cstr("numbers.cpp"), numbers, &sources[0]))
	{
		return;
	}
	dd_string missing;
	if (!rt_test_file(run, dd_string_cstr("missing.cpp"), &missing))
	{
		return;
	}
	sources[1].path = missing;
	sources[1].size = 0;
	const rt_source_view view = {sources, 2};
	const dd_block* block = NULL;
	const dd_status status = rt_rindex_scan(view, NULL, &block);
	if (rt_test_expect_true(run, status == DD_OK && block != NULL, dd_string_cstr("the index is built")))
	{
		check_empty_index(run, block);
	}
	rt_block_free(block);
	rt_rindex_stop();
}

static void should_build_and_query_reverse_index_case(dd_test* t)
{
	rt_test_case(t, should_build_and_query_reverse_index);
}

static void should_build_the_same_reverse_index_for_any_participants_case(dd_test* t)
{
	rt_test_case(t, should_build_the_same_reverse_index_for_any_participants);
}

static void should_index_a_file_with_no_identifiers_as_an_empty_block_case(dd_test* t)
{
	rt_test_case(t, should_index_a_file_with_no_identifiers_as_an_empty_block);
}

static const dd_test_case rindex_cases[] = {
	{"should_build_and_query_reverse_index", should_build_and_query_reverse_index_case},
	{"should_build_the_same_reverse_index_for_any_participants", should_build_the_same_reverse_index_for_any_participants_case},
	{"should_index_a_file_with_no_identifiers_as_an_empty_block", should_index_a_file_with_no_identifiers_as_an_empty_block_case},
};

const dd_test_suite rt_rindex_suite = {"rindex", rindex_cases, sizeof rindex_cases / sizeof rindex_cases[0]};
