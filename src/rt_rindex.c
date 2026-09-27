// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The reverse index (reverse_index.cpp): the identifiers of the workspace's files, packed once
// per scan into one block. A file is named by its position in the sources, so the block holds no path.
#include "rt_rindex.h"
#include "rt_sort.h"

#include "rt_app.h"

#include "rt_code.h"
#include "rt_keywords.h"
#include "rt_lang.h"

#include "libdesktop/sys/pool.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/compare.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	RT_RINDEX_IDENT_SLOTS = 8192, // one file's identifier table, as reverse_index.h's file_token_collector has it
	RT_RINDEX_PROBES = 8,
	RT_RINDEX_BUCKETS = 64,
	RT_RINDEX_LIST_FIRST = 256, // the first capacity of a file's list
};

static const uint32_t RT_RINDEX_MAGIC = UINT32_C(0x58495252); // "RRIX", read as a little-endian uint32
static const uint32_t RT_RINDEX_VERSION = 2;

// ---- The block ----------------------------------------------------------------------------------------------------

// The header is the first member of the block's one allocation. Its arrays are refs, so the block holds no pointer.
typedef struct rt_rindex_block
{
	dd_block head;
	uint32_t file_count;
	uint32_t ident_count;
	uint32_t posting_bytes;
	dd_span ident_keys;    // u64 per identifier, sorted: the FNV-1a hash of its bytes
	dd_span ident_offsets; // u32 per identifier, plus one: identifier i's postings are [i] to [i + 1]
	dd_ref postings;       // the bytes: a list's first file id, then the gaps, each a VByte
} rt_rindex_block;
_Static_assert(sizeof(rt_rindex_block) == 52, "the header, three u32 and three refs");

// The build's result in its final arrays; the layout copies them into the block.
typedef struct rt_rindex_draft
{
	uint32_t file_count;
	uint32_t ident_count;
	const uint64_t* ident_keys;
	const uint32_t* ident_offsets;
	uint32_t posting_bytes;
	const uint8_t* postings;
} rt_rindex_draft;

static void copy_into(const dd_packer* p, dd_span s, const void* src, size_t bytes)
{
	void* dst = dd_packer_records(p, s);
	if (dst != NULL && bytes != 0)
	{
		memcpy(dst, src, bytes);
	}
}

static void layout_block(dd_packer* p, const void* raw)
{
	const rt_rindex_draft* d = raw;
	const dd_ref head = dd_pack_space(p, sizeof(rt_rindex_block), 8);
	const dd_span ident_keys = dd_pack_array(p, d->ident_count, sizeof(uint64_t), sizeof(uint64_t));
	const dd_span ident_offsets = dd_pack_array(p, (size_t)d->ident_count + 1, sizeof(uint32_t), sizeof(uint32_t));
	const dd_ref postings = dd_pack_space(p, d->posting_bytes, 1);
	rt_rindex_block* b = dd_packer_at(p, head);
	if (b == NULL)
	{
		return;
	}
	b->file_count = d->file_count;
	b->ident_count = d->ident_count;
	b->posting_bytes = d->posting_bytes;
	b->ident_keys = ident_keys;
	b->ident_offsets = ident_offsets;
	b->postings = postings;
	copy_into(p, ident_keys, d->ident_keys, (size_t)d->ident_count * sizeof(uint64_t));
	copy_into(p, ident_offsets, d->ident_offsets, ((size_t)d->ident_count + 1) * sizeof(uint32_t));
	void* posting_out = dd_packer_at(p, postings);
	if (posting_out != NULL && d->posting_bytes != 0)
	{
		memcpy(posting_out, d->postings, d->posting_bytes);
	}
}

// The arrays of a block, each checked against its count.
typedef struct rt_rindex_parts
{
	const uint64_t* ident_keys;
	size_t ident_count;
	const uint32_t* ident_offsets;
	dd_view_u8 postings;
} rt_rindex_parts;

static const rt_rindex_block* rindex_head(const dd_block* rindex)
{
	if (rindex == NULL || rindex->magic != RT_RINDEX_MAGIC || rindex->version != RT_RINDEX_VERSION)
	{
		return NULL;
	}
	if (rindex->size < sizeof(rt_rindex_block))
	{
		return NULL;
	}
	return (const rt_rindex_block*)rindex;
}

