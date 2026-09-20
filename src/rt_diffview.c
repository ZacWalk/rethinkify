// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The diff view (view_diff.cpp) on libdesktop's UI_DIFF: two txt_buffers and the ui_hunk runs between them,
// built from rt_changes_current and bound to the documents view's UI_DIFF control.
#include "rt_diffview.h"

#include "rt_app.h"
#include "rt_changes.h"
#include "rt_diff.h"
#include "rt_docview.h"
#include "rt_flow.h"
#include "rt_menu.h"
#include "rt_path.h"

#include "libdesktop/text/buffer.h"
#include "libdesktop/text/syntax.h"

#include <string.h>

typedef struct diffview_cache
{
	txt_buffer* left;
	txt_buffer* right;
	const rt_changes_model* bound_model;
	uint32_t generation;
	dd_arena arena;
	dd_arena_mark mark;
	bool ready;
} diffview_cache;

static diffview_cache dv;

static void ensure_arena(void)
{
	if (!dv.ready)
	{
		dd_arena_init_growable(&dv.arena, rt_alloc(), 16 * 1024);
		dv.mark = dd_arena_save(&dv.arena);
		dv.ready = true;
	}
}

static dd_status fill_side(txt_buffer** target, const dd_block* block, const dd_ref* refs, size_t count)
{
	if (*target == NULL)
	{
		const txt_buffer_config cfg = {.alloc = rt_alloc()};
		const dd_status st = txt_buffer_create(&cfg, rt_alloc(), target);
		if (st != DD_OK) return st;
	}
	if (count == 0) return txt_buffer_set_text(*target, dd_string_make(NULL, 0));

	size_t total = count - 1; // '\n' between lines
	for (size_t i = 0; i < count; ++i)
	{
		const dd_view_u8 line = dd_block_bytes(block, refs[i]);
		if (!dd_add_size(total, line.len, &total)) return DD_LIMIT;
	}
	const dd_arena_mark mark = dd_arena_save(&dv.arena);
	const dd_slice_u8 buf = dd_arena_bytes(&dv.arena, total != 0 ? total : 1);
	if (buf.p == NULL)
	{
		dd_arena_restore(&dv.arena, mark);
		return DD_NO_MEMORY;
	}
	size_t at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (i != 0) buf.p[at++] = '\n';
		const dd_view_u8 line = dd_block_bytes(block, refs[i]);
		if (line.len != 0) memcpy(buf.p + at, line.p, line.len);
		at += line.len;
	}
	const dd_status status = txt_buffer_set_text(*target, dd_string_make(buf.p, total));
	dd_arena_restore(&dv.arena, mark);
	return status;
}

static ui_hunk* build_hunks(const rt_diff_row* rows, size_t row_count, uint32_t* out_count)
{
	*out_count = 0;
	if (row_count == 0) return NULL;
	ui_hunk* hunks = dd_arena_array(&dv.arena, row_count, sizeof *hunks, _Alignof(ui_hunk));
	if (hunks == NULL) return NULL;
	uint32_t hunk_count = 0;
	uint32_t left_at = 0;
	uint32_t right_at = 0;
	size_t i = 0;
	while (i < row_count)
	{
		if (rows[i].kind == RT_DIFF_SAME)
		{
			uint32_t n = 0;
			while (i + n < row_count && rows[i + n].kind == RT_DIFF_SAME) ++n;
			hunks[hunk_count++] = (ui_hunk){
				.left_first = left_at,
				.left_count = n,
				.right_first = right_at,
				.right_count = n,
				.kind = UI_HUNK_SAME,
			};
			left_at += n;
			right_at += n;
			i += n;
		}
		else
		{
			uint32_t lc = 0;
			uint32_t rc = 0;
			while (i < row_count && rows[i].kind != RT_DIFF_SAME)
			{
				if (rows[i].left >= 0) ++lc;
				if (rows[i].right >= 0) ++rc;
				++i;
			}
			const uint32_t kind = (lc > 0 && rc > 0) ? (uint32_t)UI_HUNK_CHANGED
			                      : (lc == 0)        ? (uint32_t)UI_HUNK_ADDED
			                                         : (uint32_t)UI_HUNK_REMOVED;
			hunks[hunk_count++] = (ui_hunk){
				.left_first = left_at,
				.left_count = lc,
				.right_first = right_at,
				.right_count = rc,
				.kind = kind,
			};
			left_at += lc;
			right_at += rc;
		}
	}
	*out_count = hunk_count;
	return hunks;
}

// The model pairs replacements. Inline displays all removals in a hunk before its additions.
static size_t map_row(const ui_diff_state* st, size_t row, bool to_model, size_t* change)
{
	size_t paired = 0;
	size_t shown = 0;
	size_t changes = 0;
	for (uint32_t i = 0; i < st->diff.hunk_count; ++i)
	{
		const ui_hunk* h = &st->diff.hunks[i];
		const bool same = h->kind == UI_HUNK_SAME;
		const bool stacked = st->unified != 0 && !same;
		const size_t count = h->left_count > h->right_count ? h->left_count : h->right_count;
		const size_t height = stacked ? (size_t)h->left_count + h->right_count : count;
		if (to_model && row < shown + height)
		{
			if (change != NULL) *change = same ? RT_DIFF_NO_CHANGE : changes;
			const size_t offset = row - shown;
			return paired + (stacked && offset >= h->left_count ? offset - h->left_count : offset);
		}
		if (!to_model && row < paired + count)
		{
			const size_t offset = row - paired;
			const bool right = offset >= h->left_count || (st->side != 0 && offset < h->right_count);
			return shown + offset + (stacked && right ? h->left_count : 0);
		}
		paired += count;
		shown += height;
		if (!same) ++changes;
	}
	return RT_DIFF_NO_CHANGE;
}

