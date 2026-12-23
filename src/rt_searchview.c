// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The Search tab (view_list_search.h): the query box, the count line, and the newest answer's hits grouped by
// file, as a tree. A file's group stays collapsed across searches, kept by the file's path, as C++ keeps it. The match
// within a hit's line is not highlighted: a tree's record has no range to mark.
#include "rt_searchview.h"

#include "rt_app.h"
#include "rt_flow.h"
#include "rt_icons.h"
#include "rt_menu.h"
#include "rt_path.h"
#include "rt_search.h"
#include "rt_sidebar.h"

#include "libdesktop/platform/clipboard.h"
#include "libdesktop/sys/launch.h"

#include <string.h>

// The query version the box was last given, so a query the application sets reaches it once.
static uint64_t shown_query_version;

// A record's key. A file's group is 2 * file + 2 and a hit is 2 * index + 3: an even and an odd key, neither of them zero.
static uint64_t group_key(uint32_t file)
{
	return (uint64_t)file * 2 + 2;
}

static uint64_t hit_key(size_t index)
{
	return (uint64_t)index * 2 + 3;
}

static bool is_group_key(uint64_t key)
{
	return (key & 1) == 0;
}

// A file's run of hits: the scan reads the files in turn, so the hits of one file are next to each other.
typedef struct group
{
	uint32_t file;
	size_t first; // the index of its first hit
	size_t count;
} group;

// The group that begins at hit *next, which moves past it. False when no hit is left.
static bool next_group(size_t* next, group* out)
{
	const size_t total = rt_search_count();
	rt_search_hit hit;
	if (*next >= total || !rt_search_at(*next, &hit)) return false;
	out->file = hit.file;
	out->first = *next;
	out->count = 0;
	while (*next < total && rt_search_at(*next, &hit) && hit.file == out->file)
	{
		out->count += 1;
		*next += 1;
	}
	return true;
}

// FNV-1a of a file's relative path: the key its collapsed state is kept by.
static uint64_t path_hash(dd_string path)
{
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	for (size_t i = 0; i < path.len; ++i) hash = (hash ^ path.p[i]) * UINT64_C(0x100000001b3);
	return hash;
}

static bool is_collapsed(const rt_search_state* ss, uint64_t hash)
{
	for (size_t i = 0; i < ss->collapsed_count; ++i)
		if (ss->collapsed[i] == hash) return true;
	return false;
}

// Records whether a file's group is collapsed. Past RT_SEARCH_COLLAPSED_MAX files, the oldest record is forgotten.
static void set_collapsed(rt_search_state* ss, uint64_t hash, bool collapsed)
{
	for (size_t i = 0; i < ss->collapsed_count; ++i)
	{
		if (ss->collapsed[i] != hash) continue;
		if (collapsed) return;
		memmove(&ss->collapsed[i], &ss->collapsed[i + 1], (ss->collapsed_count - i - 1) * sizeof ss->collapsed[0]);
		ss->collapsed_count -= 1;
		return;
	}
	if (!collapsed) return;
	if (ss->collapsed_count == RT_SEARCH_COLLAPSED_MAX)
	{
		memmove(&ss->collapsed[0], &ss->collapsed[1], (RT_SEARCH_COLLAPSED_MAX - 1) * sizeof ss->collapsed[0]);
		ss->collapsed_count -= 1;
	}
	ss->collapsed[ss->collapsed_count] = hash;
	ss->collapsed_count += 1;
}

static bool group_expanded(const rt_search_state* ss, uint32_t file)
{
	return !is_collapsed(ss, path_hash(rt_search_file_path(file)));
}

static void set_group(rt_search_state* ss, uint32_t file, bool expanded)
{
	set_collapsed(ss, path_hash(rt_search_file_path(file)), !expanded);
	rt_flow_invalidate(RT_INVALID_LISTS);
}

void rt_searchview_expand_all(bool expanded)
{
	rt_search_state* ss = &rt_state()->search;
	size_t next = 0;
	group g;
	while (next_group(&next, &g)) set_collapsed(ss, path_hash(rt_search_file_path(g.file)), !expanded);
	rt_flow_invalidate(RT_INVALID_LISTS);
}

void rt_searchview_refresh(void)
{
	rt_search_note_changed();
	(void)rt_search_request(rt_state()->search.query);
}

static dd_arena* reset_rows(rt_search_state* ss)
{
	if (!ss->rows_ready)
	{
		dd_arena_init_growable(&ss->rows, rt_alloc(), 16 * 1024);
		ss->rows_base = dd_arena_save(&ss->rows);
		ss->rows_ready = true;
	}
	dd_arena_restore(&ss->rows, ss->rows_base);
	return &ss->rows;
}

