// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The index build (cpp_index.cpp's build_parallel): the reader, the parse of one file into its worker's store, the parallel
// scan of the files in batches, the merge of the workers' names and records into one sorted table, and the pack of the RIDX block.
// Also the sources block a build job reads.

#include "rt_index.h"

#include "rt_code.h"
#include "rt_cparse.h"
#include "rt_lang.h"
#include "rt_path.h"
#include "rt_resolve.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/pool.h"

#include <string.h>

// The reads of a source another program is writing, before rt_index_read_source gives up on it
#define RT_INDEX_READ_TRIES 3
// Orders two texts by their bytes, a prefix before what extends it.
static int32_t text_compare(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	if (n != 0)
	{
		const int32_t c = memcmp(a.p, b.p, n);
		if (c != 0) return c;
	}
	return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

// Sorts ids by compare, stably, with a bottom-up merge: tmp holds as many ids as ids does.
typedef int32_t (*index_compare_fn)(const void* ctx, uint32_t a, uint32_t b);

static void sort_ids(uint32_t* ids, uint32_t* tmp, const size_t count, const index_compare_fn compare, const void* ctx)
{
	for (size_t width = 1; width < count; width *= 2)
	{
		for (size_t lo = 0; lo < count; lo += 2 * width)
		{
			const size_t mid = lo + width < count ? lo + width : count;
			const size_t hi = lo + 2 * width < count ? lo + 2 * width : count;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi) tmp[k++] = compare(ctx, ids[j], ids[i]) < 0 ? ids[j++] : ids[i++];
			while (i < mid) tmp[k++] = ids[i++];
			while (j < hi) tmp[k++] = ids[j++];
		}
		memcpy(ids, tmp, count * sizeof *ids);
	}
}

static int32_t compare_names(const void* ctx, const uint32_t a, const uint32_t b)
{
	const rt_names* names = ctx;
	return text_compare(rt_names_text(names, a), rt_names_text(names, b));
}

// Orders the files as rt_path_compare does, so a lookup finds a path however a caller spells its case where the file
// system ignores case (Windows and macOS).
static int32_t compare_paths(const void* ctx, const uint32_t a, const uint32_t b)
{
	const rt_source_view* sources = ctx;
	return rt_path_compare(sources->p[a].path, sources->p[b].path);
}

// The overlay's bit on an id that names something; zero stays zero, the empty name and no scope.
static uint32_t tag_id(const uint32_t id)
{
	return id != 0 ? id | RT_INDEX_OVERLAY_BIT : 0;
}

// Worker lifecycle. A worker keeps its arenas across builds; a build's store is restored to its mark at the end, which frees
// the names and records once the pack has copied them.

static void worker_begin(rt_index_worker* w)
{
	if (!w->ready)
	{
		dd_arena_init_growable(&w->scratch, rt_alloc(), 0);
		dd_arena_init_growable(&w->store, rt_alloc(), 0);
		w->ready = true;
	}
	w->store_mark = dd_arena_save(&w->store);
	w->records = NULL;
	w->record_count = 0;
	w->record_cap = 0;
	w->failed = rt_names_init(&w->names, &w->store) != DD_OK;
}

static void worker_end(rt_index_worker* w)
{
	dd_arena_restore(&w->store, w->store_mark);
	w->names = (rt_names){0};
	w->records = NULL;
	w->record_count = 0;
	w->record_cap = 0;
}

static void worker_add_record(rt_index_worker* w, const rt_index_record* record)
{
	if (w->record_count == w->record_cap)
	{
		const size_t cap = w->record_cap < 64 ? 64 : w->record_cap * 2;
		rt_index_record* grown = dd_arena_alloc(&w->store, cap * sizeof *grown, _Alignof(rt_index_record));
		if (grown == NULL)
		{
			w->failed = true;
			return;
		}
		if (w->record_count != 0) memcpy(grown, w->records, w->record_count * sizeof *grown);
		w->records = grown;
		w->record_cap = cap;
	}
	w->records[w->record_count++] = *record;
}

// The reader's buffer grown to want bytes; false when memory is refused.
static bool worker_reserve_raw(rt_index_worker* w, const size_t want)
{
	if (w->raw_cap >= want) return true;
	dd_free(rt_alloc(), w->raw, w->raw_cap);
	w->raw = dd_alloc(rt_alloc(), want);
	w->raw_cap = w->raw != NULL ? want : 0;
	return w->raw != NULL;
}

