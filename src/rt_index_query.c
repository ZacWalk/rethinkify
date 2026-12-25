// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The index's queries (cpp_index.cpp's index and frozen_data readers): the block-level readers over one RIDX block, and the
// app-level readers that consult the overlay of unsaved documents first, as C++ index does. Every view lies in the block it came from,
// or in the scratch arena the caller gave.

#include "rt_index.h"

#include "rt_app.h"
#include "rt_path.h"

#include <string.h>

// The frozen index's block and the overlay's, as the app holds them: null before the first build, and without an overlay.
static const dd_block* frozen_block(void)
{
	const rt_index_state* state = &rt_state()->index;
	return state->input != NULL ? state->input->block : NULL;
}

static const dd_block* overlay_block(void)
{
	return rt_state()->symbols.symbols;
}

static const rt_index_head* head_of(const dd_block* index)
{
	if (index == NULL) return NULL;
	if (index->magic != RT_INDEX_MAGIC && index->magic != RT_OVERLAY_MAGIC) return NULL;
	return (const rt_index_head*)index;
}

static dd_string empty_text(void)
{
	return ld_string_make(NULL, 0);
}

static int32_t compare_text(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	if (n != 0)
	{
		const int32_t c = memcmp(a.p, b.p, n);
		if (c != 0) return c;
	}
	return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

static const uint32_t* u32s(const dd_block* b, const dd_span r, size_t* count)
{
	return dd_block_array(b, r, sizeof(uint32_t), _Alignof(uint32_t), count);
}

// The text of a name by its id in the block (the id without the overlay bit); empty when out of range. The offsets count from the
// start of the name bytes, which the block holds at name_bytes.
static dd_string block_name(const dd_block* b, const rt_index_head* h, const uint32_t id)
{
	size_t n = 0;
	const uint32_t* offsets = u32s(b, h->name_offsets, &n);
	if (offsets == NULL || (size_t)id + 1 >= n) return empty_text();
	const dd_view_u8 bytes = dd_block_bytes(b,
	                                        (dd_ref){h->name_bytes.off + offsets[id], offsets[id + 1] - offsets[id]});
	return ld_string_make(bytes.p, bytes.len);
}

// The path of a file by its position in the block; empty when out of range. The offsets count from path_bytes.
static dd_string block_path(const dd_block* b, const rt_index_head* h, const uint32_t file)
{
	size_t n = 0;
	const uint32_t* offsets = u32s(b, h->path_offsets, &n);
	if (offsets == NULL || (size_t)file + 1 >= n) return empty_text();
	const dd_view_u8 bytes = dd_block_bytes(b, (dd_ref){h->path_bytes.off + offsets[file],
	                                                    offsets[file + 1] - offsets[file]});
	return ld_string_make(bytes.p, bytes.len);
}

// The id of text among the block's names, by binary search over their sorted bytes.
static bool block_name_id(const dd_block* b, const rt_index_head* h, const dd_string text, uint32_t* id)
{
	size_t lo = 0;
	size_t hi = h->name_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int32_t c = compare_text(block_name(b, h, (uint32_t)mid), text);
		if (c == 0)
		{
			*id = (uint32_t)mid;
			return true;
		}
		if (c < 0) lo = mid + 1;
		else hi = mid;
	}
	return false;
}

// The position of the file with path, by binary search over the block's paths in rt_path_compare order (case-insensitive
// on Windows and macOS); false when none has it.
static bool block_path_position(const dd_block* b, const rt_index_head* h, const dd_string path, uint32_t* file)
{
	size_t n = 0;
	const uint32_t* order = u32s(b, h->path_order, &n);
	if (order == NULL) return false;
	size_t lo = 0;
	size_t hi = h->file_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const uint32_t position = order[mid];
		const int32_t c = rt_path_compare(block_path(b, h, position), path);
		if (c == 0)
		{
			*file = position;
			return true;
		}
		if (c < 0) lo = mid + 1;
		else hi = mid;
	}
	return false;
}

