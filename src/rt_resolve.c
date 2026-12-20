// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8. Stub: the owner replaces the bodies and keeps these signatures.
#include "rt_resolve.h"

#include <string.h>

#define RRSV_MAGIC 0x56535252u
#define RRSV_VERSION 1u

// The RRSV block: the files and includes it covers, the include targets, and the names of the lookup. Arrays are refs into the
// block; the keys are the basenames (lower case) of the files that declare or include something.
typedef struct rrsv_head
{
	dd_block block;
	uint32_t files;
	uint32_t includes;
	uint32_t names;
	uint32_t pad;
	dd_span offsets;
	dd_span targets;
	dd_span key_refs;
	dd_span name_files;
	dd_ref keys;
} rrsv_head;

typedef struct rrsv_tables
{
	uint32_t files;
	uint32_t includes;
	uint32_t names;
	const uint32_t* offsets;    // files + 1: the first include target of each file
	const uint32_t* targets;    // includes
	const dd_ref* key_refs;     // names: each ref is relative to the start of keys
	const uint32_t* name_files; // names, in key order
	dd_view_u8 keys;
} rrsv_tables;

static void layout_rrsv(dd_packer* p, const void* draft)
{
	const rrsv_tables* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(rrsv_head), 8);
	const dd_span offsets = dd_pack_array(p, (size_t)d->files + 1u, sizeof(uint32_t), sizeof(uint32_t));
	const dd_span targets = dd_pack_array(p, d->includes, sizeof(uint32_t), sizeof(uint32_t));
	const dd_span key_refs = dd_pack_array(p, d->names, sizeof(dd_ref), sizeof(uint32_t));
	const dd_span name_files = dd_pack_array(p, d->names, sizeof(uint32_t), sizeof(uint32_t));
	const dd_ref keys = dd_pack_bytes(p, d->keys);
	rrsv_head* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->files = d->files;
	h->includes = d->includes;
	h->names = d->names;
	h->offsets = offsets;
	h->targets = targets;
	h->key_refs = key_refs;
	h->name_files = name_files;
	h->keys = keys;
	memcpy(dd_packer_records(p, offsets), d->offsets, ((size_t)d->files + 1u) * sizeof(uint32_t));
	if (d->includes != 0) memcpy(dd_packer_records(p, targets), d->targets, (size_t)d->includes * sizeof(uint32_t));
	if (d->names != 0)
	{
		dd_ref* refs = dd_packer_records(p, key_refs);
		for (uint32_t i = 0; i < d->names; ++i)
		{
			refs[i].off = keys.off + d->key_refs[i].off;
			refs[i].len = d->key_refs[i].len;
		}
		memcpy(dd_packer_records(p, name_files), d->name_files, (size_t)d->names * sizeof(uint32_t));
	}
	if (d->keys.len != 0) memcpy(dd_packer_at(p, keys), d->keys.p, d->keys.len);
}

// A growable byte string in an arena.
typedef struct rs_bytes
{
	uint8_t* p;
	size_t len;
	size_t cap;
} rs_bytes;

static bool bytes_put(dd_arena* arena, rs_bytes* b, const dd_string s)
{
	if (s.len > b->cap - b->len)
	{
		size_t cap = b->cap != 0 ? b->cap * 2 : 256;
		if (cap < b->len + s.len) cap = b->len + s.len;
		uint8_t* grown = dd_arena_grow(arena, b->p, b->cap, cap, 1);
		if (grown == NULL) return false;
		b->p = grown;
		b->cap = cap;
	}
	if (s.len != 0) memcpy(b->p + b->len, s.p, s.len);
	b->len += s.len;
	return true;
}

static bool is_sep(const uint8_t c)
{
	return c == '/' || c == '\\';
}