static uint8_t record_state(const rt_search_state* ss, uint64_t key, bool open)
{
	return rt_sidebar_item_state(ss->cursor == key, ss->cursor == key, open);
}

static uint32_t search_mode_tab_id(rt_search_mode mode)
{
	switch (mode)
	{
	case RT_SEARCH_TEXT: return RT_SIDE_MODE_TEXT;
	case RT_SEARCH_WORD: return RT_SIDE_MODE_WORD;
	case RT_SEARCH_REFS: return RT_SIDE_MODE_REFS;
	}
	return RT_SIDE_MODE_TEXT;
}

void rt_searchview_show(dd_string query, rt_search_mode mode, bool focus_query)
{
	// Copy query onto the stack first: callers frequently pass a slice into an open document line.
	uint8_t copy[RT_SIDE_QUERY_TEXT];
	dd_string owned = {0};
	if (query.len != 0)
	{
		const size_t len = query.len < sizeof copy ? query.len : sizeof copy;
		memcpy(copy, query.p, len);
		owned = dd_string_make(copy, len);
	}
	rt_flow_set_search(true);
	if (owned.len != 0) (void)rt_search_run(owned, mode, true);
	else (void)rt_search_set_mode(mode);
	rt_sidebar_view* v = &rt_state()->sidebar.view;
	if (focus_query && ui_view_shown(&v->view))
	{
		v->tabs.selected = RT_SIDE_TAB_SEARCH;
		v->pages.shown = (uint32_t)RT_TAB_SEARCH;
		v->search_mode.selected = search_mode_tab_id(rt_search_get_mode());
		if (owned.len != 0)
		{
			shown_query_version = rt_state()->search.query_version;
			(void)ui_set_text(&v->view, RT_SIDE_QUERY, owned);
		}
		ui_update(&v->view, RT_SIDE_PAGES);
		(void)ui_focus(&v->view, RT_SIDE_QUERY);
	}
}

static dd_string display_file_path(dd_arena* arena, dd_string path)
{
	const dd_string root = rt_flow_root();
	if (root.len != 0 && path.len > root.len && rt_path_contains(root, path))
	{
		size_t skip = root.len;
		if (!rt_path_is_separator(root.p[root.len - 1]) && skip < path.len && rt_path_is_separator(path.p[skip]))
			++skip;
		const size_t len = path.len - skip;
		uint8_t* out = dd_arena_alloc_uninit(arena, len, 1);
		if (out != NULL)
		{
			for (size_t i = 0; i < len; ++i)
				out[i] = rt_path_is_separator(path.p[skip + i]) ? (uint8_t)'/' : path.p[skip + i];
			return dd_string_make(out, len);
		}
	}
	return path;
}