dd_string rt_index_file_in(const dd_block* index, const uint32_t file)
{
	const rt_index_head* h = head_of(index);
	const uint32_t local = file & RT_INDEX_ID_MASK;
	if (h == NULL || local >= h->file_count) return empty_text();
	return block_path(index, h, local);
}

dd_string rt_index_name_in(const dd_block* index, const uint32_t name)
{
	const rt_index_head* h = head_of(index);
	const uint32_t local = name & RT_INDEX_ID_MASK;
	if (h == NULL || local >= h->name_count) return empty_text();
	return block_name(index, h, local);
}

const rt_symbol* rt_index_symbols_in(const dd_block* index, size_t* count)
{
	*count = 0;
	const rt_index_head* h = head_of(index);
	if (h == NULL) return NULL;
	return dd_block_array(index, h->symbols, sizeof(rt_symbol), _Alignof(rt_symbol), count);
}

size_t rt_index_file_count_in(const dd_block* index)
{
	const rt_index_head* h = head_of(index);
	return h != NULL ? h->file_count : 0;
}

dd_status rt_index_find_in(const dd_block* index, const dd_string name, dd_arena* scratch, rt_symbol_view* out)
{
	*out = (rt_symbol_view){0};
	const rt_index_head* h = head_of(index);
	uint32_t id = 0;
	if (h == NULL || name.len == 0 || !block_name_id(index, h, name, &id)) return DD_OK;

	size_t offsets_count = 0;
	const uint32_t* offsets = u32s(index, h->name_pos_offsets, &offsets_count);
	const uint32_t* positions = u32s(index, h->name_pos, &offsets_count);
	size_t symbol_count = 0;
	const rt_symbol* all = dd_block_array(index, h->symbols, sizeof(rt_symbol), _Alignof(rt_symbol), &symbol_count);
	if (offsets == NULL || positions == NULL || all == NULL) return DD_OK;

	const size_t count = offsets[id + 1] - offsets[id];
	if (count == 0) return DD_OK;
	rt_symbol* found = dd_arena_alloc_uninit(scratch, count * sizeof *found, _Alignof(rt_symbol));
	if (found == NULL) return DD_NO_MEMORY;
	for (size_t k = 0; k < count; ++k) found[k] = all[positions[offsets[id] + k]];
	out->p = found;
	out->len = count;
	return DD_OK;
}

rt_symbol_view rt_index_in_file_in(const dd_block* index, const uint32_t file)
{
	rt_symbol_view view = {0};
	const rt_index_head* h = head_of(index);
	const uint32_t local = file & RT_INDEX_ID_MASK;
	if (h == NULL || local >= h->file_count) return view;
	size_t offsets_count = 0;
	const uint32_t* offsets = u32s(index, h->symbol_offsets, &offsets_count);
	size_t symbol_count = 0;
	const rt_symbol* all = dd_block_array(index, h->symbols, sizeof(rt_symbol), _Alignof(rt_symbol), &symbol_count);
	if (offsets == NULL || all == NULL || offsets[local + 1] < offsets[local] || offsets[local + 1] > symbol_count)
		return view;
	view.p = all + offsets[local];
	view.len = offsets[local + 1] - offsets[local];
	return view;
}

rt_include_view rt_index_includes_in(const dd_block* index, const uint32_t file)
{
	rt_include_view view = {0};
	const rt_index_head* h = head_of(index);
	const uint32_t local = file & RT_INDEX_ID_MASK;
	if (h == NULL || local >= h->file_count) return view;
	size_t offsets_count = 0;
	const uint32_t* offsets = u32s(index, h->include_offsets, &offsets_count);
	size_t include_count = 0;
	const rt_include* all = dd_block_array(index, h->includes, sizeof(rt_include), _Alignof(rt_include),
	                                       &include_count);
	if (offsets == NULL || all == NULL || offsets[local + 1] < offsets[local] || offsets[local + 1] > include_count)
		return view;
	view.p = all + offsets[local];
	view.len = offsets[local + 1] - offsets[local];
	return view;
}