dd_status rt_index_read_source(const dd_string path, const uint64_t max_bytes, rt_index_worker* worker, dd_string* text)
{
	*text = ld_string_make(NULL, 0);

	dd_error se;
	memset(&se, 0, sizeof se);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_status st = sys_file_open(path, mode, &file, &se);
	if (st != DD_OK) return st;

	// A file another program writes as it is read can come out shorter or longer than its size: such a read is a prefix
	// of no version of the file, so it is read again, and after RT_INDEX_READ_TRIES the read fails with DD_CHANGED.
	size_t got = 0;
	st = DD_CHANGED;
	for (int attempt = 0; attempt < RT_INDEX_READ_TRIES && st == DD_CHANGED; ++attempt)
	{
		uint64_t size = 0;
		st = sys_file_size(&file, &size, &se);
		if (st != DD_OK) break;
		if (size == 0 || size > max_bytes)
		{
			st = DD_INVALID_ARGUMENT;
			break;
		}
		const size_t want = (size_t)size;
		if (!worker_reserve_raw(worker, want + 1))
		{
			st = DD_NO_MEMORY;
			break;
		}
		got = 0;
		while (got < want && st == DD_OK)
		{
			size_t done = 0;
			st = sys_file_read_at(&file, got, ld_slice_u8_make(worker->raw + got, want - got), &done, &se);
			if (st == DD_OK && done == 0) break;
			got += done;
		}
		if (st != DD_OK) break;
		// One byte past the size tells a file that grew from one that is whole.
		size_t past = 0;
		st = sys_file_read_at(&file, want, ld_slice_u8_make(worker->raw + want, 1), &past, &se);
		if (st == DD_OK && (got != want || past != 0)) st = DD_CHANGED;
	}
	sys_file_close(&file);
	if (st != DD_OK) return st;
	if (got == 0) return DD_IO;

	const uint8_t* b = worker->raw;
	if (got >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF)))
	{
		// UTF-16 with a byte order mark, transcoded to UTF-8 as cpp_index.cpp's reader does: the surrogates are not joined.
		const bool big = b[0] == 0xFE;
		uint8_t* out = dd_arena_alloc_uninit(&worker->scratch, (got / 2) * 3 + 1, 1);
		if (out == NULL) return DD_NO_MEMORY;
		size_t n = 0;
		for (size_t i = 2; i + 1 < got; i += 2)
		{
			const uint32_t u = big ? (uint32_t)((b[i] << 8) | b[i + 1]) : (uint32_t)(b[i] | (b[i + 1] << 8));
			if (u < 0x80)
			{
				out[n++] = (uint8_t)u;
			}
			else if (u < 0x800)
			{
				out[n++] = (uint8_t)(0xC0 | (u >> 6));
				out[n++] = (uint8_t)(0x80 | (u & 0x3F));
			}
			else
			{
				out[n++] = (uint8_t)(0xE0 | (u >> 12));
				out[n++] = (uint8_t)(0x80 | ((u >> 6) & 0x3F));
				out[n++] = (uint8_t)(0x80 | (u & 0x3F));
			}
		}
		*text = ld_string_make(out, n);
		return DD_OK;
	}
	*text = ld_string_make(b, got);
	return DD_OK;
}

dd_status rt_index_worker_parse(rt_index_worker* worker, const uint32_t file, const dd_string path,
                                const dd_string text, rt_index_record* out)
{
	const rt_language language = rt_code_language_of(path);
	const rt_language parser = language == RT_LANG_NONE ? RT_LANG_CPP
	                                                    : language; // cpp_index.cpp reads an unknown file as C++
	rt_parsed_file parsed;
	memset(&parsed, 0, sizeof parsed);
	const dd_status st = parser == RT_LANG_CPP ? rt_cparse_file(text, file, &worker->names, NULL, NULL,
	                                                            &worker->scratch, &worker->store, &parsed)
	                                           : rt_lang_parse(parser, text, file, &worker->names, NULL, NULL,
	                                                           &worker->scratch, &worker->store, &parsed);

	memset(out, 0, sizeof *out);
	out->file = file;
	out->language = language;
	if (st != DD_OK)
	{
		worker->failed = true;
		return st;
	}
	out->present = true;
	out->symbols = parsed.symbols.p;
	out->symbol_count = parsed.symbols.len;
	out->includes = parsed.includes.p;
	out->include_count = parsed.includes.len;
	return DD_OK;
}

