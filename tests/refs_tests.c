// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Tests of lexical references and the counterparts (rt_refs.c): a name's uses skip comments and strings and carry their
// enclosing symbol, a source's test file, and the header and source names of a file.

#include "rt_refs.h"

#include "rt_test_support.h"

#include "rt_index.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// compute_value is named in a comment and a string, which are no uses, then declared on line 2 and called on line 6, in
// caller.
static const dd_string refs_calc_text = DD_STR("// compute_value in comment should be ignored\n"
                                               "const char* msg = \"compute_value in string\";\n"
                                               "int compute_value(int n) {\n"
                                               "\treturn n * 2;\n"
                                               "}\n"
                                               "int caller() {\n"
                                               "\treturn compute_value(21);\n"
                                               "}\n");

static void should_find_lexical_references_skipping_comments_and_strings(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("calc.cpp"), &path))
	{
		return;
	}
	if (!rt_test_write_file(run, path, dd_string_bytes(refs_calc_text)))
	{
		return;
	}
	const rt_source source = {path, refs_calc_text.len};
	const rt_source_view sources = {&source, 1};
	const dd_block* index = NULL;
	dd_status status = rt_index_scan(sources, NULL, &index);
	const rt_refs_input input = {.path = path}; // not open: the find reads the file from disk
	const rt_refs_input_view inputs = {&input, 1};
	rt_refs_result result = {0};
	if (status == DD_OK)
	{
		status = rt_refs_find_in(dd_string_cstr("compute_value"), index, NULL, inputs, rt_test_arena(run), &result);
	}
	rt_block_free(index);
	if (!rt_test_expect_true(run, status == DD_OK, dd_string_cstr("the references are found")))
	{
		return;
	}
	const bool two_hits = rt_test_expect_equal_size(run, 2, result.len,
	                                                dd_string_cstr(
														"the declaration and the call, not the comment or the string"));
	if (!two_hits || result.p == NULL)
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 2, result.p[0].line,
	                               dd_string_cstr("the first use is on the declaration line")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 4, result.p[0].column, dd_string_cstr("the declaration's name is at column 4")))
	{
		return;
	}
	if (!rt_test_expect_equal_string(run, dd_string_cstr("int compute_value(int n) {"), result.p[0].line_text,
	                                 dd_string_cstr("the declaration's line is shown")))
	{
		return;
	}
	if (!rt_test_expect_equal_size(run, 6, result.p[1].line, dd_string_cstr("the second use is on the call line")))
	{
		return;
	}
	rt_test_expect_equal_string(run, dd_string_cstr("caller"), result.p[1].enclosing,
	                            dd_string_cstr("the call is annotated with its enclosing function"));
}

// Only the definition and the hole of the f-string use the name: the comment, the plain string and the docstring do not.
static void should_find_references_in_other_languages(rt_test_run* run)
{
	const rt_refs_input input = {.path = DD_STR("C:\\work\\calc.py"),
	                             .has_text = true,
	                             .open_text = DD_STR("# total in a comment\n"
	                                                 "def total():\n"
	                                                 "    \"\"\"total\n"
	                                                 "    total\"\"\"\n"
	                                                 "    return 'total'\n"
	                                                 "print(f'total {total()}')\n")};
	rt_refs_result result = {0};
	const dd_status status = rt_refs_find_in(dd_string_cstr("total"), NULL, NULL, (rt_refs_input_view){&input, 1},
	                                         rt_test_arena(run), &result);
	if (!rt_test_expect_true(run, status == DD_OK && result.p != NULL, dd_string_cstr("the references are found")) ||
	    !rt_test_expect_equal_size(run, 2, result.len, dd_string_cstr("the definition and the call")))
	{
		return;
	}
	rt_test_expect_equal_size(run, 1, result.p[0].line, dd_string_cstr("the definition's line"));
	rt_test_expect_equal_size(run, 5, result.p[1].line, dd_string_cstr("the call's line"));
	rt_test_expect_equal_size(run, 15, result.p[1].column, dd_string_cstr("the call is in the f-string's hole"));
}

static void should_bound_the_files_a_find_reads(rt_test_run* run)
{
	dd_string path;
	dd_string missing;
	if (!rt_test_file(run, dd_string_cstr("calc.cpp"), &path) ||
	    !rt_test_file(run, dd_string_cstr("missing.cpp"), &missing) ||
	    !rt_test_write_file(run, path, dd_string_bytes(refs_calc_text)))
	{
		return;
	}
	// Files that cannot be read still count against the bound; the readable file behind them is left unread.
	enum
	{
		MISSING = 1000
	};
	rt_refs_input* inputs = dd_arena_array(rt_test_arena(run), MISSING + 1, sizeof *inputs, _Alignof(rt_refs_input));
	if (!rt_test_expect_true(run, inputs != NULL, dd_string_cstr("the inputs are allocated")))
	{
		return;
	}
	for (size_t i = 0; i < MISSING; ++i)
		inputs[i] = (rt_refs_input){.file = RT_REFS_NO_FILE, .path = missing, .rank = 3};
	inputs[MISSING] = (rt_refs_input){.file = RT_REFS_NO_FILE, .path = path, .rank = 3};
	rt_refs_result result = {0};
	const dd_status status = rt_refs_find_in(dd_string_cstr("compute_value"), NULL, NULL,
	                                         (rt_refs_input_view){inputs, MISSING + 1}, rt_test_arena(run), &result);
	rt_test_expect_true(run, status == DD_OK && result.len == 0 && result.limit_reached,
	                    dd_string_cstr("a find stops reading at its bound and says its limit was reached"));
}