bool rt_index_find_file_in(const dd_block* index, const dd_string path, uint32_t* file)
{
	const rt_index_head* h = head_of(index);
	if (h == NULL || path.len == 0) return false;
	uint32_t position = 0;
	if (!block_path_position(index, h, path, &position)) return false;
	size_t ids_count = 0;
	const uint32_t* ids = u32s(index, h->file_ids, &ids_count);
	if (ids == NULL || position >= ids_count) return false;
	*file = ids[position];
	return true;
}

rt_language rt_index_language_in(const dd_block* index, const uint32_t file)
{
	const rt_index_head* h = head_of(index);
	const uint32_t local = file & RT_INDEX_ID_MASK;
	if (h == NULL || local >= h->file_count) return RT_LANG_NONE;
	size_t count = 0;
	const rt_index_file_entry* entries = dd_block_array(index, h->files, sizeof(rt_index_file_entry),
	                                                    _Alignof(rt_index_file_entry), &count);
	if (entries == NULL || local >= count) return RT_LANG_NONE;
	return (rt_language)entries[local].language;
}

dd_view_u8 rt_index_resolve_bytes(const dd_block* index)
{
	const rt_index_head* h = head_of(index);
	if (h == NULL) return ld_view_u8_make(NULL, 0);
	return dd_block_bytes(index, h->resolve);
}

rt_u32_view rt_index_overlay_file_ids(void)
{
	rt_u32_view view = {0};
	const dd_block* overlay = overlay_block();
	const rt_index_head* h = head_of(overlay);
	if (h == NULL) return view;
	size_t count = 0;
	const uint32_t* ids = u32s(overlay, h->file_ids, &count);
	if (ids == NULL) return view;
	view.p = ids;
	view.len = h->file_count;
	return view;
}

size_t rt_index_frozen_count(void)
{
	return rt_index_file_count_in(frozen_block());
}

// Whether the overlay holds the path of frozen file (a position in the frozen block), and its overlay id when it does.
static bool overlay_holds(const dd_block* frozen, const rt_index_head* fh, const uint32_t file, uint32_t* overlay_id)
{
	const dd_block* overlay = overlay_block();
	if (head_of(overlay) == NULL) return false;
	return rt_index_find_file_in(overlay, block_path(frozen, fh, file), overlay_id);
}

size_t rt_index_file_count(void)
{
	const dd_block* frozen = frozen_block();
	const dd_block* overlay = overlay_block();
	size_t count = rt_index_file_count_in(overlay);
	const rt_index_head* fh = head_of(frozen);
	if (fh == NULL) return count;

	size_t offsets_count = 0;
	const uint32_t* offsets = u32s(frozen, fh->symbol_offsets, &offsets_count);
	if (offsets == NULL) return count;
	for (uint32_t f = 0; f < fh->file_count; ++f)
	{
		if (offsets[f + 1] == offsets[f]) continue;
		uint32_t overlay_id = 0;
		if (overlay_holds(frozen, fh, f, &overlay_id)) continue;
		++count;
	}
	return count;
}

dd_string rt_index_file_path(const uint32_t file)
{
	if ((file & RT_INDEX_OVERLAY_BIT) != 0) return rt_index_file_in(overlay_block(), file);
	return rt_index_file_in(frozen_block(), file);
}

dd_string rt_index_name(const uint32_t name)
{
	if ((name & RT_INDEX_OVERLAY_BIT) != 0) return rt_index_name_in(overlay_block(), name);
	return rt_index_name_in(frozen_block(), name);
}

rt_language rt_index_language(const uint32_t file)
{
	if ((file & RT_INDEX_OVERLAY_BIT) != 0) return rt_index_language_in(overlay_block(), file);
	return rt_index_language_in(frozen_block(), file);
}

bool rt_index_find_file(const dd_string path, uint32_t* file)
{
	if (rt_index_find_file_in(frozen_block(), path, file)) return true;
	return rt_index_find_file_in(overlay_block(), path, file);
}