// One file: read, parsed into the worker's store, its record kept. A file that cannot be read keeps its record with no symbols.
static void index_file(rt_index_worker* w, const uint32_t file, const rt_source* source)
{
	const dd_arena_mark mark = dd_arena_save(&w->scratch);
	rt_index_record record;
	memset(&record, 0, sizeof record);
	record.file = file;
	record.language = rt_code_language_of(source->path);

	dd_string text = ld_string_make(NULL, 0);
	const dd_status read = rt_index_read_source(source->path, RT_INDEX_MAX_FILE_BYTES, w, &text);
	if (read == DD_OK) (void)rt_index_worker_parse(w, file, source->path, text, &record);
	else if (read == DD_NO_MEMORY) w->failed = true;

	dd_arena_restore(&w->scratch, mark);
	worker_add_record(w, &record);
}

typedef struct index_scan
{
	rt_source_view sources;
	rt_index_builder* builder;
} index_scan;

// One batch of RT_INDEX_BATCH files, on the worker the pool gave it: a participant runs one task at a time, so its worker is its own.
static void index_batch(void* ctx, const size_t task, const uint32_t worker)
{
	const index_scan* scan = ctx;
	rt_index_worker* w = &scan->builder->workers[worker];
	const size_t first = task * RT_INDEX_BATCH;
	size_t end = first + RT_INDEX_BATCH;
	if (end > scan->sources.len) end = scan->sources.len;
	for (size_t i = first; i < end; ++i) index_file(w, (uint32_t)i, &scan->sources.p[i]);
}

// The arrays of one packed index, sized and filled before the layout runs.
typedef struct index_draft
{
	uint32_t overlay;
	size_t file_count;
	size_t symbol_count;
	size_t include_count;
	size_t name_count;
	dd_string path_bytes;
	const uint32_t* path_offsets;
	const uint32_t* path_order;
	const uint32_t* file_ids;
	const rt_index_file_entry* files;
	const uint32_t* symbol_offsets;
	const uint32_t* include_offsets;
	const rt_symbol* symbols;
	const rt_include* includes;
	dd_string name_bytes;
	const uint32_t* name_offsets;
	const uint32_t* name_pos_offsets;
	const uint32_t* name_pos;
	const dd_block* resolve;
} index_draft;

// Copies count records of size bytes from src into the span s of the packer, when it is writing: while measuring there is
// nothing to copy into.
static void put(dd_packer* p, const dd_span s, const void* src, const size_t size)
{
	void* dst = dd_packer_records(p, s);
	if (dst != NULL && s.count != 0)
	{
		memcpy(dst, src, s.count * size);
	}
}

static void put_bytes(dd_packer* p, const dd_ref r, const void* src)
{
	void* dst = dd_packer_at(p, r);
	if (dst != NULL && r.len != 0)
	{
		memcpy(dst, src, r.len);
	}
}

