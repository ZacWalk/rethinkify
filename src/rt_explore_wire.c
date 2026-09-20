// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Explore's wiring (app_explore.cpp): the sticky scope of the code view, the minimap markers of the active
// document, Go to Test, and the day filter.

#include "rt_explore_wire.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_index.h"
#include "rt_path.h"
#include "rt_refs.h"
#include "rt_review.h"
#include "rt_rindex.h"
#include "rt_workspace.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	WIRE_MARKERS_MAGIC = 0x4B524D52u, // "RMRK"
	WIRE_MARKERS_VERSION = 1u,
};

typedef struct wire_markers_head
{
	dd_block block;
	dd_span markers;
} wire_markers_head;

typedef struct wire_markers_draft
{
	const rt_minimap_marker* items;
	size_t count;
} wire_markers_draft;

static dd_arena wire_test_arena;
static bool wire_test_arena_ready;
static bool wire_text_ready;
static dd_arena_mark wire_text_base;

static dd_arena* ensure_text_arena(rt_explore_wire_state* ew)
{
	if (!wire_text_ready)
	{
		dd_arena_init_growable(&ew->text, rt_alloc(), 4096);
		wire_text_base = dd_arena_save(&ew->text);
		wire_text_ready = true;
	}
	dd_arena_restore(&ew->text, wire_text_base);
	return &ew->text;
}

static dd_arena* ensure_test_arena(void)
{
	if (!wire_test_arena_ready)
	{
		dd_arena_init_growable(&wire_test_arena, rt_alloc(), 4096);
		wire_test_arena_ready = true;
	}
	else
	{
		dd_arena_free(&wire_test_arena);
		dd_arena_init_growable(&wire_test_arena, rt_alloc(), 4096);
	}
	return &wire_test_arena;
}

bool rt_explore_wire_sticky_scope(const int32_t line, dd_string* text, int32_t* scope_line)
{
	rt_explore_wire_state* ew = &rt_state()->explore_wire;
	*text = dd_string_make(NULL, 0);
	*scope_line = -1;
	if (line <= 0) return false;

	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc == NULL) return false;
	const dd_string path = rt_doc_path(doc);
	if (path.len == 0 || rt_code_language_of(path) == RT_LANG_NONE) return false;

	uint32_t file = 0;
	if (!rt_index_find_file(path, &file)) return false;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	rt_symbol_view scopes = {NULL, 0};
	if (rt_index_enclosing_all(file, (uint32_t)line, &scratch, &scopes) != DD_OK || scopes.len == 0)
	{
		dd_arena_free(&scratch);
		return false;
	}

	dd_arena* out = ensure_text_arena(ew);
	size_t cap = 128;
	for (size_t i = 0; i < scopes.len; ++i) cap += rt_index_name(scopes.p[i].name).len + 4;
	const dd_slice_u8 buf_slice = dd_arena_bytes(out, cap);
	if (buf_slice.p == NULL)
	{
		dd_arena_free(&scratch);
		return false;
	}
	ld_string_buf b = ld_string_buf_make(buf_slice);
	int32_t jump_line = -1;
	const rt_symbol* inner = NULL;
	for (size_t i = 0; i < scopes.len; ++i)
	{
		if (scopes.p[i].line >= (uint32_t)line) continue;
		if (inner != NULL) ld_string_buf_add(&b, dd_string_cstr(" \xE2\x80\xBA "));
		ld_string_buf_add(&b, rt_index_name(scopes.p[i].name));
		jump_line = (int32_t)scopes.p[i].line;
		inner = &scopes.p[i];
	}
	if (jump_line >= 0)
	{
		char tail[64];
		const int n = snprintf(tail, sizeof tail, "  (line %" PRId32 ")", jump_line + 1);
		if (n > 0) ld_string_buf_add(&b, dd_string_make((const uint8_t*)tail, (size_t)n));
	}
	if (inner != NULL && inner->kind == RT_SYM_FUNCTION)
	{
		if (inner->complexity > 0)
		{
			char cx[64];
			const int n = snprintf(cx, sizeof cx, "  \xC2\xB7  cx %" PRIu32 " (nest %" PRIu32 ")",
			                       (uint32_t)inner->complexity, (uint32_t)inner->max_nesting);
			if (n > 0) ld_string_buf_add(&b, dd_string_make((const uint8_t*)cx, (size_t)n));
		}
		const rt_input* ridx = rt_rindex_input();
		const dd_string nm = rt_index_name(inner->name);
		if (ridx != NULL && ridx->block != NULL && nm.len >= 2)
		{
			rt_u32_view files = {NULL, 0};
			if (rt_rindex_files_with_in(ridx->block, nm, &scratch, &files) == DD_OK && files.len != 0)
			{
				char refs[64];
				const int n = snprintf(refs, sizeof refs, "  \xC2\xB7  %zu %s", files.len,
				                       files.len == 1 ? "file" : "files");
				if (n > 0) ld_string_buf_add(&b, dd_string_make((const uint8_t*)refs, (size_t)n));
			}
		}
	}
	dd_arena_free(&scratch);

	*text = ld_string_buf_text(&b);
	*scope_line = jump_line;
	return text->len != 0;
}

static void layout_markers(dd_packer* p, const void* draft)
{
	const wire_markers_draft* d = draft;
	const dd_ref head_ref = dd_pack_space(p, sizeof(wire_markers_head), _Alignof(wire_markers_head));
	const dd_span span = dd_pack_array(p, d->count, sizeof(rt_minimap_marker), _Alignof(rt_minimap_marker));
	wire_markers_head* h = dd_packer_at(p, head_ref);
	if (h != NULL) h->markers = span;
	rt_minimap_marker* out = dd_packer_records(p, span);
	if (out != NULL && d->count != 0) memcpy(out, d->items, d->count * sizeof *out);
}