static int32_t cmp_bytes(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	for (size_t i = 0; i < n; ++i)
		if (a.p[i] != b.p[i]) return a.p[i] < b.p[i] ? -1 : 1;
	return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

static dd_string basename_of(const dd_string path)
{
	size_t i = path.len;
	while (i > 0 && !is_sep(path.p[i - 1])) --i;
	return ld_string_sub(path, i, path.len - i);
}

static dd_string block_text(const dd_block* b, const dd_ref r)
{
	const dd_view_u8 v = dd_block_bytes(b, r);
	return ld_string_make(v.p, v.len);
}

dd_status rt_resolve_normal(const dd_string path, dd_arena* arena, dd_string* out)
{
	if (path.len == 0)
	{
		*out = ld_string_make(NULL, 0);
		return DD_OK;
	}
	uint8_t* p = dd_arena_alloc_uninit(arena, path.len, 1);
	if (p == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < path.len; ++i)
	{
		uint8_t c = path.p[i];
		if (c == '\\') c = '/';
		else if (c >= 'A' && c <= 'Z') c = (uint8_t)(c - 'A' + 'a');
		p[i] = c;
	}
	*out = ld_string_make(p, path.len);
	return DD_OK;
}

// Splits text at its separators into parts, where .. takes back a part and . and empty parts are dropped.
static void split_into(const dd_string text, dd_string* parts, size_t* count)
{
	size_t start = 0;
	for (;;)
	{
		size_t end = start;
		while (end < text.len && !is_sep(text.p[end])) ++end;
		const dd_string part = ld_string_sub(text, start, end - start);
		if (dd_string_eq(part, dd_string_cstr("..")))
		{
			if (*count != 0) --*count;
		}
		else if (part.len != 0 && !dd_string_eq(part, dd_string_cstr("."))) parts[(*count)++] = part;
		if (end >= text.len) break;
		start = end + 1;
	}
}

static size_t common_prefix(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	size_t i = 0;
	while (i < n && a.p[i] == b.p[i]) ++i;
	return i;
}

uint32_t rt_resolve_include_from(const rt_resolve_src* src, dd_arena* scratch, const uint32_t from,
                                 const dd_string name)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	uint32_t best = RT_RESOLVE_NO_FILE;
	const dd_string from_path = src->path(src->ctx, from);

	for (size_t sep = from_path.len; sep > 0; --sep)
	{
		if (!is_sep(from_path.p[sep - 1])) continue;
		const uint8_t separator = from_path.p[sep - 1];
		const size_t max_parts = from_path.len + name.len + 1;
		dd_string* parts = dd_arena_array(scratch, max_parts, sizeof(dd_string), _Alignof(dd_string));
		size_t count = 0;
		rs_bytes joined;
		bool ok = parts != NULL;
		memset(&joined, 0, sizeof joined);
		if (ok)
		{
			split_into(ld_string_sub(from_path, 0, sep - 1), parts, &count);
			split_into(name, parts, &count);
			if (from_path.len != 0 && from_path.p[0] == '/') ok = bytes_put(scratch, &joined, dd_string_cstr("/"));
			for (size_t i = 0; ok && i < count; ++i)
			{
				if (joined.len != 0 && joined.p[joined.len - 1] != '/')
					ok = bytes_put(scratch, &joined, ld_string_make(&separator, 1));
				if (ok) ok = bytes_put(scratch, &joined, parts[i]);
			}
		}
		uint32_t found = RT_RESOLVE_NO_FILE;
		if (ok && src->find_exact(src->ctx, ld_string_make(joined.p, joined.len), &found))
		{
			dd_arena_restore(scratch, mark);
			return found;
		}
		break;
	}

	dd_string wanted;
	dd_string from_norm;
	if (rt_resolve_normal(name, scratch, &wanted) != DD_OK ||
	    rt_resolve_normal(from_path, scratch, &from_norm) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return RT_RESOLVE_NO_FILE;
	}
	size_t key_start = wanted.len;
	while (key_start > 0 && wanted.p[key_start - 1] != '/') --key_start;
	const rt_u32_view files = src->named(src->ctx, ld_string_sub(wanted, key_start, wanted.len - key_start), scratch);
	size_t best_shared = 0;
	for (size_t i = 0; i < files.len; ++i)
	{
		dd_string path;
		if (rt_resolve_normal(src->path(src->ctx, files.p[i]), scratch, &path) != DD_OK) break;
		const bool exact = dd_string_eq(path, wanted);
		const bool tail = path.len > wanted.len && path.len >= wanted.len &&
		                  dd_string_eq(ld_string_sub(path, path.len - wanted.len, wanted.len), wanted) &&
		                  path.p[path.len - wanted.len - 1] == '/';
		if (!exact && !tail) continue;
		const size_t shared = common_prefix(path, from_norm);
		if (best == RT_RESOLVE_NO_FILE || shared > best_shared)
		{
			best = files.p[i];
			best_shared = shared;
		}
	}
	dd_arena_restore(scratch, mark);
	return best;
}