static void layout_index(dd_packer* p, const void* d)
{
	const index_draft* draft = d;
	const size_t n = draft->file_count;
	const size_t u = sizeof(uint32_t);
	const size_t ua = _Alignof(uint32_t);
	const dd_ref head = dd_pack_space(p, sizeof(rt_index_head), 8);
	const dd_ref path_bytes = dd_pack_space(p, draft->path_bytes.len, 1);
	const dd_span path_offsets = dd_pack_array(p, n + 1, u, ua);
	const dd_span path_order = dd_pack_array(p, n, u, ua);
	const dd_span file_ids = dd_pack_array(p, n, u, ua);
	const dd_span files = dd_pack_array(p, n, sizeof(rt_index_file_entry), _Alignof(rt_index_file_entry));
	const dd_span symbol_offsets = dd_pack_array(p, n + 1, u, ua);
	const dd_span include_offsets = dd_pack_array(p, n + 1, u, ua);
	const dd_span symbols = dd_pack_array(p, draft->symbol_count, sizeof(rt_symbol), 8);
	const dd_span includes = dd_pack_array(p, draft->include_count, sizeof(rt_include), _Alignof(rt_include));
	const dd_ref name_bytes = dd_pack_space(p, draft->name_bytes.len, 1);
	const dd_span name_offsets = dd_pack_array(p, draft->name_count + 1, u, ua);
	const dd_span name_pos_offsets = dd_pack_array(p, draft->name_count + 1, u, ua);
	const dd_span name_pos = dd_pack_array(p, draft->symbol_count, u, ua);
	const size_t resolve_size = draft->resolve != NULL ? draft->resolve->size : 0;
	const dd_ref resolve = dd_pack_space(p, resolve_size, 8);
	rt_index_head* h = dd_packer_at(p, head);
	if (h == NULL) return;

	put_bytes(p, path_bytes, draft->path_bytes.p);
	put(p, path_offsets, draft->path_offsets, u);
	put(p, path_order, draft->path_order, u);
	put(p, file_ids, draft->file_ids, u);
	put(p, files, draft->files, sizeof(rt_index_file_entry));
	put(p, symbol_offsets, draft->symbol_offsets, u);
	put(p, include_offsets, draft->include_offsets, u);
	put(p, symbols, draft->symbols, sizeof(rt_symbol));
	put(p, includes, draft->includes, sizeof(rt_include));
	put_bytes(p, name_bytes, draft->name_bytes.p);
	put(p, name_offsets, draft->name_offsets, u);
	put(p, name_pos_offsets, draft->name_pos_offsets, u);
	put(p, name_pos, draft->name_pos, u);
	put_bytes(p, resolve, draft->resolve);

	h->file_count = (uint32_t)n;
	h->symbol_count = (uint32_t)draft->symbol_count;
	h->include_count = (uint32_t)draft->include_count;
	h->name_count = (uint32_t)draft->name_count;
	h->overlay = draft->overlay;
	h->path_bytes = path_bytes;
	h->path_offsets = path_offsets;
	h->path_order = path_order;
	h->file_ids = file_ids;
	h->files = files;
	h->symbol_offsets = symbol_offsets;
	h->include_offsets = include_offsets;
	h->symbols = symbols;
	h->includes = includes;
	h->name_bytes = name_bytes;
	h->name_offsets = name_offsets;
	h->name_pos_offsets = name_pos_offsets;
	h->name_pos = name_pos;
	h->resolve = resolve;
}