void rt_searchview_bind(void)
{
	rt_search_state* ss = &rt_state()->search;
	rt_sidebar_view* v = &rt_state()->sidebar.view;
	v->search_mode.selected = search_mode_tab_id(ss->mode);
	if (shown_query_version != ss->query_version)
	{
		shown_query_version = ss->query_version;
		(void)ui_set_text(&v->view, RT_SIDE_QUERY, ss->query);
	}

	dd_arena* arena = reset_rows(ss);
	size_t total = 0;
	size_t file_count = 0;
	size_t next = 0;
	group g;
	while (next_group(&next, &g))
	{
		total += 1 + g.count;
		file_count += 1;
	}

	// The count line: reflects the active mode and result count.
	ld_string_buf line = ld_string_buf_make(
		dd_slice_u8_make((uint8_t*)v->search_count_text, sizeof v->search_count_text - 1));
	if (ss->searched.len != 0 && ss->searched_mode == ss->mode && ss->searched.len == ss->query.len &&
	    (ss->query.len == 0 || memcmp(ss->searched.p, ss->query.p, ss->query.len) == 0))
	{
		const size_t hits = rt_search_count();
		const bool refs = ss->searched_mode == RT_SEARCH_REFS;
		if (hits == 0)
		{
			ld_string_buf_add(&line, refs ? dd_string_cstr("No references found") : dd_string_cstr("No results"));
		}
		else
		{
			ld_string_buf_add_u64(&line, hits);
			if (refs)
				ld_string_buf_add(&line, hits == 1 ? dd_string_cstr(" reference") : dd_string_cstr(" references"));
			else ld_string_buf_add(&line, hits == 1 ? dd_string_cstr(" result") : dd_string_cstr(" results"));
			if (file_count != 0)
			{
				ld_string_buf_add(&line, dd_string_cstr(" in "));
				ld_string_buf_add_u64(&line, file_count);
				ld_string_buf_add(&line, file_count == 1 ? dd_string_cstr(" file") : dd_string_cstr(" files"));
			}
			if (rt_search_capped()) ld_string_buf_add(&line, dd_string_cstr(" (limit reached)"));
		}
	}
	else if (ss->query.len != 0)
	{
		ld_string_buf_add(&line, dd_string_cstr("Searching..."));
	}
	else
	{
		ld_string_buf_add(&line, ss->mode == RT_SEARCH_REFS ? dd_string_cstr("Type a symbol to find references")
		                                                    : dd_string_cstr("Type to search the files"));
	}
	v->search_count_text[ld_string_buf_text(&line).len] = 0;

	rt_side_record* records = total == 0 ? NULL
	                                     : dd_arena_array(arena, total, sizeof *records, _Alignof(rt_side_record));
	if (total != 0 && records == NULL) return;
	uint32_t n = 0;
	next = 0;
	while (next_group(&next, &g))
	{
		rt_side_record* header = &records[n++];
		memset(header, 0, sizeof *header);
		header->key = group_key(g.file);
		header->title = display_file_path(arena, rt_search_file_path(g.file));
		ld_string_buf cb = ld_string_buf_make(dd_arena_bytes(arena, 24));
		ld_string_buf_add_u64(&cb, g.count);
		header->badge = ld_string_buf_text(&cb);
		header->icon = RT_ICON_DOCUMENT;
		header->has_children = true;
		header->state = record_state(ss, header->key, group_expanded(ss, g.file));
		for (size_t h = g.first; h < g.first + g.count; ++h)
		{
			rt_search_hit hit;
			rt_side_record* r = &records[n++];
			memset(r, 0, sizeof *r);
			r->key = hit_key(h);
			r->depth = 1;
			r->state = record_state(ss, r->key, false);
			if (!rt_search_at(h, &hit)) continue;
			const dd_string text = rt_search_hit_text(&hit);
			ld_string_buf t = ld_string_buf_make(dd_arena_bytes(arena, text.len + 24));
			ld_string_buf_add_u64(&t, (uint64_t)hit.line + 1);
			ld_string_buf_add(&t, dd_string_cstr(": "));
			ld_string_buf_add(&t, text);
			r->title = ld_string_buf_text(&t);
		}
	}
	(void)rt_sidebar_bind(RT_SIDE_RESULTS, records, n, NULL);
}

// Opens a hit at its match, as C++ opens a result: the file at the line, with the match selected.
static bool open_hit(const rt_search_hit* hit)
{
	return rt_flow_open_range(rt_search_file_path(hit->file), (int32_t)hit->line, (int32_t)hit->column,
	                          (int32_t)hit->length) == DD_OK;
}

// The hit with key opened; and with entered, the editor takes the keyboard.
static void open_key(rt_search_state* ss, uint64_t key, bool entered)
{
	const size_t index = (size_t)((key - 3) / 2);
	rt_search_hit hit;
	if (!rt_search_at(index, &hit)) return;
	ss->selected = index;
	if (open_hit(&hit) && !entered) rt_flow_set_focus(RT_FOCUS_LIST);
}

bool rt_searchview_step(bool forward)
{
	rt_search_state* ss = &rt_state()->search;
	const size_t count = rt_search_count();
	if (count == 0) return false;
	size_t next = 0;
	if (ss->selected >= count) next = forward ? 0 : count - 1;
	else if (forward) next = ss->selected + 1 < count ? ss->selected + 1 : 0;
	else next = ss->selected > 0 ? ss->selected - 1 : count - 1;

	rt_search_hit hit;
	if (!rt_search_at(next, &hit)) return false;
	ss->selected = next;
	// The hit is shown: its file's group opens, and the hit becomes the tree's cursor
	if (!group_expanded(ss, hit.file)) set_group(ss, hit.file, true);
	ss->cursor = hit_key(next);
	ss->anchor = ss->cursor;
	rt_sidebar_view* v = &rt_state()->sidebar.view;
	v->results.items.focus = ss->cursor;
	v->results.items.anchor = ss->cursor;
	rt_flow_invalidate(RT_INVALID_LISTS);
	if (ui_view_shown(&v->view)) ui_reveal(&v->view, RT_SIDE_RESULTS, ss->cursor);
	return open_hit(&hit);
}

