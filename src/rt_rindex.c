// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The reverse index (reverse_index.cpp): the identifiers and trigrams of the workspace's files, packed once
// per scan into one block. A file is named by its position in the sources, so the block holds no path.
#include "rt_rindex.h"
#include "rt_sort.h"

#include "rt_app.h"

#include "rt_cparse.h"

#include "libdesktop/sys/pool.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/compare.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	RT_RINDEX_IDENT_SLOTS = 8192,    // one file's identifier table, as reverse_index.h's file_token_collector has it
	RT_RINDEX_TRIGRAM_SLOTS = 16384, // and its trigram table
	RT_RINDEX_PROBES = 8,
	RT_RINDEX_BUCKETS = 64,
	RT_RINDEX_QUERY_LISTS = 12, // the rarest trigram lists a candidate query intersects
	RT_RINDEX_LIST_FIRST = 256, // the first capacity of a file's list
};

static const uint32_t RT_RINDEX_MAGIC = UINT32_C(0x58495252); // "RRIX", read as a little-endian uint32
static const uint32_t RT_RINDEX_VERSION = 1;

// ---- The block ----------------------------------------------------------------------------------------------------

// The header is the first member of the block's one allocation. Its arrays are refs, so the block holds no pointer.
typedef struct rt_rindex_block
{
	dd_block head;
	uint32_t file_count;
	uint32_t ident_count;
	uint32_t trigram_count;
	uint32_t posting_bytes;
	dd_span file_order;      // u32 per file: the file ids in the order of their paths
	dd_span ident_keys;      // u64 per identifier, sorted: the FNV-1a hash of its bytes
	dd_span ident_offsets;   // u32 per identifier, plus one: identifier i's postings are [i] to [i + 1]
	dd_span trigram_keys;    // u32 per trigram, sorted: a << 16 | b << 8 | c of its folded bytes
	dd_span trigram_offsets; // u32 per trigram, plus one, into the same postings, after the identifiers'
	dd_span trigram_counts;  // u16 per trigram: the files that hold it, clamped to 65535
	dd_ref postings;         // VByte file ids: the identifiers' lists, then the trigrams'
} rt_rindex_block;
_Static_assert(sizeof(rt_rindex_block) == 88, "the header, four u32 and seven refs");