// False when rindex is not a reverse index, or one of its refs does not lie in it.
static bool rindex_parts(const dd_block* rindex, rt_rindex_parts* parts)
{
	const rt_rindex_block* head = rindex_head(rindex);
	if (head == NULL)
	{
		return false;
	}
	size_t n = 0;
	parts->ident_keys = dd_block_array(rindex, head->ident_keys, sizeof(uint64_t), sizeof(uint64_t), &n);
	if (n != head->ident_count)
	{
		return false;
	}
	parts->ident_count = n;
	parts->ident_offsets = dd_block_array(rindex, head->ident_offsets, sizeof(uint32_t), sizeof(uint32_t), &n);
	if (n != (size_t)head->ident_count + 1)
	{
		return false;
	}
	parts->postings = dd_block_bytes(rindex, head->postings);
	return parts->postings.len == head->posting_bytes;
}

static bool find_ident(const rt_rindex_parts* parts, uint64_t key, size_t* at)
{
	size_t lo = 0;
	size_t hi = parts->ident_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (parts->ident_keys[mid] < key)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	*at = lo;
	return lo < parts->ident_count && parts->ident_keys[lo] == key;
}

// ---- Keys -----------------------------------------------------------------------------------------------------------

static uint64_t ident_hash(dd_string text)
{
	uint64_t h = UINT64_C(14695981039346656037);
	for (size_t i = 0; i < text.len; ++i)
	{
		h ^= (uint64_t)text.p[i];
		h *= UINT64_C(1099511628211);
	}
	return h;
}

// ---- Reading sources -----------------------------------------------------------------------------------------------

void rt_source_reader_init(rt_source_reader* reader)
{
	*reader = (rt_source_reader){0};
	dd_arena_init_growable(&reader->worker.scratch, rt_alloc(), 0);
	dd_arena_init_growable(&reader->worker.store, rt_alloc(), 0);
}

void rt_source_reader_free(rt_source_reader* reader)
{
	dd_arena_free(&reader->worker.scratch);
	dd_arena_free(&reader->worker.store);
	dd_free(rt_alloc(), reader->worker.raw, reader->worker.raw_cap);
	reader->worker.raw = NULL;
	reader->worker.raw_cap = 0;
	reader->worker.ready = false;
	reader->keep = (dd_arena_mark){0};
}

// The previous text is freed first, by restoring to the mark below the buffers. A read that grew the buffers keeps its
// own text too, since the mark has to sit above the buffers.
dd_status rt_source_read(rt_source_reader* reader, dd_string path, dd_string* text)
{
	rt_index_worker* w = &reader->worker;
	dd_arena_restore(&w->scratch, reader->keep);
	uint8_t* const raw = w->raw;
	const size_t raw_cap = w->raw_cap;
	const dd_status status = rt_index_read_source(path, (uint64_t)RT_INDEXED_SOURCE_MAX, w, text);
	if (w->raw != raw || w->raw_cap != raw_cap)
	{
		reader->keep = dd_arena_save(&w->scratch);
	}
	return status;
}

// ---- One file's postings ------------------------------------------------------------------------------------------

// A file's postings after its parse: the identifiers' hashes, each listed once, in the worker's lists.
typedef struct rt_rindex_entry
{
	const uint64_t* idents;
	size_t ident_count;
	bool failed; // an allocation was refused, so the build fails
} rt_rindex_entry;

typedef struct rt_rindex_collect
{
	rt_rindex_worker* worker;
	dd_arena* lists;
	uint64_t* idents;
	size_t ident_count;
	size_t ident_cap;
	bool ident_overflow; // the table is full: later identifiers go in unchecked, and finishing sorts them out
	bool failed;
} rt_rindex_collect;

static void collect_begin(rt_rindex_collect* c, rt_rindex_worker* w)
{
	*c = (rt_rindex_collect){0};
	c->worker = w;
	c->lists = &w->lists;
	if (++w->stamp == 0)
	{
		memset(w->ident_stamps, 0, RT_RINDEX_IDENT_SLOTS * sizeof(uint32_t));
		w->stamp = 1;
	}
}

