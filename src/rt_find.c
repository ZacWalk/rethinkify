// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. Find in the document (app.cpp's find_next and select_match). Each step finds every match of the query in the
// active document's lines (rt_quick_find_text: smart case, as the editor's find has it) and selects the match after the
// selection (rt_quick_next_match), wrapping at either end. The matches are found on the UI thread at each step, as C++ does.

#include "rt_find.h"

#include "rt_app.h"
#include "rt_changes.h"
#include "rt_chrome.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_quick.h"

#include "libdesktop/text/buffer.h"

#include <string.h>

// A query with a capital letter matches case exactly (smart case); the message says so when nothing matches.
static bool has_capital(dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
		if (text.p[i] >= 'A' && text.p[i] <= 'Z') return true;
	return false;
}

static dd_status collect_matches(const txt_buffer* buffer, dd_string query, dd_arena* scratch, rt_quick_match** out,
                                 size_t* count)
{
	*out = NULL;
	*count = 0;
	if (query.len == 0) return DD_OK;
	const size_t lines_count = txt_buffer_line_count(buffer);
	dd_string* lines = dd_arena_array(scratch, lines_count, sizeof *lines, _Alignof(dd_string));
	if (lines == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < lines_count; ++i)
	{
		lines[i] = txt_buffer_line(buffer, i);
	}
	const size_t capacity = rt_quick_find_text(lines, lines_count, query, SIZE_MAX, NULL);
	if (capacity != 0)
	{
		rt_quick_match* matches = dd_arena_array(scratch, capacity, sizeof *matches, _Alignof(rt_quick_match));
		if (matches == NULL) return DD_NO_MEMORY;
		*count = rt_quick_find_text(lines, lines_count, query, capacity, matches);
		*out = matches;
	}
	return DD_OK;
}

bool rt_find_in_buffer(txt_buffer* buffer, dd_string query, bool backwards, dd_arena* scratch, rt_find_step* out)
{
	rt_quick_match* matches = NULL;
	size_t count = 0;
	if (collect_matches(buffer, query, scratch, &matches, &count) != DD_OK || count == 0) return false;

	// The selection as the document holds it, anchor and caret, before the step moves it
	const txt_selection raw = {txt_buffer_anchor(buffer), txt_buffer_cursor(buffer)};
	const int32_t index = rt_quick_next_match(matches, count, raw, !backwards);
	if (index < 0) return false;

	const rt_quick_match m = matches[index];
	const txt_selection before = txt_buffer_selection(buffer);
	out->line = m.line;
	out->column = m.column;
	out->length = m.length;
	out->index = (size_t)index;
	out->count = count;
	out->wrapped = !backwards ? (m.line < before.end.y || (m.line == before.end.y && m.column < before.end.x))
	                          : (m.line > before.start.y || (m.line == before.start.y && m.column >= before.start.x));
	return true;
}

// Whether a find applies now: a text document is the editor's (C++ can_find_in_document).
static bool can_find_here(const rt_app* app)
{
	return rt_docs_active(&app->docs) != NULL && app->flow.mode.content == RT_VIEW_EDIT_TEXT && !rt_changes_shown();
}

dd_status rt_find_set(dd_string text)
{
	rt_find_state* f = &rt_state()->find;
	if (f->query.cap == 0)
	{
		const dd_status st = rt_text_list_init(&f->query, 1);
		if (st != DD_OK) return st;
	}
	if (text.len == 0)
	{
		f->query.count = 0;
		f->searched = false;
		f->buffer = NULL;
		rt_flow_invalidate(RT_INVALID_DOCUMENT);
		return DD_OK;
	}
	const dd_status status = rt_text_list_push(&f->query, text);
	if (status == DD_OK)
	{
		f->buffer = NULL;
		rt_flow_invalidate(RT_INVALID_DOCUMENT);
	}
	return status;
}

dd_string rt_find_text(void)
{
	const rt_find_state* f = &rt_state()->find;
	return f->query.count != 0 ? rt_text_list_get(&f->query, 0) : ld_string_make(NULL, 0);
}