dd_status rt_explore_wire_minimap(void)
{
	rt_explore_wire_state* ew = &rt_state()->explore_wire;
	rt_block_free(ew->markers);
	ew->markers = NULL;
	ew->marker_count = 0;

	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc == NULL) return DD_OK;
	const dd_string path = rt_doc_path(doc);
	if (path.len == 0) return DD_OK;

	const rt_range_view added = rt_review_added_ranges(path);
	const size_t findings_total = rt_review_findings_of(path, NULL, 0);
	size_t changed_count = 0;
	for (size_t i = 0; i < added.len; ++i)
	{
		if (added.p[i].last >= added.p[i].first)
		{
			changed_count += (size_t)(added.p[i].last - added.p[i].first + 1);
		}
	}
	const size_t cap = changed_count + findings_total;
	if (cap == 0) return DD_OK;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	rt_minimap_marker* list = dd_arena_array(&scratch, cap, sizeof *list, _Alignof(rt_minimap_marker));
	rt_review_finding_view* findings = findings_total != 0 ? dd_arena_array(&scratch, findings_total, sizeof *findings,
	                                                                        _Alignof(rt_review_finding_view))
	                                                       : NULL;
	if (list == NULL || (findings_total != 0 && findings == NULL))
	{
		dd_arena_free(&scratch);
		return DD_NO_MEMORY;
	}

	size_t n = 0;
	for (size_t i = 0; i < added.len; ++i)
	{
		for (int32_t ln = added.p[i].first; ln <= added.p[i].last; ++ln)
		{
			if (ln < 0) continue;
			list[n++] = (rt_minimap_marker){.line = ln, .kind = 0, .level = 0};
		}
	}
	if (findings_total != 0)
	{
		const size_t got = rt_review_findings_of(path, findings, findings_total);
		for (size_t i = 0; i < got; ++i)
		{
			const rt_signal s = findings[i].signal;
			if (s.line >= 0)
			{
				list[n++] = (rt_minimap_marker){.line = s.line, .kind = 1, .level = (uint8_t)s.level};
			}
		}
	}
	if (n == 0)
	{
		dd_arena_free(&scratch);
		return DD_OK;
	}

	const wire_markers_draft draft = {.items = list, .count = n};
	const dd_block* block = rt_pack(layout_markers, &draft, WIRE_MARKERS_MAGIC, WIRE_MARKERS_VERSION);
	dd_arena_free(&scratch);
	if (block == NULL) return DD_NO_MEMORY;
	ew->markers = block;
	ew->marker_count = n;
	return DD_OK;
}

const rt_minimap_marker* rt_explore_wire_markers(size_t* count)
{
	if (count != NULL) *count = 0;
	const rt_explore_wire_state* ew = &rt_state()->explore_wire;
	if (ew->markers == NULL) return NULL;
	const wire_markers_head* h = (const wire_markers_head*)(const void*)ew->markers;
	size_t n = 0;
	const rt_minimap_marker* p = dd_block_array(ew->markers, h->markers, sizeof(rt_minimap_marker),
	                                            _Alignof(rt_minimap_marker), &n);
	if (count != NULL) *count = n;
	return p;
}

bool rt_explore_wire_go_to_test(dd_string* path)
{
	*path = dd_string_make(NULL, 0);
	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc == NULL) return false;
	const dd_string active_path = rt_doc_path(doc);
	const dd_string root = rt_flow_root();
	const dd_block* listing = rt_workspace_files();
	if (active_path.len == 0 || root.len == 0 || listing == NULL) return false;

	size_t count = 0;
	const rt_workspace_file* files = rt_workspace_files_in(listing, &count);
	if (count == 0) return false;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 16 * 1024);
	dd_string* all = dd_arena_array(&scratch, count, sizeof *all, _Alignof(dd_string));
	if (all == NULL)
	{
		dd_arena_free(&scratch);
		return false;
	}
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if ((files[i].flags & RT_WORKSPACE_ENTRY_FOLDER) != 0) continue;
		const dd_string rel = dd_block_string(listing, files[i].path);
		if (rt_path_join(&scratch, root, rel, &all[n]) == DD_OK) ++n;
	}
	dd_string found = dd_string_make(NULL, 0);
	const bool ok = n != 0 && rt_refs_test_of(active_path, dd_view_string_make(all, n), &found);
	if (ok)
	{
		dd_arena* arena = ensure_test_arena();
		*path = dd_arena_string(arena, found);
		if (path->p == NULL)
		{
			dd_arena_free(&scratch);
			return false;
		}
	}
	dd_arena_free(&scratch);
	return ok;
}

void rt_explore_wire_set_day(const int32_t day)
{
	rt_app* app = rt_state();
	app->explore_wire.day = day;
	app->sidebar.filter_day = day;
	rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_EXPLORE);
}

void rt_explore_wire_free(void)
{
	rt_explore_wire_state* ew = &rt_state()->explore_wire;
	rt_block_free(ew->markers);
	ew->markers = NULL;
	ew->marker_count = 0;
	if (wire_text_ready)
	{
		dd_arena_free(&ew->text);
		wire_text_ready = false;
	}
	if (wire_test_arena_ready)
	{
		dd_arena_free(&wire_test_arena);
		wire_test_arena_ready = false;
	}
}