// Merges the parts into one index in arena and packs it. Names: every part's table is interned into one, then sorted by bytes so an
// id is its position in byte order; ids are remapped through the parts' maps. Symbols and includes are in file order.
static dd_status index_pack(dd_arena* arena, const rt_source_view files, const rt_index_part* parts,
                            const size_t part_count, const bool overlay, const dd_block** out)
{
	*out = NULL;
	const size_t n = files.len;

	rt_names global;
	if (rt_names_init(&global, arena) != DD_OK) return DD_NO_MEMORY;
	uint32_t** remaps = dd_arena_alloc(arena, (part_count != 0 ? part_count : 1) * sizeof *remaps, _Alignof(uint32_t*));
	if (remaps == NULL) return DD_NO_MEMORY;
	for (size_t p = 0; p < part_count; ++p)
	{
		const rt_names* names = parts[p].names;
		if (names == NULL || names->failed) return DD_NO_MEMORY;
		uint32_t* map = dd_arena_alloc(arena, names->count * sizeof *map, _Alignof(uint32_t));
		if (map == NULL) return DD_NO_MEMORY;
		for (size_t id = 0; id < names->count; ++id)
		{
			map[id] = rt_names_id(&global, rt_names_text(names, (uint32_t)id));
			if (global.failed) return DD_NO_MEMORY;
		}
		remaps[p] = map;
	}

	const size_t g = global.count;
	uint32_t* order = dd_arena_alloc(arena, g * sizeof *order, _Alignof(uint32_t));
	uint32_t* tmp = dd_arena_alloc(arena, g * sizeof *tmp, _Alignof(uint32_t));
	uint32_t* final_of = dd_arena_alloc(arena, g * sizeof *final_of, _Alignof(uint32_t));
	if (order == NULL || tmp == NULL || final_of == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < g; ++i) order[i] = (uint32_t)i;
	sort_ids(order, tmp, g, compare_names, &global);
	for (size_t k = 0; k < g; ++k) final_of[order[k]] = (uint32_t)k;

	// The global names are already unique. The resolver and the packed index only read the sorted
	// bytes and offsets; interning them a second time would rebuild a hash table that nobody queries.
	rt_names sorted = {0};
	sorted.count = g;
	sorted.offsets = dd_arena_array(arena, g + 1, sizeof *sorted.offsets, _Alignof(uint32_t));
	sorted.blob = dd_arena_alloc_uninit(arena, global.blob_len != 0 ? global.blob_len : 1, 1);
	if (sorted.offsets == NULL || sorted.blob == NULL) return DD_NO_MEMORY;
	for (size_t k = 0; k < g; ++k)
	{
		const dd_string text = rt_names_text(&global, order[k]);
		if (text.len != 0) memcpy(sorted.blob + sorted.blob_len, text.p, text.len);
		sorted.blob_len += text.len;
		sorted.offsets[k + 1] = (uint32_t)sorted.blob_len;
	}
	for (size_t p = 0; p < part_count; ++p)
	{
		for (size_t id = 0; id < parts[p].names->count; ++id) remaps[p][id] = final_of[remaps[p][id]];
	}

	// Each file's record and its part's map.
	const rt_index_record** record_of = dd_arena_alloc(arena, (n != 0 ? n : 1) * sizeof *record_of, _Alignof(void*));
	const uint32_t** remap_of = dd_arena_alloc(arena, (n != 0 ? n : 1) * sizeof *remap_of, _Alignof(void*));
	if (record_of == NULL || remap_of == NULL) return DD_NO_MEMORY;
	for (size_t p = 0; p < part_count; ++p)
	{
		for (size_t r = 0; r < parts[p].count; ++r)
		{
			const rt_index_record* record = &parts[p].records[r];
			if (record->file < n)
			{
				record_of[record->file] = record;
				remap_of[record->file] = remaps[p];
			}
		}
	}

	uint32_t* symbol_offsets = dd_arena_alloc(arena, (n + 1) * sizeof *symbol_offsets, _Alignof(uint32_t));
	uint32_t* include_offsets = dd_arena_alloc(arena, (n + 1) * sizeof *include_offsets, _Alignof(uint32_t));
	if (symbol_offsets == NULL || include_offsets == NULL) return DD_NO_MEMORY;
	size_t symbol_total = 0;
	size_t include_total = 0;
	for (size_t f = 0; f < n; ++f)
	{
		symbol_offsets[f] = (uint32_t)symbol_total;
		include_offsets[f] = (uint32_t)include_total;
		const rt_index_record* record = record_of[f];
		if (record != NULL && record->present)
		{
			symbol_total += record->symbol_count;
			include_total += record->include_count;
		}
	}
	symbol_offsets[n] = (uint32_t)symbol_total;
	include_offsets[n] = (uint32_t)include_total;
	if (symbol_total > UINT32_MAX || include_total > UINT32_MAX) return DD_LIMIT;

	rt_symbol* symbols = dd_arena_alloc(arena, symbol_total * sizeof *symbols, _Alignof(rt_symbol));
	rt_include* includes = dd_arena_alloc(arena, include_total * sizeof *includes, _Alignof(rt_include));
	if ((symbol_total != 0 && symbols == NULL) || (include_total != 0 && includes == NULL)) return DD_NO_MEMORY;
	for (size_t f = 0; f < n; ++f)
	{
		const rt_index_record* record = record_of[f];
		if (record == NULL || !record->present) continue;
		const uint32_t* remap = remap_of[f];
		rt_symbol* dst = symbols + symbol_offsets[f];
		for (size_t k = 0; k < record->symbol_count; ++k)
		{
			rt_symbol s = record->symbols[k];
			s.name = remap[s.name];
			s.scope = remap[s.scope];
			s.file = (uint32_t)f;
			dst[k] = s;
		}
		rt_include* inc_dst = includes + include_offsets[f];
		for (size_t k = 0; k < record->include_count; ++k)
		{
			rt_include inc = record->includes[k];
			inc.name = remap[inc.name];
			inc_dst[k] = inc;
		}
	}

	// The name index: each name's symbols, in symbol order.
	const size_t m = sorted.count;
	uint32_t* name_pos_offsets = dd_arena_alloc(arena, (m + 1) * sizeof *name_pos_offsets, _Alignof(uint32_t));
	uint32_t* name_pos = dd_arena_alloc(arena, (symbol_total != 0 ? symbol_total : 1) * sizeof *name_pos,
	                                    _Alignof(uint32_t));
	uint32_t* cursor = dd_arena_alloc(arena, (m != 0 ? m : 1) * sizeof *cursor, _Alignof(uint32_t));
	if (name_pos_offsets == NULL || name_pos == NULL || cursor == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < symbol_total; ++i)
	{
		const uint32_t id = symbols[i].name;
		if (id < m) name_pos_offsets[id + 1] += 1;
	}
	for (size_t i = 1; i <= m; ++i) name_pos_offsets[i] += name_pos_offsets[i - 1];
	for (size_t id = 0; id < m; ++id) cursor[id] = name_pos_offsets[id];
	for (size_t i = 0; i < symbol_total; ++i)
	{
		const uint32_t id = symbols[i].name;
		if (id < m) name_pos[cursor[id]++] = (uint32_t)i;
	}

	// The paths, in file order and in byte order, and each file's entry.
	size_t path_total = 0;
	for (size_t f = 0; f < n; ++f) path_total += files.p[f].path.len;
	if (path_total > UINT32_MAX) return DD_LIMIT;
	uint8_t* path_bytes = dd_arena_alloc(arena, path_total != 0 ? path_total : 1, 1);
	uint32_t* path_offsets = dd_arena_alloc(arena, (n + 1) * sizeof *path_offsets, _Alignof(uint32_t));
	uint32_t* path_order = dd_arena_alloc(arena, (n != 0 ? n : 1) * sizeof *path_order, _Alignof(uint32_t));
	uint32_t* path_tmp = dd_arena_alloc(arena, (n != 0 ? n : 1) * sizeof *path_tmp, _Alignof(uint32_t));
	uint32_t* file_ids = dd_arena_alloc(arena, (n != 0 ? n : 1) * sizeof *file_ids, _Alignof(uint32_t));
	rt_index_file_entry* entries = dd_arena_alloc(arena, (n != 0 ? n : 1) * sizeof *entries,
	                                              _Alignof(rt_index_file_entry));
	if (path_bytes == NULL || path_offsets == NULL || path_order == NULL || path_tmp == NULL || file_ids == NULL ||
	    entries == NULL)
		return DD_NO_MEMORY;
	size_t at = 0;
	for (size_t f = 0; f < n; ++f)
	{
		path_offsets[f] = (uint32_t)at;
		if (files.p[f].path.len != 0) memcpy(path_bytes + at, files.p[f].path.p, files.p[f].path.len);
		at += files.p[f].path.len;
	}
	path_offsets[n] = (uint32_t)at;
	for (size_t f = 0; f < n; ++f) path_order[f] = (uint32_t)f;
	sort_ids(path_order, path_tmp, n, compare_paths, &files);
	for (size_t f = 0; f < n; ++f)
	{
		file_ids[f] = overlay ? ((uint32_t)f | RT_INDEX_OVERLAY_BIT) : (uint32_t)f;
		entries[f].language = (uint8_t)rt_code_language_of(files.p[f].path);
		entries[f].present = record_of[f] != NULL && record_of[f]->present ? 1 : 0;
	}

	// The resolver's tables are the frozen index's; an overlay has none. They read the ids before the overlay's tags.
	const dd_block* resolve = NULL;
	if (!overlay)
	{
		rt_resolve_draft draft;
		memset(&draft, 0, sizeof draft);
		draft.files = files;
		draft.name = rt_names_text_of;
		draft.name_ctx = &sorted;
		draft.symbol_offsets = (rt_u32_view){symbol_offsets, n + 1};
		draft.includes = (rt_include_view){includes, include_total};
		draft.include_offsets = (rt_u32_view){include_offsets, n + 1};
		const dd_status built = rt_resolve_build(&draft, arena, &resolve);
		if (built != DD_OK) return built;
	}

	if (overlay)
	{
		for (size_t i = 0; i < symbol_total; ++i)
		{
			symbols[i].name = tag_id(symbols[i].name);
			symbols[i].scope = tag_id(symbols[i].scope);
			symbols[i].file |= RT_INDEX_OVERLAY_BIT;
		}
		for (size_t i = 0; i < include_total; ++i) includes[i].name = tag_id(includes[i].name);
	}

	index_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.overlay = overlay ? 1u : 0u;
	draft.file_count = n;
	draft.symbol_count = symbol_total;
	draft.include_count = include_total;
	draft.name_count = m;
	draft.path_bytes = ld_string_make(path_bytes, path_total);
	draft.path_offsets = path_offsets;
	draft.path_order = path_order;
	draft.file_ids = file_ids;
	draft.files = entries;
	draft.symbol_offsets = symbol_offsets;
	draft.include_offsets = include_offsets;
	draft.symbols = symbols;
	draft.includes = includes;
	draft.name_bytes = ld_string_make(sorted.blob, sorted.blob_len);
	draft.name_offsets = sorted.offsets;
	draft.name_pos_offsets = name_pos_offsets;
	draft.name_pos = name_pos;
	draft.resolve = resolve;

	const dd_block* block = rt_pack(layout_index, &draft, overlay ? RT_OVERLAY_MAGIC : RT_INDEX_MAGIC,
	                                RT_INDEX_VERSION);
	rt_block_free(resolve);
	if (block == NULL) return DD_NO_MEMORY;
	*out = block;
	return DD_OK;
}