// An open document is searched in the text it has, even when that text is empty: a buffer emptied since its file was read is
// not searched in the file's text on disk, which still holds the uses.
static void should_search_an_emptied_open_document_not_its_file(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("emptied.cpp"), &path) ||
	    !rt_test_write_file(run, path, dd_string_bytes(refs_calc_text)))
	{
		return;
	}
	const rt_refs_input emptied = {.path = path, .has_text = true}; // open, its text now empty
	const rt_refs_input_view inputs = {&emptied, 1};
	rt_refs_result result = {0};
	const dd_status status = rt_refs_find_in(dd_string_cstr("compute_value"), NULL, NULL, inputs, rt_test_arena(run),
	                                         &result);
	rt_test_expect_true(run, status == DD_OK && result.len == 0,
	                    dd_string_cstr("an emptied open document has no uses, and its file is not read"));

	const dd_string calc = refs_calc_text;
	const rt_refs_input typed = {.path = path, .has_text = true, .open_text = calc}; // open, unsaved, with the uses
	const rt_refs_input_view typed_inputs = {&typed, 1};
	rt_refs_result typed_result = {0};
	const dd_status typed_status = rt_refs_find_in(dd_string_cstr("compute_value"), NULL, NULL, typed_inputs,
	                                               rt_test_arena(run), &typed_result);
	rt_test_expect_true(run, typed_status == DD_OK && typed_result.len == 2,
	                    dd_string_cstr("an open document's unsaved text is searched in place of the file"));
}

static void should_find_test_counterpart(rt_test_run* run)
{
	static const dd_string files[] = {
		DD_STR("C:\\repo\\src\\parser.cpp"),
		DD_STR("C:\\repo\\src\\parser.h"),
		DD_STR("C:\\repo\\tests\\test_parser.cpp"),
		DD_STR("C:\\repo\\tests\\test_other.cpp"),
	};
	const dd_view_string all = {files, sizeof files / sizeof files[0]};
	dd_string test = {0};
	bool found = rt_refs_test_of(files[0], all, &test);
	if (!rt_test_expect_true(run, found && dd_string_eq(test, files[2]),
	                         dd_string_cstr("finds the test file for the implementation")))
	{
		return;
	}
	found = rt_refs_test_of(files[2], all, &test);
	rt_test_expect_true(run, found && (dd_string_eq(test, files[0]) || dd_string_eq(test, files[1])),
	                    dd_string_cstr("finds the implementation for the test"));
}

// Whether a name list holds name.
static bool names_hold(dd_view_string names, dd_string name)
{
	for (size_t i = 0; i < names.len; ++i)
	{
		if (dd_string_eq(names.p[i], name))
		{
			return true;
		}
	}
	return false;
}

static void should_name_the_header_and_source_counterparts(rt_test_run* run)
{
	dd_view_string names = {0};
	dd_status status = rt_refs_counterpart_names(dd_string_cstr("app.cpp"), rt_test_arena(run), &names);
	if (!rt_test_expect_true(run, status == DD_OK && names.len > 0, dd_string_cstr("a source file has counterparts")))
	{
		return;
	}
	if (!rt_test_expect_equal_string(run, dd_string_cstr("app.h"), names.p[0],
	                                 dd_string_cstr("the header is tried first")))
	{
		return;
	}

	status = rt_refs_counterpart_names(dd_string_cstr("app.h"), rt_test_arena(run), &names);
	if (!rt_test_expect_true(run, status == DD_OK && names.len > 0, dd_string_cstr("a header file has counterparts")))
	{
		return;
	}
	if (!rt_test_expect_equal_string(run, dd_string_cstr("app.cpp"), names.p[0],
	                                 dd_string_cstr("the source is tried first")))
	{
		return;
	}
	rt_test_expect_true(run, names_hold(names, dd_string_cstr("app.ixx")),
	                    dd_string_cstr("module interfaces are sources too"));

	status = rt_refs_counterpart_names(dd_string_cstr("Makefile"), rt_test_arena(run), &names);
	rt_test_expect_true(run, status == DD_OK && names.len == 0,
	                    dd_string_cstr("a file with no C++ extension has no counterpart"));
}

static void should_find_lexical_references_skipping_comments_and_strings_case(dd_test* t)
{
	rt_test_case(t, should_find_lexical_references_skipping_comments_and_strings);
}

static void should_find_references_in_other_languages_case(dd_test* t)
{
	rt_test_case(t, should_find_references_in_other_languages);
}

static void should_bound_the_files_a_find_reads_case(dd_test* t)
{
	rt_test_case(t, should_bound_the_files_a_find_reads);
}

static void should_search_an_emptied_open_document_not_its_file_case(dd_test* t)
{
	rt_test_case(t, should_search_an_emptied_open_document_not_its_file);
}

static void should_find_test_counterpart_case(dd_test* t)
{
	rt_test_case(t, should_find_test_counterpart);
}

static void should_name_the_header_and_source_counterparts_case(dd_test* t)
{
	rt_test_case(t, should_name_the_header_and_source_counterparts);
}

static const dd_test_case refs_cases[] = {
	{"should_find_lexical_references_skipping_comments_and_strings", should_find_lexical_references_skipping_comments_and_strings_case},
	{"should_find_references_in_other_languages", should_find_references_in_other_languages_case},
	{"should_bound_the_files_a_find_reads", should_bound_the_files_a_find_reads_case},
	{"should_search_an_emptied_open_document_not_its_file", should_search_an_emptied_open_document_not_its_file_case},
	{"should_find_test_counterpart", should_find_test_counterpart_case},
	{"should_name_the_header_and_source_counterparts", should_name_the_header_and_source_counterparts_case},
};

const dd_test_suite rt_refs_suite = {"refs", refs_cases, sizeof refs_cases / sizeof refs_cases[0]};