static void push_ident(rt_rindex_collect* c, uint64_t value)
{
	if (c->failed)
	{
		return;
	}
	if (c->ident_count == c->ident_cap)
	{
		const size_t cap = c->ident_cap == 0 ? RT_RINDEX_LIST_FIRST : c->ident_cap * 2;
		uint64_t* grown = dd_arena_grow(c->lists, c->idents, c->ident_cap * sizeof(uint64_t), cap * sizeof(uint64_t),
		                                sizeof(uint64_t));
		if (grown == NULL)
		{
			c->failed = true;
			return;
		}
		c->idents = grown;
		c->ident_cap = cap;
	}
	c->idents[c->ident_count] = value;
	++c->ident_count;
}

// An identifier of two bytes or more, once per file: the table answers most repeats, and a full table lists the rest.
static void add_ident(rt_rindex_collect* c, dd_string ident)
{
	if (ident.len < 2)
	{
		return;
	}
	const uint64_t h = ident_hash(ident);
	if (!c->ident_overflow)
	{
		rt_rindex_worker* w = c->worker;
		size_t slot = (size_t)(h & (RT_RINDEX_IDENT_SLOTS - 1));
		for (int32_t probe = 0; probe < RT_RINDEX_PROBES; ++probe)
		{
			if (w->ident_stamps[slot] != w->stamp)
			{
				w->ident_stamps[slot] = w->stamp;
				w->ident_keys[slot] = h;
				push_ident(c, h);
				return;
			}
			if (w->ident_keys[slot] == h)
			{
				return;
			}
			slot = (slot + 1) & (RT_RINDEX_IDENT_SLOTS - 1);
		}
		c->ident_overflow = true;
	}
	push_ident(c, h);
}

static int32_t compare_u64(const void* a, const void* b)
{
	const uint64_t x = *(const uint64_t*)a;
	const uint64_t y = *(const uint64_t*)b;
	return x < y ? -1 : (x > y ? 1 : 0);
}

static size_t unique_u64(uint64_t* values, size_t count)
{
	size_t kept = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (kept == 0 || values[i] != values[kept - 1])
		{
			values[kept] = values[i];
			++kept;
		}
	}
	return kept;
}

// The overflowed lists are sorted and made unique; a list that never overflowed is unique already.
static void collect_finish(rt_rindex_collect* c)
{
	if (c->ident_overflow && c->ident_count > 1)
	{
		rt_sort(c->idents, c->ident_count, sizeof *c->idents, compare_u64);
		c->ident_count = unique_u64(c->idents, c->ident_count);
	}
}

// The names in text, each a posting. A C or C++ keyword is none.
static void list_names(rt_rindex_collect* c, dd_string text, txt_language language)
{
	rt_lang_names names;
	txt_token token;
	rt_lang_names_begin(&names, language, text);
	while (!c->failed && rt_lang_names_next(&names, &token))
	{
		const dd_string name = txt_token_text(text, &token);
		if (rt_keyword_of(language, name) == RT_KW_NONE) add_ident(c, name);
	}
}

// Reads one file and lists its postings in the worker's lists. An unreadable file lists nothing.
static void index_file(rt_rindex_worker* w, dd_string path, rt_rindex_entry* entry)
{
	*entry = (rt_rindex_entry){0};
	dd_string text = {0};
	const dd_status status = rt_source_read(&w->reader, path, &text);
	if (status == DD_NO_MEMORY)
	{
		entry->failed = true;
		return;
	}
	if (status != DD_OK)
	{
		return;
	}
	rt_rindex_collect c;
	collect_begin(&c, w);
	list_names(&c, text, rt_code_syntax_of(path));
	collect_finish(&c);
	entry->idents = c.idents;
	entry->ident_count = c.ident_count;
	entry->failed = c.failed;
}

// ---- Workers -------------------------------------------------------------------------------------------------------

static dd_status worker_ready(rt_rindex_worker* w)
{
	if (w->ready)
	{
		return DD_OK;
	}
	rt_source_reader_init(&w->reader);
	dd_arena_init_growable(&w->lists, rt_alloc(), 0);
	dd_arena_init_growable(&w->tables, rt_alloc(), 0);
	w->ident_stamps = dd_arena_array(&w->tables, RT_RINDEX_IDENT_SLOTS, sizeof *w->ident_stamps, 4);
	w->ident_keys = dd_arena_array(&w->tables, RT_RINDEX_IDENT_SLOTS, sizeof *w->ident_keys, 8);
	if (w->ident_stamps == NULL || w->ident_keys == NULL)
	{
		dd_arena_free(&w->tables);
		w->ident_stamps = NULL;
		w->ident_keys = NULL;
		return DD_NO_MEMORY;
	}
	w->stamp = 0;
	w->ready = true;
	return DD_OK;
}