dd_status rt_index_pack(rt_source_view files, const rt_index_part* parts, size_t part_count, bool overlay,
                        const dd_block** out)
{
	*out = NULL;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	const dd_status st = index_pack(&arena, files, parts, part_count, overlay, out);
	dd_arena_free(&arena);
	return st;
}

dd_status rt_index_build_block(rt_source_view sources, sys_pool* pool, rt_index_builder* builder, const dd_block** out)
{
	*out = NULL;
	const size_t n = sources.len;
	const size_t batches = (n + RT_INDEX_BATCH - 1) / RT_INDEX_BATCH;
	uint32_t participants = 1;
	if (pool != NULL && n >= RT_INDEX_PARALLEL_MIN) participants = sys_pool_participants(pool);
	if (participants < 1) participants = 1;
	if (participants > RT_INDEX_WORKERS) participants = RT_INDEX_WORKERS;

	for (uint32_t w = 0; w < participants; ++w) worker_begin(&builder->workers[w]);

	index_scan scan;
	scan.sources = sources;
	scan.builder = builder;
	if (participants == 1) // the pool's dispatch would give workers the caller alone has not begun
	{
		for (size_t b = 0; b < batches; ++b) index_batch(&scan, b, 0);
	}
	else
	{
		sys_pool_run(pool, index_batch, &scan, batches);
	}

	rt_index_part parts[RT_INDEX_WORKERS];
	bool failed = false;
	for (uint32_t w = 0; w < participants; ++w)
	{
		parts[w].names = &builder->workers[w].names;
		parts[w].records = builder->workers[w].records;
		parts[w].count = builder->workers[w].record_count;
		failed = failed || builder->workers[w].failed;
	}
	const dd_status st = failed ? DD_NO_MEMORY : rt_index_pack(sources, parts, participants, false, out);
	for (uint32_t w = 0; w < participants; ++w) worker_end(&builder->workers[w]);
	return st;
}

