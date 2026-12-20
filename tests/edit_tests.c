// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The edit cases of tests.cpp: sort and remove duplicates (with its final newline), and reformat JSON, on the texts the
// operations make. The document's undo and selection are the document's own cases (rt_doc_tests.c).

#include "rt_edit.h"

#include "rt_test_support.h"

#include <string.h>

static bool contains(dd_string text, const char* part)
{
	const size_t n = strlen(part);
	for (size_t i = 0; i + n <= text.len; ++i)
		if (memcmp(text.p + i, part, n) == 0) return true;
	return false;
}

static void should_reformat_json_preserves_strings(rt_test_run* run)
{
	// Structural characters ({ } : ,) inside a string literal are emitted verbatim, not read as structure
	const dd_string text = dd_string_cstr("{\"url\":\"http://example.com\",\"note\":\"a, b {x}\"}");
	dd_string result = ld_string_make(NULL, 0);
	if (!rt_edit_json_text(rt_test_arena(run), text, &result))
	{
		rt_test_expect_true(run, false, dd_string_cstr("the text is JSON"));
		return;
	}
	rt_test_expect_true(run, contains(result, "http://example.com"),
	                    dd_string_cstr("colon and slashes inside a string preserved"));
	rt_test_expect_true(run, contains(result, "a, b {x}"), dd_string_cstr("comma and braces inside a string preserved"));
}

static void should_doc_sort_remove_duplicates(rt_test_run* run)
{
	dd_string sorted = ld_string_make(NULL, 0);
	if (rt_edit_sort_text(rt_test_arena(run), dd_string_cstr("banana\napple\nbanana\ncherry\napple"), &sorted) != DD_OK)
		return;
	rt_test_expect_equal_string(run, dd_string_cstr("apple\nbanana\ncherry"), sorted,
	                            dd_string_cstr("sorted, each line once"));
}

static void should_doc_sort_remove_duplicates_keeps_case(rt_test_run* run)
{
	dd_string sorted = ld_string_make(NULL, 0);
	if (rt_edit_sort_text(rt_test_arena(run), dd_string_cstr("Apple\napple\nApple\nbanana"), &sorted) != DD_OK) return;
	rt_test_expect_equal_string(run, dd_string_cstr("Apple\napple\nbanana"), sorted,
	                            dd_string_cstr("lines differing in case are different lines"));
}

// Most text files end with a newline; the empty line after it must stay at the end, not sort to the top
static void should_doc_sort_remove_duplicates_keeps_the_final_newline(rt_test_run* run)
{
	dd_string sorted = ld_string_make(NULL, 0);
	if (rt_edit_sort_text(rt_test_arena(run), dd_string_cstr("pear\napple\n\nbanana\napple\n"), &sorted) != DD_OK) return;
	if (!rt_test_expect_equal_string(run, dd_string_cstr("\napple\nbanana\npear\n"), sorted,
	                                 dd_string_cstr("a blank line inside sorts first, the final newline stays")))
		return;
	if (rt_edit_sort_text(rt_test_arena(run), dd_string_cstr("\n"), &sorted) != DD_OK) return;
	rt_test_expect_equal_string(run, dd_string_cstr("\n"), sorted, dd_string_cstr("a lone newline is left as it is"));
}

// A sort the arena cannot hold is refused, and nothing is written through the refusal
static void should_doc_sort_refuse_what_the_arena_cannot_hold(rt_test_run* run)
{
	dd_string room[2]; // the two lines' views fill it, so the sorted text has no room
	dd_arena small;
	dd_arena_init(&small, dd_slice_of(room, sizeof room));
	dd_string sorted = ld_string_make(NULL, 0);
	rt_test_expect_true(run, rt_edit_sort_text(&small, dd_string_cstr("b\na"), &sorted) == DD_NO_MEMORY,
	                    dd_string_cstr("the sort is refused"));
}