void rt_diffview_sync(ui_view* view, uint32_t id)
{
	if (view == NULL || !ui_view_shown(view)) return;
	rt_app* app = rt_state();
	const rt_changes_model* m = rt_changes_current();
	if (m == NULL)
	{
		if (dv.bound_model != NULL)
		{
			ui_unbind(view, id);
			dv.bound_model = NULL;
		}
		return;
	}
	ui_diff_state* st = (ui_diff_state*)ui_state(view, id);
	if (st == NULL) return;
	const bool switched = (st->unified != 0) != app->settings.inline_diff;
	st->unified = app->settings.inline_diff ? 1u : 0u;
	st->minimap = 1;
	if (dv.bound_model != m || st->diff.left == NULL)
	{
		ensure_arena();
		dd_arena_restore(&dv.arena, dv.mark);
		size_t left_count = 0;
		size_t right_count = 0;
		const dd_ref* left = dd_block_array(&m->block, m->left, sizeof(dd_ref), _Alignof(dd_ref), &left_count);
		const dd_ref* right = dd_block_array(&m->block, m->right, sizeof(dd_ref), _Alignof(dd_ref), &right_count);
		if (fill_side(&dv.left, &m->block, left, left_count) != DD_OK ||
		    fill_side(&dv.right, &m->block, right, right_count) != DD_OK)
		{
			return;
		}
		uint32_t hunk_count = 0;
		const ui_hunk* hunks = build_hunks(app->diff.rows.p, app->diff.rows.len, &hunk_count);
		const dd_string path = dd_block_string(&m->block, m->path);
		ui_diff diff;
		memset(&diff, 0, sizeof diff);
		diff.left = dv.left;
		diff.right = dv.right;
		diff.hunks = hunks;
		diff.hunk_count = hunk_count;
		diff.language = (uint32_t)txt_language_from_extension(rt_path_extension(rt_path_leaf(path)));
		diff.generation = ++dv.generation;
		if (ui_bind_diff(view, id, diff) != DD_OK) return;
		dv.bound_model = m;
	}
	else if (switched && ui_bind_diff(view, id, st->diff) != DD_OK) return;
	if (app->diff.cursor_row == RT_DIFF_NO_CHANGE) return;
	const size_t row = map_row(st, app->diff.cursor_row, false, NULL);
	if (row < st->rows && (switched || st->caret_row != row))
	{
		st->caret_row = (uint32_t)row;
		st->anchor_row = st->caret_row;
		ui_reveal(view, id, 0);
	}
}

uint32_t rt_diffview_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	(void)reply;
	rt_app* app = rt_state();
	switch (e->type)
	{
	case UI_EV_SELECT:
		app->diff.cursor_row = map_row(&app->docview.view.diff, (size_t)e->in.selection.focus, true,
		                               &app->diff.current_change);
		return UI_DONE;
	case UI_EV_OPEN:
	{
		const int32_t line = (int32_t)(e->item > 0 ? e->item - 1 : 0);
		const bool left = e->in.value == 0;
		const rt_diff_rows rows = app->diff.rows;
		for (size_t i = 0; i < rows.len; ++i)
		{
			const int32_t side_line = left ? rows.p[i].left : rows.p[i].right;
			if (side_line == line)
			{
				rt_changes_open_row(i);
				return UI_DONE;
			}
		}
		if (rows.len != 0) rt_changes_open_row(0);
		return UI_DONE;
	}
	case UI_EV_CONTEXT:
		rt_flow_set_focus(RT_FOCUS_DIFF);
		rt_menu_open_context(RT_VIEW_NONE, e->in.point);
		return UI_DONE;
	case UI_EV_VIEW: return UI_DONE;
	default: return UI_DEFAULT;
	}
}

void rt_diffview_reveal(int32_t line)
{
	rt_app* app = rt_state();
	const rt_diff_rows rows = app->diff.rows;
	for (size_t i = 0; i < rows.len; ++i)
	{
		if (rows.p[i].right >= line)
		{
			app->diff.cursor_row = i;
			break;
		}
	}
	ui_view* docs = rt_docview_view();
	if (line >= 0 && ui_view_shown(docs)) ui_reveal(docs, RT_DOCVIEW_DIFF, (uint64_t)line + 1);
	rt_flow_invalidate(RT_INVALID_DOCUMENT);
}

void rt_diffview_free(void)
{
	const dd_allocator* alloc = rt_alloc();
	if (dv.left != NULL)
	{
		txt_buffer_destroy(dv.left, alloc);
		dv.left = NULL;
	}
	if (dv.right != NULL)
	{
		txt_buffer_destroy(dv.right, alloc);
		dv.right = NULL;
	}
	if (dv.ready)
	{
		dd_arena_free(&dv.arena);
		dv.ready = false;
	}
	dv.bound_model = NULL;
}