// The build's result in its final arrays; the layout copies them into the block.
typedef struct rt_rindex_draft
{
	uint32_t file_count;
	const uint32_t* file_order;
	uint32_t ident_count;
	const uint64_t* ident_keys;
	const uint32_t* ident_offsets;
	uint32_t trigram_count;
	const uint32_t* trigram_keys;
	const uint32_t* trigram_offsets;
	const uint16_t* trigram_counts;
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
	const dd_span file_order = dd_pack_array(p, d->file_count, sizeof(uint32_t), sizeof(uint32_t));
	const dd_span ident_keys = dd_pack_array(p, d->ident_count, sizeof(uint64_t), sizeof(uint64_t));
	const dd_span ident_offsets = dd_pack_array(p, (size_t)d->ident_count + 1, sizeof(uint32_t), sizeof(uint32_t));
	const dd_span trigram_keys = dd_pack_array(p, d->trigram_count, sizeof(uint32_t), sizeof(uint32_t));
	const dd_span trigram_offsets = dd_pack_array(p, (size_t)d->trigram_count + 1, sizeof(uint32_t), sizeof(uint32_t));
	const dd_span trigram_counts = dd_pack_array(p, d->trigram_count, sizeof(uint16_t), sizeof(uint16_t));
	const dd_ref postings = dd_pack_space(p, d->posting_bytes, 1);
	rt_rindex_block* b = dd_packer_at(p, head);
	if (b == NULL)
	{
		return;
	}
	b->file_count = d->file_count;
	b->ident_count = d->ident_count;
	b->trigram_count = d->trigram_count;
	b->posting_bytes = d->posting_bytes;
	b->file_order = file_order;
	b->ident_keys = ident_keys;
	b->ident_offsets = ident_offsets;
	b->trigram_keys = trigram_keys;
	b->trigram_offsets = trigram_offsets;
	b->trigram_counts = trigram_counts;
	b->postings = postings;
	copy_into(p, file_order, d->file_order, (size_t)d->file_count * sizeof(uint32_t));
	copy_into(p, ident_keys, d->ident_keys, (size_t)d->ident_count * sizeof(uint64_t));
	copy_into(p, ident_offsets, d->ident_offsets, ((size_t)d->ident_count + 1) * sizeof(uint32_t));
	copy_into(p, trigram_keys, d->trigram_keys, (size_t)d->trigram_count * sizeof(uint32_t));
	copy_into(p, trigram_offsets, d->trigram_offsets, ((size_t)d->trigram_count + 1) * sizeof(uint32_t));
	copy_into(p, trigram_counts, d->trigram_counts, (size_t)d->trigram_count * sizeof(uint16_t));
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
	const uint32_t* trigram_keys;
	size_t trigram_count;
	const uint32_t* trigram_offsets;
	const uint16_t* trigram_counts;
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
	parts->trigram_keys = dd_block_array(rindex, head->trigram_keys, sizeof(uint32_t), sizeof(uint32_t), &n);
	if (n != head->trigram_count)
	{
		return false;
	}
	parts->trigram_count = n;
	parts->trigram_offsets = dd_block_array(rindex, head->trigram_offsets, sizeof(uint32_t), sizeof(uint32_t), &n);
	if (n != (size_t)head->trigram_count + 1)
	{
		return false;
	}
	parts->trigram_counts = dd_block_array(rindex, head->trigram_counts, sizeof(uint16_t), sizeof(uint16_t), &n);
	if (n != head->trigram_count)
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

static bool find_trigram(const rt_rindex_parts* parts, uint32_t key, size_t* at)
{
	size_t lo = 0;
	size_t hi = parts->trigram_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (parts->trigram_keys[mid] < key)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	*at = lo;
	return lo < parts->trigram_count && parts->trigram_keys[lo] == key;
}

// ---- Keys and the trigram walk -------------------------------------------------------------------------------------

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

static uint8_t fold_ascii(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
}

static bool is_trigram_byte(uint8_t c)
{
	return c >= 0x20 && c != 0x7F;
}

static uint32_t trigram_key(uint8_t a, uint8_t b, uint8_t c)
{
	return ((uint32_t)a << 16) | ((uint32_t)b << 8) | (uint32_t)c;
}

// The bucket of a trigram key, monotone in the key: 0 to 9 hold the bytes below 'a', 10 to 61 the letters,
// 62 and 63 the rest.
static uint32_t trigram_bucket_of(uint32_t key)
{
	const uint32_t a = (key >> 16) & 0xFFu;
	const uint32_t b = (key >> 8) & 0xFFu;
	if (a < 'a')
	{
		const uint32_t off = a > 0x20u ? a - 0x20u : 0u;
		const uint32_t bucket = (off * 10u) / 65u;
		return bucket < 9u ? bucket : 9u;
	}
	if (a <= 'z')
	{
		return 10u + (a - 'a') * 2u + (b >= 'm' ? 1u : 0u);
	}
	return a < 0x7Du ? 62u : 63u;
}

typedef void (*rt_rindex_trigram_fn)(void* ctx, uint32_t key);

// Calls emit with each folded trigram of text. A run of trigram bytes primes its first two; each later byte makes a
// trigram with the two before it, unless the three are spaces.
static void walk_trigrams(dd_string text, rt_rindex_trigram_fn emit, void* ctx)
{
	uint8_t a = 0;
	uint8_t b = 0;
	uint32_t run = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t raw = text.p[i];
		if (!is_trigram_byte(raw))
		{
			run = 0;
			continue;
		}
		const uint8_t c = fold_ascii(raw);
		if (run < 2)
		{
			a = b;
			b = c;
			++run;
			continue;
		}
		if (!(a == ' ' && b == ' ' && c == ' '))
		{
			emit(ctx, trigram_key(a, b, c));
		}
		a = b;
		b = c;
	}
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

// A file's postings after its parse: the identifiers' hashes and the trigrams, each listed once, in the worker's lists.
typedef struct rt_rindex_entry
{
	const uint64_t* idents;
	size_t ident_count;
	const uint32_t* trigrams;
	size_t trigram_count;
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
	uint32_t* trigrams;
	size_t trigram_count;
	size_t trigram_cap;
	bool trigram_overflow;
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
		memset(w->trigram_stamps, 0, RT_RINDEX_TRIGRAM_SLOTS * sizeof(uint32_t));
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

static void push_trigram(rt_rindex_collect* c, uint32_t value)
{
	if (c->failed)
	{
		return;
	}
	if (c->trigram_count == c->trigram_cap)
	{
		const size_t cap = c->trigram_cap == 0 ? RT_RINDEX_LIST_FIRST : c->trigram_cap * 2;
		uint32_t* grown = dd_arena_grow(c->lists, c->trigrams, c->trigram_cap * sizeof(uint32_t),
		                                cap * sizeof(uint32_t), sizeof(uint32_t));
		if (grown == NULL)
		{
			c->failed = true;
			return;
		}
		c->trigrams = grown;
		c->trigram_cap = cap;
	}
	c->trigrams[c->trigram_count] = value;
	++c->trigram_count;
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

static void add_trigram(rt_rindex_collect* c, uint32_t key)
{
	if (!c->trigram_overflow)
	{
		rt_rindex_worker* w = c->worker;
		size_t slot = (size_t)((key * UINT32_C(2654435761)) >> 18) & (RT_RINDEX_TRIGRAM_SLOTS - 1);
		for (int32_t probe = 0; probe < RT_RINDEX_PROBES; ++probe)
		{
			if (w->trigram_stamps[slot] != w->stamp)
			{
				w->trigram_stamps[slot] = w->stamp;
				w->trigram_keys[slot] = key;
				push_trigram(c, key);
				return;
			}
			if (w->trigram_keys[slot] == key)
			{
				return;
			}
			slot = (slot + 1) & (RT_RINDEX_TRIGRAM_SLOTS - 1);
		}
		c->trigram_overflow = true;
	}
	push_trigram(c, key);
}

static void emit_trigram(void* ctx, uint32_t key)
{
	add_trigram(ctx, key);
}

static void collect_ident(void* ctx, dd_string ident)
{
	add_ident(ctx, ident);
}

static int32_t compare_u64(const void* a, const void* b)
{
	const uint64_t x = *(const uint64_t*)a;
	const uint64_t y = *(const uint64_t*)b;
	return x < y ? -1 : (x > y ? 1 : 0);
}

static int32_t compare_u32(const void* a, const void* b)
{
	const uint32_t x = *(const uint32_t*)a;
	const uint32_t y = *(const uint32_t*)b;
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

static size_t unique_u32(uint32_t* values, size_t count)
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
	if (c->trigram_overflow && c->trigram_count > 1)
	{
		rt_sort(c->trigrams, c->trigram_count, sizeof *c->trigrams, compare_u32);
		c->trigram_count = unique_u32(c->trigrams, c->trigram_count);
	}
}

// The identifiers of text, through the parse. A malformed file keeps the identifiers read before its error.
static void parse_identifiers(rt_rindex_worker* w, rt_rindex_collect* c, dd_string text, uint32_t file)
{
	rt_names names;
	if (rt_names_init(&names, &w->file) != DD_OK)
	{
		c->failed = true;
		return;
	}
	rt_parsed_file parsed;
	const dd_status status = rt_cparse_file(text, file, &names, collect_ident, c, &w->temp, &w->file, &parsed);
	if (status == DD_NO_MEMORY)
	{
		c->failed = true;
	}
}

// Reads one file and lists its postings in the worker's lists. An unreadable file lists nothing.
static void index_file(rt_rindex_worker* w, dd_string path, uint32_t file, rt_rindex_entry* entry)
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
	const dd_arena_mark temp_mark = dd_arena_save(&w->temp);
	const dd_arena_mark file_mark = dd_arena_save(&w->file);
	rt_rindex_collect c;
	collect_begin(&c, w);
	parse_identifiers(w, &c, text, file);
	walk_trigrams(text, emit_trigram, &c);
	collect_finish(&c);
	dd_arena_restore(&w->file, file_mark);
	dd_arena_restore(&w->temp, temp_mark);
	entry->idents = c.idents;
	entry->ident_count = c.ident_count;
	entry->trigrams = c.trigrams;
	entry->trigram_count = c.trigram_count;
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
	dd_arena_init_growable(&w->temp, rt_alloc(), 0);
	dd_arena_init_growable(&w->file, rt_alloc(), 0);
	dd_arena_init_growable(&w->lists, rt_alloc(), 0);
	dd_arena_init_growable(&w->tables, rt_alloc(), 0);
	w->ident_stamps = dd_arena_array(&w->tables, RT_RINDEX_IDENT_SLOTS, sizeof *w->ident_stamps, 4);
	w->ident_keys = dd_arena_array(&w->tables, RT_RINDEX_IDENT_SLOTS, sizeof *w->ident_keys, 8);
	w->trigram_stamps = dd_arena_array(&w->tables, RT_RINDEX_TRIGRAM_SLOTS, sizeof *w->trigram_stamps, 4);
	w->trigram_keys = dd_arena_array(&w->tables, RT_RINDEX_TRIGRAM_SLOTS, sizeof *w->trigram_keys, 4);
	if (w->ident_stamps == NULL || w->ident_keys == NULL || w->trigram_stamps == NULL || w->trigram_keys == NULL)
	{
		dd_arena_free(&w->tables);
		w->ident_stamps = NULL;
		w->ident_keys = NULL;
		w->trigram_stamps = NULL;
		w->trigram_keys = NULL;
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
	dd_arena_free(&w->temp);
	dd_arena_free(&w->file);
	dd_arena_free(&w->lists);
	dd_arena_free(&w->tables);
	w->ident_stamps = NULL;
	w->ident_keys = NULL;
	w->trigram_stamps = NULL;
	w->trigram_keys = NULL;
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

typedef struct rt_rindex_trigram_pair
{
	uint32_t key;
	uint32_t file;
} rt_rindex_trigram_pair;
_Static_assert(sizeof(rt_rindex_trigram_pair) == 8, "a trigram and its file are 8 bytes");

// One of the 64 buckets: its range of pairs, what it holds once sorted, and where its keys and bytes go in the block's
// arrays.
typedef struct rt_rindex_bucket
{
	size_t ident_begin;
	size_t ident_end;
	size_t trigram_begin;
	size_t trigram_end;
	size_t ident_distinct;
	size_t ident_bytes;
	size_t trigram_distinct;
	size_t trigram_bytes;
	size_t ident_key_at;
	size_t ident_byte_at;
	size_t trigram_key_at;
	size_t trigram_byte_at;
} rt_rindex_bucket;

typedef struct rt_rindex_pass
{
	rt_source_view sources;
	sys_pool* pool;
	rt_rindex_worker* workers;
	rt_rindex_entry* entries;
	rt_rindex_ident_pair* ident_pairs;
	rt_rindex_trigram_pair* trigram_pairs;
	rt_rindex_bucket buckets[RT_RINDEX_BUCKETS];
	uint64_t* ident_keys;
	uint32_t* ident_offsets;
	uint32_t* trigram_keys;
	uint32_t* trigram_offsets;
	uint16_t* trigram_counts;
	uint8_t* postings;
	size_t ident_key_total;
	size_t trigram_key_total;
	size_t ident_byte_total;
	size_t posting_total;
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
	index_file(&pass->workers[worker], pass->sources.p[file].path, (uint32_t)file, &pass->entries[file]);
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
	size_t trigram_counts[RT_RINDEX_BUCKETS] = {0};
	size_t ident_total = 0;
	size_t trigram_total = 0;
	for (size_t f = 0; f < pass->sources.len; ++f)
	{
		const rt_rindex_entry* e = &pass->entries[f];
		for (size_t i = 0; i < e->ident_count; ++i)
		{
			++ident_counts[(size_t)(e->idents[i] >> 58)];
		}
		for (size_t i = 0; i < e->trigram_count; ++i)
		{
			++trigram_counts[trigram_bucket_of(e->trigrams[i])];
		}
		if (!dd_add_size(ident_total, e->ident_count, &ident_total) ||
		    !dd_add_size(trigram_total, e->trigram_count, &trigram_total))
		{
			return DD_LIMIT;
		}
	}
	size_t ident_at = 0;
	size_t trigram_at = 0;
	for (size_t k = 0; k < RT_RINDEX_BUCKETS; ++k)
	{
		pass->buckets[k].ident_begin = ident_at;
		ident_at += ident_counts[k];
		pass->buckets[k].ident_end = ident_at;
		pass->buckets[k].trigram_begin = trigram_at;
		trigram_at += trigram_counts[k];
		pass->buckets[k].trigram_end = trigram_at;
	}
	pass->ident_pairs = dd_arena_array(pairs, ident_total, sizeof *pass->ident_pairs, 8);
	pass->trigram_pairs = dd_arena_array(pairs, trigram_total, sizeof *pass->trigram_pairs, 4);
	if (pass->ident_pairs == NULL || pass->trigram_pairs == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t ident_next[RT_RINDEX_BUCKETS];
	size_t trigram_next[RT_RINDEX_BUCKETS];
	for (size_t k = 0; k < RT_RINDEX_BUCKETS; ++k)
	{
		ident_next[k] = pass->buckets[k].ident_begin;
		trigram_next[k] = pass->buckets[k].trigram_begin;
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
		for (size_t i = 0; i < e->trigram_count; ++i)
		{
			const uint32_t key = e->trigrams[i];
			rt_rindex_trigram_pair* at = &pass->trigram_pairs[trigram_next[trigram_bucket_of(key)]++];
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

static int32_t compare_trigram_pairs(const void* a, const void* b)
{
	const rt_rindex_trigram_pair* x = a;
	const rt_rindex_trigram_pair* y = b;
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

static void measure_trigrams(const rt_rindex_trigram_pair* pairs, size_t begin, size_t end, size_t* distinct,
                             size_t* bytes)
{
	*distinct = 0;
	*bytes = 0;
	size_t i = begin;
	while (i < end)
	{
		const uint32_t key = pairs[i].key;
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

static void fill_trigrams(const rt_rindex_trigram_pair* pairs, size_t begin, size_t end, uint32_t* keys,
                          uint32_t* offsets, uint16_t* counts, uint8_t* postings, size_t key_at, size_t byte_at)
{
	size_t k = key_at;
	size_t at = byte_at;
	size_t i = begin;
	while (i < end)
	{
		const uint32_t key = pairs[i].key;
		keys[k] = key;
		offsets[k] = (uint32_t)at;
		bool first = true;
		uint32_t prev = 0;
		size_t files = 0;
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
			++files;
		}
		counts[k] = (uint16_t)(files < UINT16_MAX ? files : UINT16_MAX);
		++k;
	}
}

// place_pairs visits files in order, so stable passes over the 24-bit key also order each posting by file.
static void sort_trigrams(rt_rindex_trigram_pair* pairs, size_t count, dd_arena* scratch)
{
	enum
	{
		bits = 12,
		bins = 1 << bits
	};
	const dd_arena_mark mark = dd_arena_save(scratch);
	rt_rindex_trigram_pair* tmp = count >= bins
	                                  ? dd_arena_array(scratch, count, sizeof *tmp, _Alignof(rt_rindex_trigram_pair))
	                                  : NULL;
	size_t* next = tmp != NULL ? dd_arena_array(scratch, bins, sizeof *next, _Alignof(size_t)) : NULL;
	if (next == NULL)
	{
		dd_arena_restore(scratch, mark);
		rt_sort(pairs, count, sizeof *pairs, compare_trigram_pairs);
		return;
	}
	for (unsigned shift = 0; shift < 24; shift += bits)
	{
		memset(next, 0, bins * sizeof *next);
		const rt_rindex_trigram_pair* from = shift == 0 ? pairs : tmp;
		rt_rindex_trigram_pair* to = shift == 0 ? tmp : pairs;
		for (size_t i = 0; i < count; ++i) ++next[(from[i].key >> shift) & (bins - 1u)];
		size_t at = 0;
		for (size_t i = 0; i < bins; ++i)
		{
			const size_t n = next[i];
			next[i] = at;
			at += n;
		}
		for (size_t i = 0; i < count; ++i) to[next[(from[i].key >> shift) & (bins - 1u)]++] = from[i];
	}
	dd_arena_restore(scratch, mark);
}

static void sort_task(void* ctx, size_t bucket, uint32_t worker)
{
	rt_rindex_pass* pass = ctx;
	rt_rindex_bucket* k = &pass->buckets[bucket];
	const size_t idents = k->ident_end - k->ident_begin;
	if (idents > 1)
	{
		rt_sort(&pass->ident_pairs[k->ident_begin], idents, sizeof *pass->ident_pairs, compare_ident_pairs);
	}
	const size_t trigrams = k->trigram_end - k->trigram_begin;
	if (trigrams > 1)
	{
		sort_trigrams(&pass->trigram_pairs[k->trigram_begin], trigrams, &pass->workers[worker].temp);
	}
	measure_idents(pass->ident_pairs, k->ident_begin, k->ident_end, &k->ident_distinct, &k->ident_bytes);
	measure_trigrams(pass->trigram_pairs, k->trigram_begin, k->trigram_end, &k->trigram_distinct, &k->trigram_bytes);
}

// Places the buckets' keys and bytes end to end, and allocates the block's arrays: identifiers first in the postings,
// trigrams after.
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
	size_t trigram_keys = 0;
	size_t trigram_bytes = 0;
	for (size_t k = 0; k < RT_RINDEX_BUCKETS; ++k)
	{
		pass->buckets[k].trigram_key_at = trigram_keys;
		pass->buckets[k].trigram_byte_at = ident_bytes + trigram_bytes;
		trigram_keys += pass->buckets[k].trigram_distinct;
		trigram_bytes += pass->buckets[k].trigram_bytes;
	}
	size_t postings = 0;
	if (!dd_add_size(ident_bytes, trigram_bytes, &postings))
	{
		return DD_LIMIT;
	}
	if (ident_keys > UINT32_MAX || trigram_keys > UINT32_MAX || postings > UINT32_MAX)
	{
		return DD_LIMIT;
	}
	pass->ident_keys = dd_arena_array(build, ident_keys, sizeof *pass->ident_keys, 8);
	pass->ident_offsets = dd_arena_array(build, ident_keys + 1, sizeof *pass->ident_offsets, 4);
	pass->trigram_keys = dd_arena_array(build, trigram_keys, sizeof *pass->trigram_keys, 4);
	pass->trigram_offsets = dd_arena_array(build, trigram_keys + 1, sizeof *pass->trigram_offsets, 4);
	pass->trigram_counts = dd_arena_array(build, trigram_keys, sizeof *pass->trigram_counts, 2);
	pass->postings = dd_arena_array(build, postings, 1, 1);
	if (pass->ident_keys == NULL || pass->ident_offsets == NULL || pass->trigram_keys == NULL ||
	    pass->trigram_offsets == NULL || pass->trigram_counts == NULL || pass->postings == NULL)
	{
		return DD_NO_MEMORY;
	}
	pass->ident_key_total = ident_keys;
	pass->trigram_key_total = trigram_keys;
	pass->ident_byte_total = ident_bytes;
	pass->posting_total = postings;
	return DD_OK;
}

static void fill_task(void* ctx, size_t bucket, uint32_t worker)
{
	(void)worker;
	rt_rindex_pass* pass = ctx;
	const rt_rindex_bucket* k = &pass->buckets[bucket];
	fill_idents(pass->ident_pairs, k->ident_begin, k->ident_end, pass->ident_keys, pass->ident_offsets, pass->postings,
	            k->ident_key_at, k->ident_byte_at);
	fill_trigrams(pass->trigram_pairs, k->trigram_begin, k->trigram_end, pass->trigram_keys, pass->trigram_offsets,
	              pass->trigram_counts, pass->postings, k->trigram_key_at, k->trigram_byte_at);
}

static void fill_buckets(rt_rindex_pass* pass)
{
	run_tasks(pass->pool, fill_task, pass, RT_RINDEX_BUCKETS);
	pass->ident_offsets[pass->ident_key_total] = (uint32_t)pass->ident_byte_total;
	pass->trigram_offsets[pass->trigram_key_total] = (uint32_t)pass->posting_total;
}

typedef struct rt_rindex_path
{
	dd_string path;
	uint32_t file;
} rt_rindex_path;

static int32_t compare_paths(const void* a, const void* b)
{
	const rt_rindex_path* x = a;
	const rt_rindex_path* y = b;
	const int32_t order = txt_icmp(x->path, y->path);
	if (order != 0)
	{
		return order < 0 ? -1 : 1;
	}
	return x->file < y->file ? -1 : (x->file > y->file ? 1 : 0);
}

static dd_status pack_block(rt_rindex_pass* pass, dd_arena* build, const dd_block** out)
{
	const size_t files = pass->sources.len;
	uint32_t* file_order = dd_arena_array(build, files, sizeof *file_order, 4);
	rt_rindex_path* paths = dd_arena_array(build, files, sizeof *paths, 8);
	if (file_order == NULL || paths == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t f = 0; f < files; ++f)
	{
		paths[f].path = pass->sources.p[f].path;
		paths[f].file = (uint32_t)f;
	}
	if (files > 1)
	{
		rt_sort(paths, files, sizeof *paths, compare_paths);
	}
	for (size_t f = 0; f < files; ++f)
	{
		file_order[f] = paths[f].file;
	}
	const rt_rindex_draft draft = {
		.file_count = (uint32_t)files,
		.file_order = file_order,
		.ident_count = (uint32_t)pass->ident_key_total,
		.ident_keys = pass->ident_keys,
		.ident_offsets = pass->ident_offsets,
		.trigram_count = (uint32_t)pass->trigram_key_total,
		.trigram_keys = pass->trigram_keys,
		.trigram_offsets = pass->trigram_offsets,
		.trigram_counts = pass->trigram_counts,
		.posting_bytes = (uint32_t)pass->posting_total,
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
		status = pack_block(pass, build, out);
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

// The ids of acc that the list also holds, into out, which holds as many as acc: a merge of the two, in order.
static size_t intersect_list(const uint32_t* acc, size_t acc_len, rt_rindex_cursor* list, uint32_t* out)
{
	size_t i = 0;
	size_t kept = 0;
	uint32_t value = 0;
	bool have = cursor_next(list, &value);
	while (have && i < acc_len)
	{
		if (acc[i] < value)
		{
			++i;
		}
		else if (acc[i] > value)
		{
			have = cursor_next(list, &value);
		}
		else
		{
			out[kept] = value;
			++kept;
			++i;
			have = cursor_next(list, &value);
		}
	}
	return kept;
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

typedef struct rt_rindex_gather
{
	uint32_t* keys;
	size_t count;
} rt_rindex_gather;

static void gather_key(void* ctx, uint32_t key)
{
	rt_rindex_gather* g = ctx;
	g->keys[g->count] = key;
	++g->count;
}

// A trigram of the query with its list in the block.
typedef struct rt_rindex_term
{
	uint32_t key;
	uint32_t index;
	uint32_t count;
} rt_rindex_term;

static int32_t compare_terms(const void* a, const void* b)
{
	const rt_rindex_term* x = a;
	const rt_rindex_term* y = b;
	if (x->count != y->count)
	{
		return x->count < y->count ? -1 : 1;
	}
	if (x->key != y->key)
	{
		return x->key < y->key ? -1 : 1;
	}
	return 0;
}

bool rt_rindex_candidates_in(const dd_block* rindex, dd_string text, dd_arena* scratch, rt_u32_view* out)
{
	*out = (rt_u32_view){0};
	rt_rindex_parts parts;
	if (text.len < 3 || !rindex_parts(rindex, &parts))
	{
		return false;
	}
	uint32_t* keys = dd_arena_array(scratch, text.len, sizeof *keys, 4);
	if (keys == NULL)
	{
		return false;
	}
	rt_rindex_gather gather = {keys, 0};
	walk_trigrams(text, gather_key, &gather);
	if (gather.count == 0)
	{
		return false;
	}
	rt_sort(keys, gather.count, sizeof *keys, compare_u32);
	const size_t distinct = unique_u32(keys, gather.count);
	rt_rindex_term* terms = dd_arena_array(scratch, distinct, sizeof *terms, 4);
	if (terms == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < distinct; ++i)
	{
		size_t at = 0;
		if (!find_trigram(&parts, keys[i], &at))
		{
			return true;
		}
		terms[i].key = keys[i];
		terms[i].index = (uint32_t)at;
		terms[i].count = parts.trigram_counts[at];
	}
	rt_sort(terms, distinct, sizeof *terms, compare_terms);

	const uint32_t first = terms[0].index;
	const size_t first_len = count_ids(parts.postings, parts.trigram_offsets[first], parts.trigram_offsets[first + 1]);
	if (first_len == 0)
	{
		return true;
	}
	uint32_t* acc = dd_arena_array(scratch, first_len, sizeof *acc, 4);
	uint32_t* tmp = dd_arena_array(scratch, first_len, sizeof *tmp, 4);
	if (acc == NULL || tmp == NULL)
	{
		return false;
	}
	rt_rindex_cursor list = list_cursor(parts.postings, parts.trigram_offsets[first], parts.trigram_offsets[first + 1]);
	size_t acc_len = 0;
	while (acc_len < first_len && cursor_next(&list, &acc[acc_len]))
	{
		++acc_len;
	}
	const size_t lists = distinct < RT_RINDEX_QUERY_LISTS ? distinct : RT_RINDEX_QUERY_LISTS;
	for (size_t i = 1; i < lists && acc_len != 0; ++i)
	{
		const uint32_t at = terms[i].index;
		rt_rindex_cursor next = list_cursor(parts.postings, parts.trigram_offsets[at], parts.trigram_offsets[at + 1]);
		const size_t kept = intersect_list(acc, acc_len, &next, tmp);
		uint32_t* swap = acc;
		acc = tmp;
		tmp = swap;
		acc_len = kept;
	}
	out->p = acc;
	out->len = acc_len;
	return true;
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

size_t rt_rindex_trigram_count_in(const dd_block* rindex)
{
	const rt_rindex_block* head = rindex_head(rindex);
	return head != NULL ? head->trigram_count : 0;
}