rt_u32_view rt_resolve_named(const dd_block* tables, const dd_string key)
{
	rt_u32_view none = {NULL, 0};
	if (tables == NULL) return none;
	const rrsv_head* h = (const rrsv_head*)tables;
	size_t count = 0;
	size_t files_count = 0;
	const dd_ref* refs = dd_block_array(tables, h->key_refs, sizeof(dd_ref), sizeof(uint32_t), &count);
	const uint32_t* files = dd_block_array(tables, h->name_files, sizeof(uint32_t), sizeof(uint32_t), &files_count);
	if (refs == NULL || files == NULL || count == 0 || files_count != count) return none;
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (cmp_bytes(block_text(tables, refs[mid]), key) < 0) lo = mid + 1;
		else hi = mid;
	}
	size_t end = lo;
	while (end < count && dd_string_eq(block_text(tables, refs[end]), key)) ++end;
	rt_u32_view out = {files + lo, end - lo};
	return out;
}

const dd_block* rt_resolve_check(const dd_view_u8 bytes)
{
	return dd_block_check(bytes, RRSV_MAGIC, RRSV_VERSION);
}

uint32_t rt_resolve_target(const dd_block* tables, const uint32_t file, const size_t k)
{
	if (tables == NULL) return RT_RESOLVE_NO_FILE;
	const rrsv_head* h = (const rrsv_head*)tables;
	if (file >= h->files) return RT_RESOLVE_NO_FILE;
	size_t count = 0;
	const uint32_t* offsets = dd_block_array(tables, h->offsets, sizeof(uint32_t), sizeof(uint32_t), &count);
	if (offsets == NULL || count != (size_t)h->files + 1u) return RT_RESOLVE_NO_FILE;
	const uint32_t first = offsets[file];
	const uint32_t end = offsets[file + 1];
	if (end < first || k >= (size_t)(end - first)) return RT_RESOLVE_NO_FILE;
	const uint32_t* targets = dd_block_array(tables, h->targets, sizeof(uint32_t), sizeof(uint32_t), &count);
	if (targets == NULL || (size_t)first + k >= count) return RT_RESOLVE_NO_FILE;
	return targets[(size_t)first + k];
}

// The sorting of the build's id lists: a bottom-up merge over ids, which allocates nothing.
typedef int32_t (*rs_cmp_fn)(const void* ctx, uint32_t a, uint32_t b);

static void sort_ids(uint32_t* a, uint32_t* tmp, const size_t n, const rs_cmp_fn cmp, const void* ctx)
{
	for (size_t width = 1; width < n; width *= 2)
	{
		for (size_t lo = 0; lo < n; lo += 2 * width)
		{
			const size_t mid = lo + width < n ? lo + width : n;
			const size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi)
			{
				if (cmp(ctx, a[j], a[i]) < 0) tmp[k++] = a[j++];
				else tmp[k++] = a[i++];
			}
			while (i < mid) tmp[k++] = a[i++];
			while (j < hi) tmp[k++] = a[j++];
		}
		memcpy(a, tmp, n * sizeof *a);
	}
}

typedef struct build_ctx
{
	const rt_resolve_draft* draft;
	const uint32_t* path_order;
	const uint32_t* key_order;
	size_t key_count;
	const uint32_t* key_off;
	const uint32_t* key_len;
	const uint8_t* blob;
} build_ctx;