dd_status rt_index_scan(rt_source_view sources, sys_pool* pool, const dd_block** out)
{
	*out = NULL;
	rt_index_builder* builder = dd_alloc(rt_alloc(), sizeof *builder);
	if (builder == NULL) return DD_NO_MEMORY;
	memset(builder, 0, sizeof *builder);
	const dd_status st = rt_index_build_block(sources, pool, builder, out);
	rt_index_builder_free(builder);
	dd_free(rt_alloc(), builder, sizeof *builder);
	return st;
}

void rt_index_worker_free(rt_index_worker* worker)
{
	if (worker->ready)
	{
		dd_arena_free(&worker->scratch);
		dd_arena_free(&worker->store);
	}
	dd_free(rt_alloc(), worker->raw, worker->raw_cap);
	memset(worker, 0, sizeof *worker);
}

void rt_index_builder_free(rt_index_builder* builder)
{
	for (size_t w = 0; w < RT_INDEX_WORKERS; ++w) rt_index_worker_free(&builder->workers[w]);
}

dd_status rt_index_overlay_block(rt_source_view sources, const dd_string* texts, rt_index_worker* worker,
                                 const dd_block** out)
{
	*out = NULL;
	worker_begin(worker);
	for (size_t i = 0; i < sources.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(&worker->scratch);
		rt_index_record record;
		memset(&record, 0, sizeof record);
		record.file = (uint32_t)i;
		record.language = rt_code_language_of(sources.p[i].path);
		(void)rt_index_worker_parse(worker, (uint32_t)i, sources.p[i].path, texts[i], &record);
		dd_arena_restore(&worker->scratch, mark);
		worker_add_record(worker, &record);
	}
	rt_index_part part;
	part.names = &worker->names;
	part.records = worker->records;
	part.count = worker->record_count;
	const dd_status st = worker->failed ? DD_NO_MEMORY : rt_index_pack(sources, &part, 1, true, out);
	worker_end(worker);
	return st;
}