static void worker_free(rt_rindex_worker* w)
{
	if (!w->ready)
	{
		return;
	}
	rt_source_reader_free(&w->reader);
	dd_arena_free(&w->lists);
	dd_arena_free(&w->tables);
	w->ident_stamps = NULL;
	w->ident_keys = NULL;
	w->stamp = 0;
	w->ready = false;
}

// ---- The build -----------------------------------------------------------------------------------------------------

typedef struct rt_rindex_ident_pair
{
	uint64_t key;
	uint32_t file;
	uint32_t pad;
} rt_rindex_ident_pair;
_Static_assert(sizeof(rt_rindex_ident_pair) == 16, "an identifier and its file are 16 bytes");

// One of the 64 buckets: its range of pairs, what it holds once sorted, and where its keys and bytes go in the block's
// arrays.
typedef struct rt_rindex_bucket
{
	size_t ident_begin;
	size_t ident_end;
	size_t ident_distinct;
	size_t ident_bytes;
	size_t ident_key_at;
	size_t ident_byte_at;
} rt_rindex_bucket;

typedef struct rt_rindex_pass
{
	rt_source_view sources;
	sys_pool* pool;
	rt_rindex_worker* workers;
	rt_rindex_entry* entries;
	rt_rindex_ident_pair* ident_pairs;
	rt_rindex_bucket buckets[RT_RINDEX_BUCKETS];
	uint64_t* ident_keys;
	uint32_t* ident_offsets;
	uint8_t* postings;
	size_t ident_key_total;
	size_t ident_byte_total;
} rt_rindex_pass;

// Runs fn over count tasks on pool, or on the caller when there is no pool.
static void run_tasks(sys_pool* pool, dd_task_fn* fn, void* ctx, size_t count)
{
	if (count == 0)
	{
		return;
	}
	if (pool == NULL)
	{
		for (size_t t = 0; t < count; ++t)
		{
			fn(ctx, t, 0);
		}
		return;
	}
	sys_pool_run(pool, fn, ctx, count);
}

static void parse_task(void* ctx, size_t file, uint32_t worker)
{
	rt_rindex_pass* pass = ctx;
	LD_CHECK(worker < RT_INDEX_WORKERS);
	index_file(&pass->workers[worker], pass->sources.p[file].path, &pass->entries[file]);
}

static dd_status parse_files(rt_rindex_pass* pass, dd_arena* build)
{
	const size_t files = pass->sources.len;
	pass->entries = dd_arena_array(build, files, sizeof *pass->entries, 8);
	if (pass->entries == NULL)
	{
		return DD_NO_MEMORY;
	}
	run_tasks(pass->pool, parse_task, pass, files);
	for (size_t f = 0; f < files; ++f)
	{
		if (pass->entries[f].failed)
		{
			return DD_NO_MEMORY;
		}
	}
	return DD_OK;
}