dd_status rt_index_find(const dd_string name, dd_arena* scratch, rt_symbol_view* out)
{
	*out = (rt_symbol_view){0};
	if (name.len == 0) return DD_OK;

	const dd_block* frozen = frozen_block();
	const dd_block* overlay = overlay_block();
	const rt_index_head* fh = head_of(frozen);
	rt_symbol_view frozen_found = {0};
	rt_symbol_view overlay_found = {0};
	dd_status st = rt_index_find_in(frozen, name, scratch, &frozen_found);
	if (st != DD_OK) return st;
	st = rt_index_find_in(overlay, name, scratch, &overlay_found);
	if (st != DD_OK) return st;

	// A frozen file the overlay holds is replaced by the overlay's symbols: its symbols are left out here.
	const bool overlaid = fh != NULL && head_of(overlay) != NULL && head_of(overlay)->file_count != 0;
	uint8_t* held = NULL; // per frozen file: 0 unknown, 1 kept, 2 held by the overlay
	if (overlaid && frozen_found.len != 0)
	{
		held = dd_arena_alloc(scratch, fh->file_count != 0 ? fh->file_count : 1, 1);
		if (held == NULL) return DD_NO_MEMORY;
	}
	rt_symbol* merged = dd_arena_alloc_uninit(scratch, (frozen_found.len + overlay_found.len) * sizeof *merged,
	                                          _Alignof(rt_symbol));
	if (merged == NULL && frozen_found.len + overlay_found.len != 0) return DD_NO_MEMORY;

	size_t count = 0;
	for (size_t i = 0; i < frozen_found.len; ++i)
	{
		const uint32_t file = frozen_found.p[i].file;
		if (held != NULL && file < fh->file_count)
		{
			if (held[file] == 0)
			{
				uint32_t overlay_id = 0;
				held[file] = overlay_holds(frozen, fh, file, &overlay_id) ? 2 : 1;
			}
			if (held[file] == 2) continue;
		}
		merged[count++] = frozen_found.p[i];
	}
	for (size_t i = 0; i < overlay_found.len; ++i) merged[count++] = overlay_found.p[i];
	out->p = merged;
	out->len = count;
	return DD_OK;
}

rt_symbol_view rt_index_in_file(const uint32_t file)
{
	if ((file & RT_INDEX_OVERLAY_BIT) != 0) return rt_index_in_file_in(overlay_block(), file);
	const dd_block* frozen = frozen_block();
	const rt_index_head* fh = head_of(frozen);
	rt_symbol_view view = {0};
	if (fh == NULL || file >= fh->file_count) return view;
	uint32_t overlay_id = 0;
	if (overlay_holds(frozen, fh, file, &overlay_id)) return rt_index_in_file_in(overlay_block(), overlay_id);
	return rt_index_in_file_in(frozen, file);
}

dd_status rt_index_workspace_symbols(dd_arena* scratch, rt_symbol_view** groups, size_t* count, size_t* total)
{
	const dd_block* frozen = frozen_block();
	const rt_u32_view overlay = rt_index_overlay_file_ids();
	const size_t files = rt_index_file_count_in(frozen);
	*count = 0;
	*total = 0;
	*groups = NULL;
	if (files + overlay.len == 0) return DD_OK;
	*groups = dd_arena_array(scratch, files + overlay.len, sizeof(rt_symbol_view), _Alignof(rt_symbol_view));
	if (*groups == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < files + overlay.len; ++i)
	{
		const uint32_t file = i < files ? (uint32_t)i : overlay.p[i - files];
		uint32_t disk_id;
		if (i >= files && rt_index_find_file_in(frozen, rt_index_file_path(file), &disk_id)) continue;
		const rt_symbol_view view = rt_index_in_file(file);
		if (view.len == 0) continue;
		(*groups)[(*count)++] = view;
		*total += view.len;
	}
	return DD_OK;
}