// The sources block: the paths back to back, their offsets, and the sizes.
static void layout_sources(dd_packer* p, const void* d)
{
	const rt_source_view* sources = d;
	size_t total = 0;
	for (size_t i = 0; i < sources->len; ++i) total += sources->p[i].path.len;
	const dd_ref head = dd_pack_space(p, sizeof(rt_sources_head), 8);
	const dd_ref path_bytes = dd_pack_space(p, total, 1);
	const dd_span path_offsets = dd_pack_array(p, sources->len + 1, sizeof(uint32_t), _Alignof(uint32_t));
	const dd_span sizes = dd_pack_array(p, sources->len, sizeof(uint64_t), _Alignof(uint64_t));

	rt_sources_head* h = dd_packer_at(p, head);
	if (h == NULL) return;
	uint32_t* offsets = dd_packer_records(p, path_offsets);
	uint8_t* bytes = dd_packer_at(p, path_bytes);
	uint64_t* size_out = dd_packer_records(p, sizes);
	size_t at = 0;
	for (size_t i = 0; i < sources->len; ++i)
	{
		offsets[i] = (uint32_t)at;
		if (sources->p[i].path.len != 0) memcpy(bytes + at, sources->p[i].path.p, sources->p[i].path.len);
		at += sources->p[i].path.len;
		size_out[i] = sources->p[i].size;
	}
	offsets[sources->len] = (uint32_t)at;
	h->count = (uint32_t)sources->len;
	h->path_bytes = path_bytes;
	h->path_offsets = path_offsets;
	h->sizes = sizes;
}

const dd_block* rt_index_sources_pack(rt_source_view sources)
{
	return rt_pack(layout_sources, &sources, RT_SOURCES_MAGIC, RT_INDEX_VERSION);
}

size_t rt_index_sources_count(const dd_block* sources)
{
	return sources != NULL ? ((const rt_sources_head*)sources)->count : 0;
}

dd_string rt_index_sources_path(const dd_block* sources, size_t i)
{
	if (sources == NULL || i >= ((const rt_sources_head*)sources)->count) return ld_string_make(NULL, 0);
	const rt_sources_head* h = (const rt_sources_head*)sources;
	size_t n = 0;
	const uint32_t* offsets = dd_block_array(sources, h->path_offsets, sizeof(uint32_t), _Alignof(uint32_t), &n);
	if (offsets == NULL) return ld_string_make(NULL, 0);
	const dd_view_u8 bytes = dd_block_bytes(sources,
	                                        (dd_ref){h->path_bytes.off + offsets[i], offsets[i + 1] - offsets[i]});
	return ld_string_make(bytes.p, bytes.len);
}

uint64_t rt_index_sources_size(const dd_block* sources, size_t i)
{
	if (sources == NULL) return 0;
	const rt_sources_head* h = (const rt_sources_head*)sources;
	size_t n = 0;
	const uint64_t* sizes = dd_block_array(sources, h->sizes, sizeof(uint64_t), _Alignof(uint64_t), &n);
	return sizes != NULL && i < n ? sizes[i] : 0;
}