// The pairs of every file, scattered into their buckets: the count pass sizes each bucket, the scatter pass fills it.
static dd_status place_pairs(rt_rindex_pass* pass, dd_arena* pairs)
{
	size_t ident_counts[RT_RINDEX_BUCKETS] = {0};
	size_t ident_total = 0;
	for (size_t f = 0; f < pass->sources.len; ++f)
	{
		const rt_rindex_entry* e = &pass->entries[f];
		for (size_t i = 0; i < e->ident_count; ++i)
		{
			++ident_counts[(size_t)(e->idents[i] >> 58)];
		}
		if (!dd_add_size(ident_total, e->ident_count, &ident_total))
		{
			return DD_LIMIT;
		}
	}
	size_t ident_at = 0;
	for (size_t k = 0; k < RT_RINDEX_BUCKETS; ++k)
	{
		pass->buckets[k].ident_begin = ident_at;
		ident_at += ident_counts[k];
		pass->buckets[k].ident_end = ident_at;
	}
	pass->ident_pairs = dd_arena_array(pairs, ident_total, sizeof *pass->ident_pairs, 8);
	if (pass->ident_pairs == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t ident_next[RT_RINDEX_BUCKETS];
	for (size_t k = 0; k < RT_RINDEX_BUCKETS; ++k)
	{
		ident_next[k] = pass->buckets[k].ident_begin;
	}
	for (size_t f = 0; f < pass->sources.len; ++f)
	{
		const rt_rindex_entry* e = &pass->entries[f];
		for (size_t i = 0; i < e->ident_count; ++i)
		{
			const uint64_t key = e->idents[i];
			rt_rindex_ident_pair* at = &pass->ident_pairs[ident_next[(size_t)(key >> 58)]++];
			at->key = key;
			at->file = (uint32_t)f;
		}
	}
	return DD_OK;
}

static int32_t compare_ident_pairs(const void* a, const void* b)
{
	const rt_rindex_ident_pair* x = a;
	const rt_rindex_ident_pair* y = b;
	if (x->key != y->key)
	{
		return x->key < y->key ? -1 : 1;
	}
	if (x->file != y->file)
	{
		return x->file < y->file ? -1 : 1;
	}
	return 0;
}

static size_t varint_size(uint32_t value)
{
	size_t n = 1;
	while (value >= 0x80u)
	{
		value >>= 7;
		++n;
	}
	return n;
}

static size_t varint_write(uint8_t* p, uint32_t value)
{
	size_t n = 0;
	while (value >= 0x80u)
	{
		p[n] = (uint8_t)((value & 0x7Fu) | 0x80u);
		++n;
		value >>= 7;
	}
	p[n] = (uint8_t)value;
	return n + 1;
}

// The distinct identifiers of a sorted bucket and the bytes of their postings: a posting is the first file id, then the
// gaps.
static void measure_idents(const rt_rindex_ident_pair* pairs, size_t begin, size_t end, size_t* distinct, size_t* bytes)
{
	*distinct = 0;
	*bytes = 0;
	size_t i = begin;
	while (i < end)
	{
		const uint64_t key = pairs[i].key;
		++*distinct;
		bool first = true;
		uint32_t prev = 0;
		for (; i < end && pairs[i].key == key; ++i)
		{
			const uint32_t file = pairs[i].file;
			if (!first && file == prev)
			{
				continue;
			}
			*bytes += varint_size(first ? file : file - prev);
			prev = file;
			first = false;
		}
	}
}

// Writes a bucket's identifiers, from key_at, and their postings, from byte_at: the same walk as measure_idents.
static void fill_idents(const rt_rindex_ident_pair* pairs, size_t begin, size_t end, uint64_t* keys, uint32_t* offsets,
                        uint8_t* postings, size_t key_at, size_t byte_at)
{
	size_t k = key_at;
	size_t at = byte_at;
	size_t i = begin;
	while (i < end)
	{
		const uint64_t key = pairs[i].key;
		keys[k] = key;
		offsets[k] = (uint32_t)at;
		++k;
		bool first = true;
		uint32_t prev = 0;
		for (; i < end && pairs[i].key == key; ++i)
		{
			const uint32_t file = pairs[i].file;
			if (!first && file == prev)
			{
				continue;
			}
			at += varint_write(postings + at, first ? file : file - prev);
			prev = file;
			first = false;
		}
	}
}

static void sort_task(void* ctx, size_t bucket, uint32_t worker)
{
	(void)worker;
	rt_rindex_pass* pass = ctx;
	rt_rindex_bucket* k = &pass->buckets[bucket];
	const size_t idents = k->ident_end - k->ident_begin;
	if (idents > 1)
	{
		rt_sort(&pass->ident_pairs[k->ident_begin], idents, sizeof *pass->ident_pairs, compare_ident_pairs);
	}
	measure_idents(pass->ident_pairs, k->ident_begin, k->ident_end, &k->ident_distinct, &k->ident_bytes);
}

// Places the buckets' keys and bytes end to end, and allocates the block's arrays.
static dd_status place_buckets(rt_rindex_pass* pass, dd_arena* build)
{
	size_t ident_keys = 0;
	size_t ident_bytes = 0;
	for (size_t k = 0; k < RT_RINDEX_BUCKETS; ++k)
	{
		pass->buckets[k].ident_key_at = ident_keys;
		pass->buckets[k].ident_byte_at = ident_bytes;
		ident_keys += pass->buckets[k].ident_distinct;
		ident_bytes += pass->buckets[k].ident_bytes;
	}
	if (ident_keys > UINT32_MAX || ident_bytes > UINT32_MAX)
	{
		return DD_LIMIT;
	}
	pass->ident_keys = dd_arena_array(build, ident_keys, sizeof *pass->ident_keys, 8);
	pass->ident_offsets = dd_arena_array(build, ident_keys + 1, sizeof *pass->ident_offsets, 4);
	pass->postings = dd_arena_array(build, ident_bytes, 1, 1);
	if (pass->ident_keys == NULL || pass->ident_offsets == NULL || pass->postings == NULL)
	{
		return DD_NO_MEMORY;
	}
	pass->ident_key_total = ident_keys;
	pass->ident_byte_total = ident_bytes;
	return DD_OK;
}

static void fill_task(void* ctx, size_t bucket, uint32_t worker)
{
	(void)worker;
	rt_rindex_pass* pass = ctx;
	const rt_rindex_bucket* k = &pass->buckets[bucket];
	fill_idents(pass->ident_pairs, k->ident_begin, k->ident_end, pass->ident_keys, pass->ident_offsets, pass->postings,
	            k->ident_key_at, k->ident_byte_at);
}

static void fill_buckets(rt_rindex_pass* pass)
{
	run_tasks(pass->pool, fill_task, pass, RT_RINDEX_BUCKETS);
	pass->ident_offsets[pass->ident_key_total] = (uint32_t)pass->ident_byte_total;
}

static dd_status pack_block(rt_rindex_pass* pass, const dd_block** out)
{
	const size_t files = pass->sources.len;
	const rt_rindex_draft draft = {
		.file_count = (uint32_t)files,
		.ident_count = (uint32_t)pass->ident_key_total,
		.ident_keys = pass->ident_keys,
		.ident_offsets = pass->ident_offsets,
		.posting_bytes = (uint32_t)pass->ident_byte_total,
		.postings = pass->postings,
	};
	const dd_block* block = rt_pack(layout_block, &draft, RT_RINDEX_MAGIC, RT_RINDEX_VERSION);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	*out = block;
	return DD_OK;
}

static dd_status build_steps(rt_rindex_pass* pass, dd_arena* pairs, dd_arena* build, const dd_block** out)
{
	dd_status status = parse_files(pass, build);
	if (status == DD_OK)
	{
		status = place_pairs(pass, pairs);
	}
	if (status == DD_OK)
	{
		run_tasks(pass->pool, sort_task, pass, RT_RINDEX_BUCKETS);
		status = place_buckets(pass, build);
	}
	if (status == DD_OK)
	{
		fill_buckets(pass);
		status = pack_block(pass, out);
	}
	return status;
}

dd_status rt_rindex_build_in(rt_rindex_builder* builder, rt_source_view sources, sys_pool* pool, const dd_block** out)
{
	*out = NULL;
	if (sources.len > UINT32_MAX)
	{
		return DD_LIMIT;
	}
	const uint32_t participants = pool != NULL ? sys_pool_participants(pool) : 1;
	if (participants > RT_INDEX_WORKERS)
	{
		return DD_LIMIT;
	}
	dd_status status = DD_OK;
	for (uint32_t w = 0; w < participants && status == DD_OK; ++w)
	{
		status = worker_ready(&builder->workers[w]);
	}
	dd_arena_mark marks[RT_INDEX_WORKERS];
	for (uint32_t w = 0; w < participants; ++w)
	{
		marks[w] = dd_arena_save(&builder->workers[w].lists);
	}
	dd_arena pairs;
	dd_arena build;
	dd_arena_init_growable(&pairs, rt_alloc(), 0);
	dd_arena_init_growable(&build, rt_alloc(), 0);
	rt_rindex_pass* pass = NULL;
	if (status == DD_OK)
	{
		pass = dd_arena_alloc(&build, sizeof *pass, 8);
		if (pass == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	if (status == DD_OK)
	{
		pass->sources = sources;
		pass->pool = pool;
		pass->workers = builder->workers;
		status = build_steps(pass, &pairs, &build, out);
	}
	dd_arena_free(&pairs);
	dd_arena_free(&build);
	for (uint32_t w = 0; w < participants; ++w)
	{
		dd_arena_restore(&builder->workers[w].lists, marks[w]);
	}
	return status;
}

static rt_rindex_builder rt_rindex_shared;
static sys_mutex rt_rindex_shared_lock;

dd_status rt_rindex_scan(rt_source_view sources, sys_pool* pool, const dd_block** out)
{
	sys_mutex_lock_exclusive(&rt_rindex_shared_lock);
	const dd_status status = rt_rindex_build_in(&rt_rindex_shared, sources, pool, out);
	sys_mutex_unlock_exclusive(&rt_rindex_shared_lock);
	return status;
}

void rt_rindex_builder_free(rt_rindex_builder* builder)
{
	for (uint32_t w = 0; w < RT_INDEX_WORKERS; ++w)
	{
		worker_free(&builder->workers[w]);
	}
}

rt_input* rt_rindex_input(void)
{
	rt_app* app = rt_state();
	rt_rindex_state* state = &app->rindex;
	if (state->generation == 0 || state->published != state->generation || state->paired_index == 0 ||
	    state->paired_index != app->index.generation || state->paired_index != app->index.published ||
	    app->index.input == NULL || app->index.input->block == NULL)
		return NULL;
	return state->input;
}

// RT_JOB_REVERSE's work on its strand: the sources of the job's input are built on the job's pool with the state's builder, and the
// result, or null when the build fails, is the job's one delivery.
static void rindex_job_work(void* ctx, const rt_ticket ticket)
{
	rt_rindex_job* job = ctx;
	const size_t n = rt_index_sources_count(job->input.block);
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	const dd_block* result = NULL;
	dd_status st = DD_NO_MEMORY;
	rt_source* list = dd_arena_alloc_uninit(&arena, (n != 0 ? n : 1) * sizeof *list, _Alignof(rt_source));
	if (list != NULL)
	{
		for (size_t i = 0; i < n; ++i)
		{
			list[i].path = rt_index_sources_path(job->input.block, i);
			list[i].size = rt_index_sources_size(job->input.block, i);
		}
		const rt_source_view sources = {list, n};
		st = rt_rindex_build_in(job->builder, sources, job->pool, &result);
	}
	dd_arena_free(&arena);
	if (st != DD_OK)
	{
		rt_block_free(result);
		result = NULL;
	}
	rt_job_deliver(job->jobs, ticket, result);
}

dd_status rt_rindex_build(rt_source_view sources)
{
	rt_app* app = rt_state();
	rt_rindex_state* state = &app->rindex;
	rt_rindex_job* job = NULL;
	for (size_t k = 0; k < RT_JOB_QUEUE_MAX && job == NULL; ++k)
	{
		if (rt_input_is_free(&state->jobs[k].input))
		{
			job = &state->jobs[k];
		}
	}
	if (job == NULL)
	{
		return DD_LIMIT;
	}

	const dd_block* sources_block = rt_index_sources_pack(sources);
	if (sources_block == NULL)
	{
		return DD_NO_MEMORY;
	}
	rt_input_init(&job->input, sources_block);
	job->jobs = &app->jobs;
	job->pool = &app->jobs.pool;
	job->builder = &state->builder;

	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_REVERSE);
	state->paired_index = 0;
	state->generation = ticket.generation;
	const dd_status status = rt_job_run_input(&app->jobs, ticket, &job->input, rindex_job_work, job);
	if (status != DD_OK)
	{
		rt_input_release(&job->input);
		return status;
	}
	state->building = true;
	return DD_OK;
}

void rt_rindex_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_rindex_state* state = &app->rindex;
	state->building = rt_job_running(&app->jobs, RT_JOB_REVERSE);
	if (result == NULL)
	{
		return;
	}
	if (!rt_job_is_current(&app->jobs, ticket) || ticket.generation != state->generation)
	{
		rt_block_free(result);
		return;
	}

	rt_input* slot = NULL;
	for (size_t i = 0; i < RT_INDEX_VERSIONS && slot == NULL; ++i)
	{
		if (rt_input_is_free(&state->versions[i]))
		{
			slot = &state->versions[i];
		}
	}
	if (slot == NULL)
	{
		rt_block_free(result);
		return;
	}
	rt_input_init(slot, result);
	rt_input* previous = state->input;
	state->input = slot;
	state->published = ticket.generation;
	if (previous != NULL)
	{
		rt_input_release(previous);
	}
	rt_flow_invalidate(RT_INVALID_STATUS);
}

void rt_rindex_stop(void)
{
	sys_mutex_lock_exclusive(&rt_rindex_shared_lock);
	rt_rindex_builder_free(&rt_rindex_shared);
	sys_mutex_unlock_exclusive(&rt_rindex_shared_lock);
	rt_rindex_state* state = &rt_state()->rindex;
	rt_rindex_builder_free(&state->builder);
	if (state->input != NULL)
	{
		rt_input_release(state->input);
		state->input = NULL;
	}
}

// ---- Queries -------------------------------------------------------------------------------------------------------

// Reads one VByte file id at *pos, before end; false when the list ends inside a value.
static bool read_vbyte(const uint8_t* p, size_t end, size_t* pos, uint32_t* out)
{
	uint32_t value = 0;
	for (uint32_t shift = 0; shift <= 28; shift += 7)
	{
		if (*pos >= end)
		{
			return false;
		}
		const uint8_t b = p[*pos];
		++*pos;
		value |= (uint32_t)(b & 0x7Fu) << shift;
		if ((b & 0x80u) == 0)
		{
			*out = value;
			return true;
		}
	}
	return false;
}

// A posting list read in order. The first id is absolute, the rest are gaps.
typedef struct rt_rindex_cursor
{
	const uint8_t* p;
	size_t pos;
	size_t end;
	uint32_t prev;
	bool first;
} rt_rindex_cursor;

static rt_rindex_cursor list_cursor(dd_view_u8 postings, uint32_t begin, uint32_t end)
{
	rt_rindex_cursor c = {postings.p, begin, end, 0, true};
	if (begin > end || end > postings.len)
	{
		c.pos = 0;
		c.end = 0;
	}
	return c;
}

static bool cursor_next(rt_rindex_cursor* c, uint32_t* value)
{
	uint32_t gap = 0;
	if (!read_vbyte(c->p, c->end, &c->pos, &gap))
	{
		return false;
	}
	*value = c->first ? gap : c->prev + gap;
	c->first = false;
	c->prev = *value;
	return true;
}

// The ids a list holds: one per byte that ends a VByte value.
static size_t count_ids(dd_view_u8 postings, uint32_t begin, uint32_t end)
{
	if (begin > end || end > postings.len)
	{
		return 0;
	}
	size_t n = 0;
	for (size_t i = begin; i < end; ++i)
	{
		if ((postings.p[i] & 0x80u) == 0)
		{
			++n;
		}
	}
	return n;
}

dd_status rt_rindex_files_with_in(const dd_block* rindex, dd_string identifier, dd_arena* scratch, rt_u32_view* out)
{
	*out = (rt_u32_view){0};
	if (identifier.len < 2)
	{
		return DD_OK;
	}
	rt_rindex_parts parts;
	if (!rindex_parts(rindex, &parts))
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t at = 0;
	if (!find_ident(&parts, ident_hash(identifier), &at))
	{
		return DD_OK;
	}
	const uint32_t begin = parts.ident_offsets[at];
	const uint32_t end = parts.ident_offsets[at + 1];
	const size_t count = count_ids(parts.postings, begin, end);
	if (count == 0)
	{
		return DD_OK;
	}
	uint32_t* ids = dd_arena_array(scratch, count, sizeof *ids, 4);
	if (ids == NULL)
	{
		return DD_NO_MEMORY;
	}
	rt_rindex_cursor list = list_cursor(parts.postings, begin, end);
	size_t n = 0;
	while (n < count && cursor_next(&list, &ids[n]))
	{
		++n;
	}
	out->p = ids;
	out->len = n;
	return DD_OK;
}

size_t rt_rindex_file_count_in(const dd_block* rindex)
{
	const rt_rindex_block* head = rindex_head(rindex);
	return head != NULL ? head->file_count : 0;
}

size_t rt_rindex_ident_count_in(const dd_block* rindex)
{
	const rt_rindex_block* head = rindex_head(rindex);
	return head != NULL ? head->ident_count : 0;
}
