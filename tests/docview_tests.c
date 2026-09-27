// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The name under the caret, which references and definitions look up, on a document's buffer.

#include "rt_docview.h"

#include "rt_alloc.h"
#include "rt_code.h"
#include "rt_test_support.h"

#include "libdesktop/text/buffer.h"

#include <string.h>

static txt_buffer* buffer_of(const char* text)
{
	txt_buffer* buffer = NULL;
	const txt_buffer_config cfg = {.alloc = rt_alloc()};
	if (txt_buffer_create(&cfg, rt_alloc(), &buffer) != DD_OK) return NULL;
	if (txt_buffer_set_text(buffer, dd_string_cstr(text)) != DD_OK)
	{
		txt_buffer_destroy(buffer, rt_alloc());
		return NULL;
	}
	return buffer;
}

static void should_name_the_identifier_under_the_caret(rt_test_run* run)
{
	txt_buffer* buffer = buffer_of("int two(x);");
	if (buffer == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the buffer could be made"));
		return;
	}
	dd_string name = ld_string_make(NULL, 0);
	txt_buffer_set_cursor(buffer, (txt_location){7, 0});
	if (rt_docview_word_at(buffer, &name))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("two"), name, dd_string_cstr("the caret after a name names it"));
	}
	else
	{
		rt_test_expect_true(run, false, dd_string_cstr("a name is under the caret"));
	}

	txt_buffer_set_cursor(buffer, (txt_location){0, 0});
	if (rt_docview_word_at(buffer, &name))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("int"), name,
		                            dd_string_cstr("the first word is named from its start"));
	}
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_name_nothing_between_separators(rt_test_run* run)
{
	txt_buffer* buffer = buffer_of("a  b");
	if (buffer == NULL) return;
	dd_string name = ld_string_make(NULL, 0);
	txt_buffer_set_cursor(buffer, (txt_location){2, 0});
	rt_test_expect_true(run, !rt_docview_word_at(buffer, &name),
	                    dd_string_cstr("a caret between two spaces names nothing"));
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_parse_csv_records_without_losing_their_source(rt_test_run* run)
{
	const dd_string text = DD_STR("Name,Note\none,\"a,b\nand \"\"quotes\"\"\",\ntwo\nthree,x,y");
	rt_csv csv;
	uint32_t line;
	const dd_status st = rt_csv_parse(rt_test_arena(run), text, &csv, &line);
	rt_test_expect_true(run, st == DD_OK && csv.count == 3 && csv.columns == 3,
	                    dd_string_cstr("multiline and ragged records form a rectangular table"));
	if (st != DD_OK || csv.count != 3 || csv.columns != 3) return;
	rt_test_expect_equal_string(run, dd_string_cstr("Note"), csv.headers[1], dd_string_cstr("first record is the header"));
	const rt_csv_row* first = rt_csv_at(&csv, 0);
	rt_test_expect_equal_string(run, dd_string_cstr("a,b and \"quotes\""), first->cells[1],
	                            dd_string_cstr("quoted comma, line break and escaped quotes are decoded"));
	rt_test_expect_equal_string(run, dd_string_cstr("one,\"a,b\nand \"\"quotes\"\"\","), first->raw,
	                            dd_string_cstr("copy keeps the original quoted record and trailing comma"));
	rt_test_expect_true(run, first->cells[2].len == 0 && rt_csv_at(&csv, 1)->cells[2].len == 0,
	                    dd_string_cstr("both explicit and absent trailing fields are empty"));
	rt_test_expect_equal_size(run, 1, (size_t)rt_csv_key_at_line(&csv, 2),
	                          dd_string_cstr("a continuation line reveals its own record"));
	rt_test_expect_equal_size(run, 2, (size_t)rt_csv_key_at_line(&csv, 3),
	                          dd_string_cstr("the next source line reveals the next record"));
}

static void should_refuse_a_partial_csv_preview(rt_test_run* run)
{
	rt_csv csv;
	uint32_t line;
	dd_status st = rt_csv_parse(rt_test_arena(run), dd_string_cstr("Name\n\"bad\nquote"), &csv, &line);
	rt_test_expect_true(run, st == DD_INVALID_ARGUMENT && line == 1 && csv.rows == NULL,
	                    dd_string_cstr("an unterminated quote reports the record's start and binds no partial rows"));
	st = rt_csv_parse(rt_test_arena(run), dd_string_cstr("A\n,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,"), &csv, &line);
	rt_test_expect_true(run, st == DD_TOO_LARGE && line == 1 && csv.rows == NULL,
	                    dd_string_cstr("33 columns are rejected instead of silently truncated"));
}

static void should_style_implementation_files_and_markdown_source(rt_test_run* run)
{
	static const char* const paths[] = {"detail/widget.ipp", "detail/widget.TPP", "kernel.cuh", "kernel.cu", "app.mm"};
	for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i)
	{
		const txt_language lang = rt_code_syntax_of(dd_string_cstr(paths[i]));
		txt_block blocks[32];
		size_t count = 0;
		(void)txt_highlight_line(lang, 0, dd_string_cstr("void draw();"), (txt_block_slice){blocks, 32}, &count);
		bool styled = false;
		for (size_t j = 0; j < count; ++j)
			if (blocks[j].pos == 5 && blocks[j].style == TXT_STYLE_CODE_FUNCTION) styled = true;
		rt_test_expect_true(run, styled, dd_string_cstr(paths[i]));
	}
	rt_test_expect_equal_size(run, TXT_LANG_MARKDOWN, rt_code_syntax_of(dd_string_cstr("notes.markdown")),
	                          dd_string_cstr("Markdown source keeps its own syntax in Edit"));
}

static void should_style_implementation_files_and_markdown_source_case(dd_test* t)
{
	rt_test_case(t, should_style_implementation_files_and_markdown_source);
}

static void should_name_the_identifier_under_the_caret_case(dd_test* t)
{
	rt_test_case(t, should_name_the_identifier_under_the_caret);
}

static void should_name_nothing_between_separators_case(dd_test* t)
{
	rt_test_case(t, should_name_nothing_between_separators);
}

static void should_parse_csv_records_without_losing_their_source_case(dd_test* t)
{
	rt_test_case(t, should_parse_csv_records_without_losing_their_source);
}

static void should_refuse_a_partial_csv_preview_case(dd_test* t)
{
	rt_test_case(t, should_refuse_a_partial_csv_preview);
}

static const dd_test_case cases[] = {
	{"should_name_the_identifier_under_the_caret", should_name_the_identifier_under_the_caret_case},
	{"should_style_implementation_files_and_markdown_source", should_style_implementation_files_and_markdown_source_case},
	{"should_name_nothing_between_separators", should_name_nothing_between_separators_case},
	{"should_parse_csv_records_without_losing_their_source", should_parse_csv_records_without_losing_their_source_case},
	{"should_refuse_a_partial_csv_preview", should_refuse_a_partial_csv_preview_case},
};

const dd_test_suite rt_docview_suite = {"docview", cases, sizeof cases / sizeof cases[0]};