rt_include_view rt_index_includes(const uint32_t file)
{
	if ((file & RT_INDEX_OVERLAY_BIT) != 0) return rt_index_includes_in(overlay_block(), file);
	const dd_block* frozen = frozen_block();
	const rt_index_head* fh = head_of(frozen);
	rt_include_view view = {0};
	if (fh == NULL || file >= fh->file_count) return view;
	uint32_t overlay_id = 0;
	if (overlay_holds(frozen, fh, file, &overlay_id)) return rt_index_includes_in(overlay_block(), overlay_id);
	return rt_index_includes_in(frozen, file);
}

dd_status rt_index_enclosing_chain(const rt_symbol_view symbols, const uint32_t line, dd_arena* scratch,
                                   rt_symbol_view* out)
{
	*out = (rt_symbol_view){0};
	if (symbols.len == 0) return DD_OK;
	rt_symbol* chain = dd_arena_alloc_uninit(scratch, symbols.len * sizeof *chain, _Alignof(rt_symbol));
	if (chain == NULL) return DD_NO_MEMORY;

	// The symbols that reach line through more than one line, then by span, widest first. An insertion sort is stable.
	size_t count = 0;
	for (size_t i = 0; i < symbols.len; ++i)
	{
		const rt_symbol* s = &symbols.p[i];
		if (s->line > line) break;
		if (s->end_line > s->line && line <= s->end_line) chain[count++] = *s;
	}
	for (size_t i = 1; i < count; ++i)
	{
		const rt_symbol x = chain[i];
		const uint32_t span = x.end_line - x.line;
		size_t j = i;
		while (j > 0 && chain[j - 1].end_line - chain[j - 1].line < span)
		{
			chain[j] = chain[j - 1];
			--j;
		}
		chain[j] = x;
	}
	out->p = chain;
	out->len = count;
	return DD_OK;
}

dd_status rt_index_changed_symbols(const rt_symbol_view symbols, const int32_t* lines, size_t count, dd_arena* scratch,
                                   rt_symbol_view* out)
{
	*out = (rt_symbol_view){0};
	if (count == 0 || symbols.len == 0) return DD_OK;
	rt_symbol* found = dd_arena_alloc_uninit(scratch, symbols.len * sizeof *found, _Alignof(rt_symbol));
	if (found == NULL) return DD_NO_MEMORY;

	// A symbol is touched when a changed line lies within its lines; namespaces and enumerators are not.
	size_t kept = 0;
	for (size_t i = 0; i < symbols.len; ++i)
	{
		const rt_symbol* s = &symbols.p[i];
		if (s->kind == RT_SYM_NAMESPACE || s->kind == RT_SYM_ENUMERATOR) continue;
		size_t lo = 0;
		size_t hi = count;
		while (lo < hi)
		{
			const size_t mid = lo + (hi - lo) / 2;
			if (lines[mid] < (int32_t)s->line) lo = mid + 1;
			else hi = mid;
		}
		if (lo < count && lines[lo] <= (int32_t)s->end_line) found[kept++] = *s;
	}
	out->p = found;
	out->len = kept;
	return DD_OK;
}

dd_status rt_index_enclosing_all(const uint32_t file, const uint32_t line, dd_arena* scratch, rt_symbol_view* out)
{
	return rt_index_enclosing_chain(rt_index_in_file(file), line, scratch, out);
}

dd_status rt_index_changed(const uint32_t file, const int32_t* lines, size_t count, dd_arena* scratch,
                           rt_symbol_view* out)
{
	return rt_index_changed_symbols(rt_index_in_file(file), lines, count, scratch, out);
}

bool rt_index_enclosing(const uint32_t file, const uint32_t line, rt_symbol* out)
{
	// The innermost: the narrowest span among those that reach line; of equal spans, the later one, as the chain's last.
	const rt_symbol_view symbols = rt_index_in_file(file);
	bool found = false;
	uint32_t best = 0;
	for (size_t i = 0; i < symbols.len; ++i)
	{
		const rt_symbol* s = &symbols.p[i];
		if (s->line > line) break;
		if (!(s->end_line > s->line && line <= s->end_line)) continue;
		const uint32_t span = s->end_line - s->line;
		if (!found || span <= best)
		{
			*out = *s;
			best = span;
			found = true;
		}
	}
	return found;
}