static dd_string build_key(const build_ctx* b, const uint32_t file)
{
	return ld_string_make(b->blob + b->key_off[file], b->key_len[file]);
}

static int32_t cmp_path(const void* ctx, const uint32_t a, const uint32_t b)
{
	const rt_resolve_draft* d = ((const build_ctx*)ctx)->draft;
	const int32_t c = cmp_bytes(d->files.p[a].path, d->files.p[b].path);
	return c != 0 ? c : (a < b ? -1 : (a > b ? 1 : 0));
}

static int32_t cmp_key(const void* ctx, const uint32_t a, const uint32_t b)
{
	const build_ctx* bc = ctx;
	const int32_t c = cmp_bytes(build_key(bc, a), build_key(bc, b));
	return c != 0 ? c : (a < b ? -1 : (a > b ? 1 : 0));
}

static bool build_find_exact(const void* ctx, const dd_string path, uint32_t* file)
{
	const build_ctx* b = ctx;
	size_t lo = 0;
	size_t hi = b->draft->files.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const uint32_t f = b->path_order[mid];
		const int32_t c = cmp_bytes(b->draft->files.p[f].path, path);
		if (c == 0)
		{
			*file = f;
			return true;
		}
		if (c < 0) lo = mid + 1;
		else hi = mid;
	}
	return false;
}

static dd_string build_path(const void* ctx, const uint32_t file)
{
	return ((const build_ctx*)ctx)->draft->files.p[file].path;
}

static rt_u32_view build_named(const void* ctx, const dd_string key, dd_arena* scratch)
{
	(void)scratch;
	const build_ctx* b = ctx;
	rt_u32_view none = {NULL, 0};
	size_t lo = 0;
	size_t hi = b->key_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (cmp_bytes(build_key(b, b->key_order[mid]), key) < 0) lo = mid + 1;
		else hi = mid;
	}
	size_t end = lo;
	while (end < b->key_count && dd_string_eq(build_key(b, b->key_order[end]), key)) ++end;
	if (end == lo) return none;
	rt_u32_view out = {b->key_order + lo, end - lo};
	return out;
}