static void should_doc_reformat_json(rt_test_run* run)
{
	const char* compact =
	    "{\"name\":\"sample\",\"items\":[1,2.5e3,-0],\"nested\":{\"a\":true,\"b\":null},\"none\":{},\"list\":[]}";
	const char* laid_out = "{\n"
	                       "\t\"name\": \"sample\",\n"
	                       "\t\"items\": [\n\t\t1,\n\t\t2.5e3,\n\t\t-0\n\t],\n"
	                       "\t\"nested\": {\n\t\t\"a\": true,\n\t\t\"b\": null\n\t},\n"
	                       "\t\"none\": {},\n"
	                       "\t\"list\": []\n"
	                       "}\n";
	dd_string result = ld_string_make(NULL, 0);
	if (!rt_edit_json_text(rt_test_arena(run), dd_string_cstr(compact), &result))
	{
		rt_test_expect_true(run, false, dd_string_cstr("the compact text is JSON"));
		return;
	}
	if (!rt_test_expect_equal_string(run, dd_string_cstr(laid_out), result,
	                                 dd_string_cstr("a member or element to a line, as VS Code lays JSON out")))
		return;

	dd_string again = ld_string_make(NULL, 0);
	if (!rt_edit_json_text(rt_test_arena(run), result, &again)) return;
	rt_test_expect_equal_string(run, dd_string_cstr(laid_out), again, dd_string_cstr("laid-out JSON again changes nothing"));

	const char* commented = "{\n  // the theme\n  \"theme\" :\"dark\", // or light\n  \"tabs\":[ 4 , ], /* spare */\n}";
	dd_string laid = ld_string_make(NULL, 0);
	if (rt_edit_json_text(rt_test_arena(run), dd_string_cstr(commented), &laid))
		rt_test_expect_equal_string(run,
		                            dd_string_cstr("{\n\t// the theme\n\t\"theme\": \"dark\", // or light\n\t\"tabs\": [\n\t\t4,\n\t], "
		                                           "/* spare */\n}\n"),
		                            laid, dd_string_cstr("comments stay on their lines and a trailing comma stays"));
	else
		rt_test_expect_true(run, false, dd_string_cstr("the commented text is JSON"));

	static const char* const not_json[] = {"[section]\nkey=value", "{\"a\":1", "{\"a\" 1}", "{'a':1}", "hello world", "{}{}"};
	for (size_t i = 0; i < sizeof not_json / sizeof not_json[0]; ++i)
	{
		if (rt_edit_json_text(rt_test_arena(run), dd_string_cstr(not_json[i]), &laid))
		{
			rt_test_expect_true(run, false, dd_string_cstr("what is not JSON is left alone"));
			return;
		}
	}
}

static void should_reformat_json_preserves_strings_case(dd_test* t)
{
	rt_test_case(t, should_reformat_json_preserves_strings);
}

static void should_doc_sort_remove_duplicates_case(dd_test* t)
{
	rt_test_case(t, should_doc_sort_remove_duplicates);
}

static void should_doc_sort_remove_duplicates_keeps_case_case(dd_test* t)
{
	rt_test_case(t, should_doc_sort_remove_duplicates_keeps_case);
}

static void should_doc_sort_remove_duplicates_keeps_the_final_newline_case(dd_test* t)
{
	rt_test_case(t, should_doc_sort_remove_duplicates_keeps_the_final_newline);
}

static void should_doc_sort_refuse_what_the_arena_cannot_hold_case(dd_test* t)
{
	rt_test_case(t, should_doc_sort_refuse_what_the_arena_cannot_hold);
}

static void should_doc_reformat_json_case(dd_test* t)
{
	rt_test_case(t, should_doc_reformat_json);
}

static const dd_test_case cases[] = {
	{"should_reformat_json_preserves_strings", should_reformat_json_preserves_strings_case},
	{"should_doc_sort_remove_duplicates", should_doc_sort_remove_duplicates_case},
	{"should_doc_sort_remove_duplicates_keeps_case", should_doc_sort_remove_duplicates_keeps_case_case},
	{"should_doc_sort_remove_duplicates_keeps_the_final_newline", should_doc_sort_remove_duplicates_keeps_the_final_newline_case},
	{"should_doc_sort_refuse_what_the_arena_cannot_hold", should_doc_sort_refuse_what_the_arena_cannot_hold_case},
	{"should_doc_reformat_json", should_doc_reformat_json_case},
};

const dd_test_suite rt_edit_suite = {"edit", cases, sizeof cases / sizeof cases[0]};