bool rt_find_next(bool backwards)
{
	rt_app* app = rt_state();
	rt_find_state* f = &app->find;
	const dd_string query = rt_find_text();
	if (query.len == 0 || !can_find_here(app)) return false;
	rt_doc* doc = rt_docs_active(&app->docs);
	if (doc == NULL) return false;
	txt_buffer* buffer = rt_doc_buffer(doc);
	if (f->scratch.chunk_size == 0) dd_arena_init_growable(&f->scratch, rt_alloc(), 64 * 1024);

	const dd_arena_mark mark = dd_arena_save(&f->scratch);
	rt_find_step step;
	const bool found = rt_find_in_buffer(buffer, query, backwards, &f->scratch, &step);
	f->searched = true;
	if (!found)
	{
		dd_slice_u8 storage = dd_arena_bytes(&f->scratch, query.len + 128);
		ld_string_buf b = ld_string_buf_make(storage);
		ld_string_buf_add(&b, dd_string_cstr("No match for '"));
		ld_string_buf_add(&b, query);
		ld_string_buf_add(&b, dd_string_cstr("'"));
		if (has_capital(query)) ld_string_buf_add(&b, dd_string_cstr(" (case counts: the text has a capital)"));
		rt_chrome_set_message(ld_string_buf_text(&b));
		dd_arena_restore(&f->scratch, mark);
		return false;
	}

	// The match is selected from its start to its end, with the caret at the end
	const txt_location start = {step.column, step.line};
	const txt_location end = {step.column + step.length, step.line};
	txt_buffer_select(buffer, (txt_selection){start, end});
	rt_docview_reveal(step.line);

	dd_slice_u8 storage = dd_arena_bytes(&f->scratch, query.len + 160);
	ld_string_buf b = ld_string_buf_make(storage);
	ld_string_buf_add(&b, dd_string_cstr("Match "));
	ld_string_buf_add_u64(&b, (uint64_t)step.index + 1);
	ld_string_buf_add(&b, dd_string_cstr(" of "));
	ld_string_buf_add_u64(&b, (uint64_t)step.count);
	ld_string_buf_add(&b, dd_string_cstr(" for '"));
	ld_string_buf_add(&b, query);
	ld_string_buf_add(&b, dd_string_cstr("'"));
	if (step.wrapped) ld_string_buf_add(&b, dd_string_cstr(backwards ? ", from the bottom" : ", from the top"));
	rt_chrome_set_message(ld_string_buf_text(&b));
	dd_arena_restore(&f->scratch, mark);
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
	return true;
}

dd_status rt_find_ranges(const txt_buffer* buffer, const txt_selection** ranges, size_t* count)
{
	rt_app* app = rt_state();
	rt_find_state* f = &app->find;
	const dd_string query = rt_find_text();
	*ranges = NULL;
	*count = 0;
	if (query.len == 0)
	{
		return DD_OK;
	}
	const uint64_t revision = txt_buffer_revision(buffer);
	const uint64_t document_clock = app->docs.clock;
	if (f->buffer != buffer || f->revision != revision || f->document_clock != document_clock)
	{
		if (f->scratch.chunk_size == 0) dd_arena_init_growable(&f->scratch, rt_alloc(), 64 * 1024);
		const dd_arena_mark mark = dd_arena_save(&f->scratch);
		rt_quick_match* matches = NULL;
		size_t n = 0;
		dd_status status = collect_matches(buffer, query, &f->scratch, &matches, &n);
		if (status == DD_OK)
		{
			dd_arena_free(&f->ranges_arena);
			dd_arena_init_growable(&f->ranges_arena, rt_alloc(), 16 * 1024);
			f->buffer = NULL;
			txt_selection* result = n == 0
			                            ? NULL
			                            : dd_arena_array(&f->ranges_arena, n, sizeof *result, _Alignof(txt_selection));
			if (n != 0 && result == NULL)
			{
				status = DD_NO_MEMORY;
			}
			else
			{
				for (size_t i = 0; i < n; ++i)
				{
					const rt_quick_match m = matches[i];
					result[i] = (txt_selection){{m.column, m.line}, {m.column + m.length, m.line}};
				}
				f->ranges = result;
				f->count = n;
				f->buffer = buffer;
				f->revision = revision;
				f->document_clock = document_clock;
			}
		}
		dd_arena_restore(&f->scratch, mark);
		if (status != DD_OK)
		{
			return status;
		}
	}
	*ranges = f->ranges;
	*count = f->count;
	return DD_OK;
}

void rt_find_stop(void)
{
	rt_find_state* f = &rt_state()->find;
	rt_text_list_free(&f->query);
	dd_arena_free(&f->scratch);
	dd_arena_free(&f->ranges_arena);
	*f = (rt_find_state){0};
}