// Works out the RRSV tables of draft in scratch: the keys, their order, the names, and each include's target.
static dd_status prepare_tables(const rt_resolve_draft* d, dd_arena* scratch, rrsv_tables* t)
{
	const size_t n = d->files.len;
	if (d->symbol_offsets.len != n + 1 || d->include_offsets.len != n + 1 || d->includes.len < d->include_offsets.p[n])
		return DD_INVALID_ARGUMENT;
	memset(t, 0, sizeof *t);
	t->files = (uint32_t)n;
	t->includes = (uint32_t)d->includes.len;
	t->offsets = d->include_offsets.p;

	uint32_t* key_off = dd_arena_array(scratch, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* key_len = dd_arena_array(scratch, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* rank = dd_arena_array(scratch, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* entries = dd_arena_array(scratch, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* tmp = dd_arena_array(scratch, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* path_order = dd_arena_array(scratch, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* targets = dd_arena_array(scratch, (size_t)t->includes + 1u, sizeof(uint32_t), _Alignof(uint32_t));
	dd_ref* key_refs = dd_arena_array(scratch, n + 1, sizeof(dd_ref), _Alignof(dd_ref));
	uint32_t* name_files = dd_arena_array(scratch, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	if (!key_off || !key_len || !rank || !entries || !tmp || !path_order || !targets || !key_refs || !name_files)
		return DD_NO_MEMORY;

	rs_bytes blob;
	memset(&blob, 0, sizeof blob);
	size_t m = 0;
	for (size_t f = 0; f < n; ++f)
	{
		const bool symbols = d->symbol_offsets.p[f + 1] > d->symbol_offsets.p[f];
		const bool includes = d->include_offsets.p[f + 1] > d->include_offsets.p[f];
		rank[f] = UINT32_MAX;
		if (!symbols && !includes) continue;
		const dd_string base = basename_of(d->files.p[f].path);
		const size_t at = blob.len;
		if (!bytes_put(scratch, &blob, base)) return DD_NO_MEMORY;
		for (size_t i = at; i < blob.len; ++i)
			if (blob.p[i] >= 'A' && blob.p[i] <= 'Z') blob.p[i] = (uint8_t)(blob.p[i] - 'A' + 'a');
		key_off[f] = (uint32_t)at;
		key_len[f] = (uint32_t)base.len;
		(void)symbols;
	}
	for (size_t f = 0; f < n; ++f)
		if (d->symbol_offsets.p[f + 1] > d->symbol_offsets.p[f]) rank[f] = (uint32_t)m, entries[m++] = (uint32_t)f;
	for (size_t f = 0; f < n; ++f)
		if (d->symbol_offsets.p[f + 1] == d->symbol_offsets.p[f] &&
		    d->include_offsets.p[f + 1] > d->include_offsets.p[f])
			rank[f] = (uint32_t)m, entries[m++] = (uint32_t)f;

	build_ctx bc;
	memset(&bc, 0, sizeof bc);
	bc.draft = d;
	bc.blob = blob.p;
	bc.key_off = key_off;
	bc.key_len = key_len;
	bc.key_count = m;
	bc.key_order = entries;
	sort_ids(entries, tmp, m, cmp_key, &bc);

	for (size_t f = 0; f < n; ++f) path_order[f] = (uint32_t)f;
	sort_ids(path_order, tmp, n, cmp_path, &bc);
	bc.path_order = path_order;

	for (size_t k = 0; k < m; ++k)
	{
		const uint32_t f = entries[k];
		key_refs[k].off = key_off[f];
		key_refs[k].len = key_len[f];
		name_files[k] = f;
	}
	t->names = (uint32_t)m;
	t->key_refs = key_refs;
	t->name_files = name_files;

	const rt_resolve_src src = {&bc, build_find_exact, build_path, build_named};
	for (size_t f = 0; f < n; ++f)
	{
		for (uint32_t i = d->include_offsets.p[f]; i < d->include_offsets.p[f + 1]; ++i)
		{
			const dd_string name = d->name(d->name_ctx, d->includes.p[i].name);
			targets[i] = rt_resolve_include_from(&src, scratch, (uint32_t)f, name);
		}
	}
	t->targets = targets;
	t->keys = dd_string_bytes(ld_string_make(blob.p, blob.len));
	return DD_OK;
}

dd_status rt_resolve_build(const rt_resolve_draft* draft, dd_arena* scratch, const dd_block** out)
{
	rrsv_tables t;
	*out = NULL;
	const dd_status status = prepare_tables(draft, scratch, &t);
	if (status != DD_OK) return status;
	*out = rt_pack(layout_rrsv, &t, RRSV_MAGIC, RRSV_VERSION);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

dd_status rt_resolve_build_scratch(const rt_resolve_draft* draft, dd_arena* scratch, const dd_block** out)
{
	rrsv_tables t;
	*out = NULL;
	const dd_status status = prepare_tables(draft, scratch, &t);
	if (status != DD_OK) return status;
	dd_packer measure;
	memset(&measure, 0, sizeof measure);
	layout_rrsv(&measure, &t);
	if (measure.failed) return DD_NO_MEMORY;
	uint8_t* buf = dd_arena_alloc_uninit(scratch, measure.used, 8);
	if (buf == NULL) return DD_NO_MEMORY;
	dd_packer write;
	memset(&write, 0, sizeof write);
	write.base = buf;
	write.cap = measure.used;
	layout_rrsv(&write, &t);
	if (write.failed || write.used != measure.used) return DD_NO_MEMORY;
	rrsv_head* h = (rrsv_head*)buf;
	h->block.magic = RRSV_MAGIC;
	h->block.version = RRSV_VERSION;
	h->block.size = (uint32_t)measure.used;
	h->block.tag = 0;
	*out = &h->block;
	return DD_OK;
}
