// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Find case of tests.cpp, on the document's buffer: the next match after the selection, the previous one, the wrap at
// either end and smart case. The address box and the messages are the window's cases.

#include "rt_find.h"

#include "rt_test_support.h"

#include "rt_app.h"

#include <string.h>

static txt_buffer* buffer_with(const char* text)
{
	txt_buffer* buffer = NULL;
	const txt_buffer_config config = {.alloc = rt_alloc()};
	if (txt_buffer_create(&config, rt_alloc(), &buffer) != DD_OK) return NULL;
	if (txt_buffer_set_text(buffer, dd_string_cstr(text)) != DD_OK)
	{
		txt_buffer_destroy(buffer, rt_alloc());
		return NULL;
	}
	return buffer;
}

static void select_match(txt_buffer* buffer, int32_t line, int32_t column, int32_t length)
{
	txt_buffer_select(buffer, (txt_selection){{column, line}, {column + length, line}});
}

static void should_find_text_in_the_document(rt_test_run* run)
{
	txt_buffer* buffer = buffer_with("int one;\nint two;\nint three;");
	if (buffer == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the buffer could be made"));
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	rt_find_step step;

	// The first match is selected; the next one after it, then the one before it again
	select_match(buffer, 0, 0, 3);
	if (rt_find_in_buffer(buffer, dd_string_cstr("int"), false, &scratch, &step))
	{
		rt_test_expect_equal_size(run, 1, (size_t)step.line, dd_string_cstr("F3 goes to the next match's line"));
		rt_test_expect_equal_size(run, 0, (size_t)step.column, dd_string_cstr("at its column"));
		rt_test_expect_equal_size(run, 3, (size_t)step.count, dd_string_cstr("three matches in the document"));
		rt_test_expect_equal_size(run, 1, step.index, dd_string_cstr("the second of them"));
		rt_test_expect_true(run, !step.wrapped, dd_string_cstr("no wrap in the middle"));
	}
	select_match(buffer, 1, 0, 3);
	if (rt_find_in_buffer(buffer, dd_string_cstr("int"), true, &scratch, &step))
		rt_test_expect_equal_size(run, 0, (size_t)step.line, dd_string_cstr("Shift+F3 goes back to the first"));

	dd_arena_free(&scratch);
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_wrap_a_find_from_the_last_match_to_the_first(rt_test_run* run)
{
	txt_buffer* buffer = buffer_with("int one;\nint two;\nint three;");
	if (buffer == NULL) return;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	rt_find_step step;
	select_match(buffer, 2, 0, 3);
	if (rt_find_in_buffer(buffer, dd_string_cstr("int"), false, &scratch, &step))
	{
		rt_test_expect_equal_size(run, 0, (size_t)step.line, dd_string_cstr("the first match again"));
		rt_test_expect_true(run, step.wrapped, dd_string_cstr("the search wrapped round to the top"));
	}
	dd_arena_free(&scratch);
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_match_a_capital_letter_exactly(rt_test_run* run)
{
	txt_buffer* buffer = buffer_with("int one;\nint two;\nint three;");
	if (buffer == NULL) return;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	rt_find_step step;
	select_match(buffer, 0, 0, 0);
	rt_test_expect_true(run, !rt_find_in_buffer(buffer, dd_string_cstr("Int"), false, &scratch, &step),
	                    dd_string_cstr("a query with a capital letter matches case exactly"));
	rt_test_expect_true(run, rt_find_in_buffer(buffer, dd_string_cstr("int"), false, &scratch, &step) && step.count == 3,
	                    dd_string_cstr("a query without one matches any case"));
	dd_arena_free(&scratch);
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_refresh_highlights_after_replacing_a_line(rt_test_run* run)
{
	txt_buffer* buffer = buffer_with("start needle needle\nend");
	if (!rt_test_expect_true(run, buffer != NULL, dd_string_cstr("the document opens")))
	{
		return;
	}
	rt_app* app = rt_state();
	const rt_find_state saved = app->find;
	app->find = (rt_find_state){0};
	const txt_selection* highlights = NULL;
	size_t count = 0;
	if (rt_test_expect_true(run, rt_find_set(dd_string_cstr("needle")) == DD_OK &&
	                            rt_find_ranges(buffer, &highlights, &count) == DD_OK && count == 2,
	                       dd_string_cstr("both matches are marked")))
	{
		rt_test_expect_true(run, highlights[0].start.x == 6 && highlights[1].start.x == 13,
		                    dd_string_cstr("their positions are UTF-8 byte offsets"));
	}
	if (rt_test_expect_true(run, txt_buffer_set_text(buffer, dd_string_cstr("needle moved\nend")) == DD_OK &&
	                            rt_find_ranges(buffer, &highlights, &count) == DD_OK && count == 1,
	                       dd_string_cstr("replacing text with the same line count invalidates the matches")))
	{
		rt_test_expect_equal_i64(run, 0, highlights[0].start.x, dd_string_cstr("only the new position remains"));
	}
	rt_test_expect_true(run, rt_find_set((dd_string){0}) == DD_OK &&
	                        rt_find_ranges(buffer, &highlights, &count) == DD_OK && count == 0,
	                    dd_string_cstr("clearing the query removes all highlights"));
	rt_find_stop();
	app->find = saved;
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_find_text_in_the_document_case(dd_test* t)
{
	rt_test_case(t, should_find_text_in_the_document);
}

static void should_wrap_a_find_from_the_last_match_to_the_first_case(dd_test* t)
{
	rt_test_case(t, should_wrap_a_find_from_the_last_match_to_the_first);
}

static void should_match_a_capital_letter_exactly_case(dd_test* t)
{
	rt_test_case(t, should_match_a_capital_letter_exactly);
}

static void should_refresh_highlights_after_replacing_a_line_case(dd_test* t)
{
	rt_test_case(t, should_refresh_highlights_after_replacing_a_line);
}

static const dd_test_case cases[] = {
	{"should_find_text_in_the_document", should_find_text_in_the_document_case},
	{"should_wrap_a_find_from_the_last_match_to_the_first", should_wrap_a_find_from_the_last_match_to_the_first_case},
	{"should_match_a_capital_letter_exactly", should_match_a_capital_letter_exactly_case},
	{"should_refresh_highlights_after_replacing_a_line", should_refresh_highlights_after_replacing_a_line_case},
};

const dd_test_suite rt_find_suite = {"find", cases, sizeof cases / sizeof cases[0]};