uint32_t rt_searchview_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	(void)reply;
	rt_search_state* ss = &rt_state()->search;
	if (e->id == RT_SIDE_QUERY)
	{
		if (e->type == UI_EV_CHANGE)
		{
			(void)rt_search_typed(e->in.text);
			return UI_DONE;
		}
		if (e->type == UI_EV_COMMIT)
		{
			(void)rt_searchview_step(true);
			return UI_DONE;
		}
		return UI_DEFAULT;
	}
	switch (e->type)
	{
	case UI_EV_SELECT:
	{
		const uint64_t key = e->in.selection.focus;
		if (key == 0 || key == ss->cursor) return UI_DONE;
		ss->cursor = key;
		ss->anchor = e->in.selection.anchor;
		if (!is_group_key(key) && e->in.selection.count <= 1) open_key(ss, key, false);
		return UI_DONE;
	}
	case UI_EV_OPEN:
		if (is_group_key(e->item))
		{
			const uint32_t file = (uint32_t)((e->item - 2) / 2);
			set_group(ss, file, !group_expanded(ss, file));
		}
		else open_key(ss, e->item, true);
		return UI_DONE;
	case UI_EV_EXPAND:
	case UI_EV_COLLAPSE:
		if (is_group_key(e->item)) set_group(ss, (uint32_t)((e->item - 2) / 2), e->type == UI_EV_EXPAND);
		return UI_DONE;
	case UI_EV_CONTEXT: rt_menu_open_side(view, RT_SIDE_RESULTS, e->item, e->in.point); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

dd_string rt_searchview_path_of(uint64_t key)
{
	if (key == 0) return (dd_string){0};
	if (is_group_key(key)) return rt_search_file_path((uint32_t)((key - 2) / 2));
	rt_search_hit hit;
	if (!rt_search_at((size_t)((key - 3) / 2), &hit)) return (dd_string){0};
	return rt_search_file_path(hit.file);
}

bool rt_searchview_is_group(uint64_t key)
{
	return key != 0 && is_group_key(key);
}

bool rt_searchview_expanded(uint64_t key)
{
	return rt_searchview_is_group(key) && group_expanded(&rt_state()->search, (uint32_t)((key - 2) / 2));
}

// A hit's location as Copy Location puts it: its file, its line from 1, and its text.
static void copy_location(uint64_t key)
{
	rt_search_hit hit;
	if (!rt_search_at((size_t)((key - 3) / 2), &hit)) return;
	const dd_string path = rt_search_file_path(hit.file);
	const dd_string text = rt_search_hit_text(&hit);
	size_t bytes = 0;
	if (!dd_add_size(path.len, text.len, &bytes) || !dd_add_size(bytes, 32, &bytes) || bytes > PTRDIFF_MAX)
	{
		rt_flow_message(dd_string_cstr("The search location is too long to copy."));
		return;
	}
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 4096);
	const dd_slice_u8 storage = dd_arena_bytes(&arena, bytes);
	if (storage.p == NULL)
	{
		rt_flow_message(dd_string_cstr("Could not copy the search location."));
		dd_arena_free(&arena);
		return;
	}
	ld_string_buf b = ld_string_buf_make(storage);
	ld_string_buf_add(&b, path);
	ld_string_buf_add(&b, dd_string_cstr("("));
	ld_string_buf_add_u64(&b, (uint64_t)hit.line + 1);
	ld_string_buf_add(&b, dd_string_cstr("): "));
	ld_string_buf_add(&b, text);
	const pf_clip_data data = {.text = ld_string_buf_text(&b)};
	if (pf_clipboard_set(&data) != DD_OK) rt_flow_message(dd_string_cstr("Could not copy the search location."));
	dd_arena_free(&arena);
}

void rt_searchview_menu_run(uint32_t op, uint64_t key)
{
	rt_search_state* ss = &rt_state()->search;
	const dd_string path = rt_searchview_path_of(key);
	dd_error error = {0};
	switch ((rt_side_op)op)
	{
	case RT_SIDE_OP_COPY:
		if (rt_searchview_is_group(key))
		{
			const pf_clip_data data = {.text = path};
			if (path.len > 0) (void)pf_clipboard_set(&data);
		}
		else if (key != 0) copy_location(key);
		break;
	case RT_SIDE_OP_TOGGLE:
		if (rt_searchview_is_group(key))
		{
			const uint32_t file = (uint32_t)((key - 2) / 2);
			set_group(ss, file, !group_expanded(ss, file));
		}
		break;
	case RT_SIDE_OP_OPEN:
		if (key != 0 && !is_group_key(key))
		{
			rt_flow_record();
			open_key(ss, key, false);
		}
		break;
	case RT_SIDE_OP_REVEAL:
		if (path.len > 0) (void)sys_reveal_path(path, &error);
		break;
	case RT_SIDE_OP_EXPAND_ALL: rt_searchview_expand_all(true); break;
	case RT_SIDE_OP_COLLAPSE_ALL: rt_searchview_expand_all(false); break;
	case RT_SIDE_OP_REFRESH_SEARCH: rt_searchview_refresh(); break;
	case RT_SIDE_OP_COLLAPSE_FOLDERS:
	case RT_SIDE_OP_SHOW_CHANGES:
	case RT_SIDE_OP_TOGGLE_REVIEWED: break;
	}
}
