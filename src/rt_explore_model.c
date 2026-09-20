// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was not
// distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Explore model's builder (explore_model.cpp), its packing into one block, and the readers over it.

#include "rt_explore_model.h"

#include "rt_alloc.h"
#include "rt_cmake.h"
#include "rt_index.h"
#include "rt_refs.h"
#include "rt_sort.h"

#include "libdesktop/text/json.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	EXPLORE_CHUNK = 256 * 1024,
	SMALL_FILE_MAX = 512 * 1024,
	TARGETS_MAX = 42,
	NCCD_EXACT_MAX = 1200,
	NCCD_SAMPLE = 600,
	NCCD_REACH_MAX = 512,
	DSM_MAX = 24,
	LAYER_MAX = 12,
	SIDE_MAX = 16,
	DUP_SCAN_MAX = 320,
	DUP_BRIEF_MAX = 40,
	DUP_MIN_BYTES = 4096,
	WARNINGS_MAX = 8,
	COUPLES_MAX = 128,
	HOTSPOTS_MAX = 400,
	NAMESPACE_FILES_MAX = 8,
	SINK_BYTES = 512,
};

static const uint32_t NONE = UINT32_MAX;
static const uint64_t FNV_BASIS = 14695981039346656037ULL;
static const uint64_t FNV_PRIME = 1099511628211ULL;

// ---- Text ---------------------------------------------------------------------------------------------------------------

static uint8_t lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

static bool ieq(dd_string a, dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (lower(a.p[i]) != lower(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

static bool ieq_c(dd_string a, const char* b)
{
	return ieq(a, dd_string_cstr(b));
}

static int32_t icmp(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	for (size_t i = 0; i < n; ++i)
	{
		const uint8_t x = lower(a.p[i]);
		const uint8_t y = lower(b.p[i]);
		if (x != y)
		{
			return x < y ? -1 : 1;
		}
	}
	return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

static bool ifind(dd_string hay, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (needle.len > hay.len)
	{
		return false;
	}
	for (size_t i = 0; i + needle.len <= hay.len; ++i)
	{
		if (ieq(dd_string_make(hay.p + i, needle.len), needle))
		{
			return true;
		}
	}
	return false;
}

static bool ifind_c(dd_string hay, const char* needle)
{
	return ifind(hay, dd_string_cstr(needle));
}

static bool starts(dd_string s, const char* prefix)
{
	const size_t n = strlen(prefix);
	return s.len >= n && memcmp(s.p, prefix, n) == 0;
}

static bool iends(dd_string s, const char* suffix)
{
	const size_t n = strlen(suffix);
	return s.len >= n && ieq(dd_string_make(s.p + s.len - n, n), dd_string_make((const uint8_t*)suffix, n));
}

static dd_string sub(dd_string s, size_t from, size_t len)
{
	if (from > s.len)
	{
		from = s.len;
	}
	if (len > s.len - from)
	{
		len = s.len - from;
	}
	return dd_string_make(s.p + from, len);
}

static size_t rfind_byte(dd_string s, uint8_t c, size_t before)
{
	size_t i = before < s.len ? before : s.len;
	while (i > 0)
	{
		--i;
		if (s.p[i] == c)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static size_t find_byte(dd_string s, uint8_t c, size_t from)
{
	for (size_t i = from; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static size_t find_text(dd_string s, const char* needle, size_t from)
{
	const size_t n = strlen(needle);
	for (size_t i = from; i + n <= s.len; ++i)
	{
		if (memcmp(s.p + i, needle, n) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static dd_string trim_blanks(dd_string s)
{
	while (s.len > 0 && (s.p[0] == ' ' || s.p[0] == '\t'))
	{
		s = sub(s, 1, s.len);
	}
	while (s.len > 0 && (s.p[s.len - 1] == ' ' || s.p[s.len - 1] == '\t'))
	{
		--s.len;
	}
	return s;
}

static dd_string folder_of(dd_string rel)
{
	const size_t slash = rfind_byte(rel, '/', rel.len);
	return slash == SIZE_MAX ? dd_string_make(NULL, 0) : sub(rel, 0, slash);
}

static dd_string leaf_of(dd_string path)
{
	const size_t slash = rfind_byte(path, '/', path.len);
	return slash == SIZE_MAX ? path : sub(path, slash + 1, path.len);
}

static uint32_t ihash(dd_string s)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < s.len; ++i)
	{
		h ^= lower(s.p[i]);
		h *= 16777619u;
	}
	return h;
}

// ---- The builder's memory -----------------------------------------------------------------------------------------------

typedef struct vec
{
	void* p;
	uint32_t len;
	uint32_t cap;
} vec;

// A case-folded multimap from text to a value: open addressing, sized once, insertion order kept within a key
typedef struct imap_entry
{
	dd_string key;
	uint32_t hash;
	uint32_t value;
} imap_entry;

typedef struct imap
{
	imap_entry* slots;
	uint32_t mask;
	uint32_t count;
} imap;

typedef struct imap_iter
{
	const imap* map;
	dd_string key;
	uint32_t hash;
	uint32_t at;
	uint32_t seen;
} imap_iter;

typedef struct builder
{
	uint64_t sink[(SINK_BYTES + 7) / 8];
	dd_arena* arena;
	const rt_explore_request* req;
	bool failed;
	vec pool; // the block's text, at offset sizeof(rt_explore_head)
	vec files;
	vec tree;
	vec graph_nodes[RT_GRAPH_COUNT];
	vec graph_edges[RT_GRAPH_COUNT];
	vec dsm_nodes;
	vec dsm_cells;
	vec hotspots;
	vec days;
	vec day_files;
	vec commits;
	vec file_days;
	vec bursts;
	vec uncommitted;
	vec cycles;
	vec cycle_files;
	vec couples;
	vec raw_edges; // rt_explore_edge between file ids
	vec pairs;     // pair_u32: the include edges between file ids, sorted and distinct
	vec repos;
	vec path_order;
	vec items;
	vec item_symbols;
	vec blast;
	vec twins;
	vec warnings;
	rt_explore_head head;
	dd_string* norm;      // per file: its path with '/'
	dd_string* repo_norm; // per repository: its path with '/' and a '/' after it
	imap by_path;         // norm -> file id
	bool has_code;
} builder;

static void* vec_push(builder* b, vec* v, size_t size, size_t align)
{
	if (v->len == v->cap)
	{
		const uint32_t cap = v->cap != 0 ? v->cap * 2 : 16;
		void* p = dd_arena_grow(b->arena, v->p, (size_t)v->cap * size, (size_t)cap * size, align);
		if (p == NULL)
		{
			b->failed = true;
			memset(b->sink, 0, sizeof b->sink);
			return b->sink;
		}
		v->p = p;
		v->cap = cap;
	}
	uint8_t* at = (uint8_t*)v->p + (size_t)v->len * size;
	memset(at, 0, size);
	++v->len;
	return at;
}

#define VEC_PUSH(b, v, type) ((type*)vec_push((b), (v), sizeof(type), _Alignof(type)))
#define VEC_AT(v, type, i) (((type*)(v).p)[i])

static void* scratch_array(builder* b, size_t count, size_t size, size_t align)
{
	void* p = dd_arena_array(b->arena, count != 0 ? count : 1, size, align);
	if (p == NULL)
	{
		b->failed = true;
	}
	return p;
}

#define SCRATCH(b, n, type) ((type*)scratch_array((b), (n), sizeof(type), _Alignof(type)))

// text into the block's pool: a ref the packed block resolves
static dd_ref pool_add(builder* b, dd_string s)
{
	dd_ref r = {0, 0};
	if (s.len == 0)
	{
		return r;
	}
	const uint32_t off = b->pool.len;
	for (size_t i = 0; i <= s.len; ++i)
	{
		uint8_t* c = VEC_PUSH(b, &b->pool, uint8_t);
		*c = i < s.len ? s.p[i] : 0;
	}
	r.off = (uint32_t)sizeof(rt_explore_head) + off;
	r.len = (uint32_t)s.len;
	return r;
}

static dd_string norm_path(builder* b, dd_string p)
{
	uint8_t* out = dd_arena_alloc_uninit(b->arena, p.len + 1, 1);
	if (out == NULL)
	{
		b->failed = true;
		return dd_string_make(NULL, 0);
	}
	for (size_t i = 0; i < p.len; ++i)
	{
		out[i] = p.p[i] == '\\' ? (uint8_t)'/' : p.p[i];
	}
	out[p.len] = 0;
	return dd_string_make(out, p.len);
}

static dd_string join2(builder* b, dd_string a, dd_string c)
{
	uint8_t* out = dd_arena_alloc_uninit(b->arena, a.len + c.len + 1, 1);
	if (out == NULL)
	{
		b->failed = true;
		return dd_string_make(NULL, 0);
	}
	if (a.len != 0)
	{
		memcpy(out, a.p, a.len);
	}
	if (c.len != 0)
	{
		memcpy(out + a.len, c.p, c.len);
	}
	out[a.len + c.len] = 0;
	return dd_string_make(out, a.len + c.len);
}

static void imap_init(builder* b, imap* m, size_t expected)
{
	uint32_t cap = 32;
	while (cap < expected * 2 + 16 && cap < (1u << 30))
	{
		cap *= 2;
	}
	m->slots = SCRATCH(b, cap, imap_entry);
	m->mask = m->slots != NULL ? cap - 1 : 0;
	m->count = 0;
	if (m->slots != NULL)
	{
		memset(m->slots, 0, (size_t)cap * sizeof *m->slots);
	}
}

static bool imap_add(imap* m, dd_string key, uint32_t value)
{
	if (m->slots == NULL || m->count + 1 >= m->mask)
	{
		return false;
	}
	const uint32_t h = ihash(key);
	uint32_t at = h & m->mask;
	while (m->slots[at].value != 0)
	{
		at = (at + 1) & m->mask;
	}
	m->slots[at].key = key.p != NULL ? key : dd_string_make((const uint8_t*)"", 0);
	m->slots[at].hash = h;
	m->slots[at].value = value + 1;
	++m->count;
	return true;
}

static imap_iter imap_begin(const imap* m, dd_string key)
{
	imap_iter it = {m, key, ihash(key), 0, 0};
	it.at = m->slots != NULL ? it.hash & m->mask : 0;
	return it;
}

static bool imap_next(imap_iter* it, uint32_t* value)
{
	const imap* m = it->map;
	if (m->slots == NULL)
	{
		return false;
	}
	while (it->seen <= m->mask)
	{
		const imap_entry* e = &m->slots[it->at];
		if (e->value == 0)
		{
			return false;
		}
		it->at = (it->at + 1) & m->mask;
		++it->seen;
		if (e->hash == it->hash && ieq(e->key, it->key))
		{
			*value = e->value - 1;
			return true;
		}
	}
	return false;
}

static bool imap_find(const imap* m, dd_string key, uint32_t* value)
{
	imap_iter it = imap_begin(m, key);
	return imap_next(&it, value);
}

static bool imap_put_unique(imap* m, dd_string key, uint32_t value)
{
	uint32_t old = 0;
	if (imap_find(m, key, &old))
	{
		return false;
	}
	return imap_add(m, key, value);
}

static bool file_lookup(const builder* b, dd_string path, dd_arena* scratch, uint32_t* fid)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	uint8_t* tmp = dd_arena_alloc_uninit(scratch, path.len + 1, 1);
	bool found = false;
	if (tmp != NULL)
	{
		for (size_t i = 0; i < path.len; ++i)
		{
			tmp[i] = path.p[i] == '\\' ? (uint8_t)'/' : path.p[i];
		}
		found = imap_find(&b->by_path, dd_string_make(tmp, path.len), fid);
	}
	dd_arena_restore(scratch, mark);
	return found;
}

#define FILES(b) ((rt_explore_file*)(b)->files.p)

static dd_string file_name(const builder* b, uint32_t fid)
{
	return b->req->files[fid].name;
}

static dd_string file_rel(const builder* b, uint32_t fid)
{
	return b->req->files[fid].rel_path;
}

// ---- Shared measures ----------------------------------------------------------------------------------------------------

static bool is_test_filename(dd_string name, dd_string rel_path)
{
	return ifind_c(name, "test") || ifind_c(rel_path, "/tests/") || ifind_c(rel_path, "/test/") ||
	       ifind_c(name, "_spec.") || ifind_c(name, ".spec.");
}

static bool is_generic_module(dd_string name)
{
	return ieq_c(name, "mod.rs") || ieq_c(name, "lib.rs") || ieq_c(name, "main.rs") || ieq_c(name, "__init__.py") ||
	       ieq_c(name, "index.ts") || ieq_c(name, "index.js");
}

// A generic entry or module name (mod.rs, __init__.py, index.ts) labelled with its module folder, skipping a plain src
static dd_string graph_file_label(builder* b, uint32_t fid)
{
	const dd_string name = file_name(b, fid);
	const dd_string rel = file_rel(b, fid);
	if (!is_generic_module(name))
	{
		return name;
	}
	const size_t s1 = rfind_byte(rel, '/', rel.len);
	if (s1 == SIZE_MAX || s1 == 0)
	{
		return name;
	}
	const size_t s0 = rfind_byte(rel, '/', s1);
	dd_string dir = s0 == SIZE_MAX ? sub(rel, 0, s1) : sub(rel, s0 + 1, s1 - s0 - 1);
	if (ieq_c(dir, "src") && s0 != SIZE_MAX && s0 > 0)
	{
		const size_t prev = rfind_byte(rel, '/', s0);
		dir = prev == SIZE_MAX ? sub(rel, 0, s0) : sub(rel, prev + 1, s0 - prev - 1);
	}
	if (dir.len == 0)
	{
		return name;
	}
	const dd_string slash = dd_string_cstr("/");
	return join2(b, join2(b, dir, slash), name);
}

rt_explore_health rt_explore_health_of(const rt_explore_file* f)
{
	rt_explore_health h = {10.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
	if (!rt_code_is_code_category((rt_code_category)f->cat))
	{
		return h;
	}
	if (f->max_complexity > 10)
	{
		if (f->max_complexity <= 45)
		{
			h.complexity = (float)(f->max_complexity - 10) * 0.06f;
		}
		else
		{
			const float extra = (float)log2((double)f->max_complexity / 45.0) * 0.65f;
			h.complexity = 2.1f + (extra < 2.1f ? extra : 2.1f);
		}
	}
	if (f->max_nesting > 3)
	{
		const float n = (float)(f->max_nesting - 3) * 0.45f;
		h.nesting = n < 1.8f ? n : 1.8f;
	}
	if (f->bytes > 30000)
	{
		const float s = (float)log2((double)f->bytes / 30000.0) * 0.50f;
		h.size = s < 1.5f ? s : 1.5f;
	}
	if (f->out_degree > 12)
	{
		const float c = (float)(f->out_degree - 12) * 0.08f;
		h.coupling = c < 1.2f ? c : 1.2f;
	}
	if (f->in_cycle)
	{
		h.cycle = 1.2f;
	}
	if (f->duplicate_blocks > 0)
	{
		const float d = (float)f->duplicate_blocks * 0.30f;
		h.duplication = d < 1.2f ? d : 1.2f;
	}
	float score = 10.0f - (h.complexity + h.nesting + h.size + h.coupling + h.cycle + h.duplication);
	h.score = score < 1.0f ? 1.0f : score > 10.0f ? 10.0f : score;
	return h;
}

// ---- Duplicate blocks ---------------------------------------------------------------------------------------------------

typedef struct norm_line
{
	uint64_t hash;
	uint32_t line_no;
	dd_string snippet;
} norm_line;

typedef struct window_slot
{
	uint64_t hash;
	uint32_t line_no; // zero: empty
} window_slot;

// Repeated normalised four-line windows, skipping short, comment and import lines: one clone of eight lines counts once
static dd_status find_duplicates(dd_string path, size_t max_results, dd_arena* arena, rt_explore_duplicates* out)
{
	out->p = NULL;
	out->len = 0;
	out->total = 0;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), EXPLORE_CHUNK);
	const dd_string text = rt_cmake_read_text(path, SMALL_FILE_MAX, &scratch);
	dd_status status = DD_OK;
	if (text.len < 256)
	{
		dd_arena_free(&scratch);
		return DD_OK;
	}
	size_t line_cap = 256;
	size_t line_count = 0;
	norm_line* lines = dd_arena_array(&scratch, line_cap, sizeof *lines, _Alignof(norm_line));
	size_t pos = 0;
	uint32_t line_no = 1;
	while (pos < text.len && lines != NULL)
	{
		size_t end = find_byte(text, '\n', pos);
		if (end == SIZE_MAX)
		{
			end = text.len;
		}
		dd_string ln = sub(text, pos, end - pos);
		pos = end + 1;
		const uint32_t cur = line_no++;
		while (ln.len > 0 && (ln.p[0] == ' ' || ln.p[0] == '\t' || ln.p[0] == '\r'))
		{
			ln = sub(ln, 1, ln.len);
		}
		while (ln.len > 0 && (ln.p[ln.len - 1] == ' ' || ln.p[ln.len - 1] == '\t' || ln.p[ln.len - 1] == '\r'))
		{
			--ln.len;
		}
		if (ln.len < 18 || starts(ln, "//") || starts(ln, "/*") || starts(ln, "*") || starts(ln, "#include") ||
		    starts(ln, "using ") || starts(ln, "import "))
		{
			continue;
		}
		uint64_t h = FNV_BASIS;
		for (size_t i = 0; i < ln.len; ++i)
		{
			if (ln.p[i] == ' ' || ln.p[i] == '\t')
			{
				continue;
			}
			h ^= ln.p[i];
			h *= FNV_PRIME;
		}
		if (line_count == line_cap)
		{
			lines = dd_arena_grow(&scratch, lines, line_cap * sizeof *lines, line_cap * 2 * sizeof *lines,
			                      _Alignof(norm_line));
			line_cap *= 2;
			if (lines == NULL)
			{
				break;
			}
		}
		lines[line_count].hash = h;
		lines[line_count].line_no = cur;
		lines[line_count].snippet = sub(ln, 0, ln.len < 96 ? ln.len : 96);
		++line_count;
	}
	if (lines == NULL)
	{
		dd_arena_free(&scratch);
		return DD_NO_MEMORY;
	}
	if (line_count < 8)
	{
		dd_arena_free(&scratch);
		return DD_OK;
	}
	size_t cap = 64;
	while (cap < line_count * 2)
	{
		cap *= 2;
	}
	window_slot* seen = dd_arena_array(&scratch, cap, sizeof *seen, _Alignof(window_slot));
	rt_explore_duplicate* found = max_results != 0 ? dd_arena_array(arena, max_results, sizeof *found,
	                                                                _Alignof(rt_explore_duplicate))
	                                               : NULL;
	if (seen == NULL || (max_results != 0 && found == NULL))
	{
		dd_arena_free(&scratch);
		return DD_NO_MEMORY;
	}
	memset(seen, 0, cap * sizeof *seen);
	uint32_t dups = 0;
	for (size_t i = 0; i + 4 <= line_count; ++i)
	{
		uint64_t wh = FNV_BASIS;
		for (size_t k = 0; k < 4; ++k)
		{
			wh ^= lines[i + k].hash;
			wh *= FNV_PRIME;
		}
		size_t at = (size_t)(wh ^ (wh >> 32)) & (cap - 1);
		while (seen[at].line_no != 0 && seen[at].hash != wh)
		{
			at = (at + 1) & (cap - 1);
		}
		if (seen[at].line_no == 0)
		{
			seen[at].hash = wh;
			seen[at].line_no = lines[i].line_no;
			continue;
		}
		++dups;
		if (out->len < max_results)
		{
			rt_explore_duplicate* d = &found[out->len++];
			d->line_a = seen[at].line_no;
			d->line_b = lines[i].line_no;
			d->snippet = dd_arena_string(arena, lines[i].snippet);
			if (d->snippet.len != lines[i].snippet.len)
			{
				status = DD_NO_MEMORY;
			}
		}
		i += 3;
	}
	out->p = found;
	out->total = (uint16_t)(dups < 65535u ? dups : 65535u);
	dd_arena_free(&scratch);
	return status;
}

dd_status rt_explore_find_duplicates(dd_string path, size_t max_results, dd_arena* arena, rt_explore_duplicates* out)
{
	return find_duplicates(path, max_results, arena, out);
}

uint16_t rt_explore_count_duplicates(dd_string path)
{
	rt_explore_duplicates d;
	return find_duplicates(path, 0, NULL, &d) == DD_OK ? d.total : 0;
}

// ---- Tarjan's components and Lakos's NCCD -------------------------------------------------------------------------------

typedef struct pair_u32
{
	uint32_t u;
	uint32_t v;
} pair_u32;

typedef struct scc_result
{
	int32_t* comp_id; // -1 when unvisited
	uint32_t* comp_size;
	uint32_t comp_count;
	uint32_t cycle_count;  // components of two nodes or more
	uint32_t cyclic_nodes; // the nodes in them
} scc_result;

typedef struct adjacency
{
	uint32_t* head; // n + 1
	uint32_t* adj;
} adjacency;

static adjacency adjacency_of(builder* b, size_t n, const pair_u32* edges, size_t edge_count)
{
	adjacency a = {SCRATCH(b, n + 1, uint32_t), NULL};
	if (a.head == NULL)
	{
		return a;
	}
	memset(a.head, 0, (n + 1) * sizeof *a.head);
	for (size_t i = 0; i < edge_count; ++i)
	{
		if (edges[i].u < n && edges[i].v < n && edges[i].u != edges[i].v)
		{
			++a.head[edges[i].u + 1];
		}
	}
	for (size_t i = 1; i <= n; ++i)
	{
		a.head[i] += a.head[i - 1];
	}
	a.adj = SCRATCH(b, a.head[n], uint32_t);
	uint32_t* cur = SCRATCH(b, n + 1, uint32_t);
	if (a.adj == NULL || cur == NULL)
	{
		a.head = NULL;
		return a;
	}
	memcpy(cur, a.head, (n + 1) * sizeof *cur);
	for (size_t i = 0; i < edge_count; ++i)
	{
		if (edges[i].u < n && edges[i].v < n && edges[i].u != edges[i].v)
		{
			a.adj[cur[edges[i].u]++] = edges[i].v;
		}
	}
	return a;
}

typedef struct frame
{
	uint32_t u;
	uint32_t ei;
} frame;

// Iterative, so a workspace of tens of thousands of files cannot overflow the stack
static scc_result tarjan(builder* b, size_t n, const pair_u32* edges, size_t edge_count)
{
	scc_result r = {SCRATCH(b, n, int32_t), SCRATCH(b, n, uint32_t), 0, 0, 0};
	if (r.comp_id == NULL || r.comp_size == NULL)
	{
		r.comp_id = NULL;
		return r;
	}
	for (size_t i = 0; i < n; ++i)
	{
		r.comp_id[i] = -1;
	}
	if (n == 0 || edge_count == 0)
	{
		return r;
	}
	const adjacency a = adjacency_of(b, n, edges, edge_count);
	int32_t* disc = SCRATCH(b, n, int32_t);
	int32_t* low = SCRATCH(b, n, int32_t);
	uint8_t* on_stack = SCRATCH(b, n, uint8_t);
	uint32_t* stack = SCRATCH(b, n, uint32_t);
	frame* calls = SCRATCH(b, n, frame);
	if (a.head == NULL || disc == NULL || low == NULL || on_stack == NULL || stack == NULL || calls == NULL)
	{
		return r;
	}
	for (size_t i = 0; i < n; ++i)
	{
		disc[i] = -1;
		on_stack[i] = 0;
	}
	size_t sp = 0;
	size_t cp = 0;
	int32_t timer = 0;
	for (uint32_t root = 0; root < (uint32_t)n; ++root)
	{
		if (disc[root] != -1 || a.head[root] == a.head[root + 1])
		{
			continue;
		}
		disc[root] = low[root] = timer++;
		stack[sp++] = root;
		on_stack[root] = 1;
		calls[cp++] = (frame){root, a.head[root]};
		while (cp > 0)
		{
			frame* fr = &calls[cp - 1];
			if (fr->ei < a.head[fr->u + 1])
			{
				const uint32_t v = a.adj[fr->ei++];
				if (disc[v] == -1)
				{
					disc[v] = low[v] = timer++;
					stack[sp++] = v;
					on_stack[v] = 1;
					calls[cp++] = (frame){v, a.head[v]};
				}
				else if (on_stack[v] && disc[v] < low[fr->u])
				{
					low[fr->u] = disc[v];
				}
				continue;
			}
			const uint32_t u = fr->u;
			--cp;
			if (cp > 0 && low[u] < low[calls[cp - 1].u])
			{
				low[calls[cp - 1].u] = low[u];
			}
			if (low[u] != disc[u])
			{
				continue;
			}
			const int32_t cid = (int32_t)r.comp_count;
			uint32_t size = 0;
			for (;;)
			{
				const uint32_t w = stack[--sp];
				on_stack[w] = 0;
				r.comp_id[w] = cid;
				++size;
				if (w == u)
				{
					break;
				}
			}
			r.comp_size[r.comp_count++] = size;
			if (size >= 2)
			{
				++r.cycle_count;
				r.cyclic_nodes += size;
			}
		}
	}
	return r;
}

static void mark_graph_cycles(builder* b, rt_explore_graph_id g)
{
	const size_t n = b->graph_nodes[g].len;
	const size_t e = b->graph_edges[g].len;
	if (n < 2 || e == 0)
	{
		return;
	}
	rt_explore_dep_node* nodes = b->graph_nodes[g].p;
	rt_explore_edge* edges = b->graph_edges[g].p;
	const dd_arena_mark mark = dd_arena_save(b->arena);
	pair_u32* pairs = SCRATCH(b, e, pair_u32);
	if (pairs != NULL)
	{
		for (size_t i = 0; i < e; ++i)
		{
			pairs[i] = (pair_u32){edges[i].from, edges[i].to};
		}
		const scc_result scc = tarjan(b, n, pairs, e);
		if (scc.comp_id != NULL)
		{
			for (size_t i = 0; i < n; ++i)
			{
				const int32_t c = scc.comp_id[i];
				if (c >= 0 && scc.comp_size[c] >= 2)
				{
					nodes[i].in_cycle = true;
				}
			}
			for (size_t i = 0; i < e; ++i)
			{
				if (edges[i].from < n && edges[i].to < n)
				{
					const int32_t cu = scc.comp_id[edges[i].from];
					const int32_t cv = scc.comp_id[edges[i].to];
					edges[i].in_cycle = cu >= 0 && cu == cv && scc.comp_size[cu] >= 2;
				}
			}
		}
	}
	dd_arena_restore(b->arena, mark);
}

// About 1 for clean, balanced, acyclic layering; past 1.5 to 2 for a tangle. Exact over up to 1,200 connected files, a
// uniform stride sample above that
static double lakos_nccd(builder* b, size_t n, const pair_u32* edges, size_t edge_count, const uint32_t* in_deg,
                         const uint32_t* out_deg)
{
	const dd_arena_mark mark = dd_arena_save(b->arena);
	double result = 1.0;
	uint32_t* active = SCRATCH(b, n, uint32_t);
	size_t active_count = 0;
	if (active != NULL)
	{
		for (uint32_t i = 0; i < (uint32_t)n; ++i)
		{
			if (in_deg[i] + out_deg[i] > 0)
			{
				active[active_count++] = i;
			}
		}
	}
	const adjacency a = active_count >= 2 ? adjacency_of(b, n, edges, edge_count) : (adjacency){NULL, NULL};
	uint32_t* stamp = a.head != NULL ? SCRATCH(b, n, uint32_t) : NULL;
	uint32_t* queue = a.head != NULL ? SCRATCH(b, NCCD_REACH_MAX, uint32_t) : NULL;
	if (stamp != NULL && queue != NULL)
	{
		memset(stamp, 0, n * sizeof *stamp);
		const size_t root_count = active_count <= NCCD_EXACT_MAX ? active_count : NCCD_SAMPLE;
		uint32_t cur_stamp = 0;
		uint64_t total = 0;
		for (size_t k = 0; k < root_count; ++k)
		{
			const uint32_t r = active_count <= NCCD_EXACT_MAX ? active[k] : active[(k * active_count) / NCCD_SAMPLE];
			++cur_stamp;
			size_t qlen = 0;
			queue[qlen++] = r;
			stamp[r] = cur_stamp;
			size_t qi = 0;
			while (qi < qlen && qlen < NCCD_REACH_MAX)
			{
				const uint32_t u = queue[qi++];
				for (uint32_t ei = a.head[u]; ei < a.head[u + 1]; ++ei)
				{
					const uint32_t v = a.adj[ei];
					if (stamp[v] != cur_stamp)
					{
						stamp[v] = cur_stamp;
						queue[qlen++] = v;
						if (qlen >= NCCD_REACH_MAX)
						{
							break;
						}
					}
				}
			}
			total += qlen;
		}
		const double avg = (double)total / (double)root_count;
		const double nn = (double)active_count;
		const double ccd_bt = ((nn + 1.0) * log2(nn + 1.0) - nn) / nn;
		if (ccd_bt > 0.1)
		{
			result = avg / ccd_bt > 0.1 ? avg / ccd_bt : 0.1;
		}
	}
	dd_arena_restore(b->arena, mark);
	return result;
}

// ---- The file table -----------------------------------------------------------------------------------------------------

static void populate_file_table(builder* b)
{
	const rt_explore_request* req = b->req;
	const size_t n = req->file_count;
	b->norm = SCRATCH(b, n, dd_string);
	b->repo_norm = SCRATCH(b, req->repo_count, dd_string);
	if (b->norm == NULL || b->repo_norm == NULL)
	{
		return;
	}
	imap reviews;
	imap reviewed;
	imap_init(b, &reviews, req->review_count);
	imap_init(b, &reviewed, req->reviewed_paths.len);
	imap_init(b, &b->by_path, n);
	for (size_t i = 0; i < req->review_count; ++i)
	{
		(void)imap_put_unique(&reviews, norm_path(b, req->reviews[i].path), (uint32_t)i);
	}
	for (size_t i = 0; i < req->reviewed_paths.len; ++i)
	{
		(void)imap_put_unique(&reviewed, norm_path(b, req->reviewed_paths.p[i]), (uint32_t)i);
	}
	for (size_t ri = 0; ri < req->repo_count; ++ri)
	{
		const rt_explore_repo_snap* r = &req->repos[ri];
		rt_explore_repo* rr = VEC_PUSH(b, &b->repos, rt_explore_repo);
		rr->path = pool_add(b, r->path);
		rr->name = pool_add(b, r->name);
		if (r->git)
		{
			++b->head.repos_total;
			if (r->history != NULL)
			{
				++b->head.repos_with_history;
			}
		}
		dd_string p = norm_path(b, r->path);
		if (p.len != 0 && p.p[p.len - 1] != '/')
		{
			p = join2(b, p, dd_string_cstr("/"));
		}
		b->repo_norm[ri] = p;
	}

	b->head.max_file_bytes = 1;
	for (size_t i = 0; i < n; ++i)
	{
		const rt_explore_file_snap* sf = &req->files[i];
		const uint32_t fid = (uint32_t)i;
		const dd_string full = norm_path(b, sf->path);
		b->norm[i] = full;
		rt_explore_file* fr = VEC_PUSH(b, &b->files, rt_explore_file);
		if (b->failed)
		{
			return;
		}
		fr->path = pool_add(b, sf->path);
		fr->rel_path = pool_add(b, sf->rel_path);
		fr->name = pool_add(b, sf->name);
		fr->cat = (uint8_t)rt_code_category_of(sf->name);
		++b->head.category_counts[fr->cat];
		fr->bytes = sf->bytes;
		const int32_t day = sf->modified != 0 ? rt_code_ticks_to_day((uint64_t)sf->modified) : 0;
		fr->modified_day = day > 0 ? (uint32_t)day : 0;
		fr->repo_index = -1;
		fr->health_score = 10.0f;
		uint32_t rv = 0;
		if (imap_find(&reviews, full, &rv))
		{
			const rt_explore_review_snap* rc = &req->reviews[rv];
			const int32_t delta = rc->complexity_delta;
			fr->in_review = true;
			fr->review_added = rc->added;
			fr->review_removed = rc->removed;
			fr->complexity_delta = (int16_t)(delta < -32000 ? -32000 : delta > 32000 ? 32000 : delta);
			fr->findings = rc->findings;
			fr->worst_finding = rc->worst;
		}
		uint32_t unused = 0;
		fr->is_reviewed = imap_find(&reviewed, full, &unused);
		fr->is_test = is_test_filename(sf->name, sf->rel_path);
		fr->is_generated = rt_code_is_generated_or_vendored(sf->rel_path);

		size_t best_len = 0;
		for (size_t ri = 0; ri < req->repo_count; ++ri)
		{
			const dd_string prefix = b->repo_norm[ri];
			if (full.len > prefix.len && prefix.len > best_len && ieq(sub(full, 0, prefix.len), prefix))
			{
				best_len = prefix.len;
				fr->repo_index = (int16_t)ri;
			}
		}

		uint32_t idx_file = 0;
		if (req->index != NULL && rt_index_find_file_in(req->index, sf->path, &idx_file))
		{
			const rt_symbol_view syms = rt_index_in_file_in(req->index, idx_file);
			fr->symbols = (uint32_t)syms.len;
			for (size_t k = 0; k < syms.len; ++k)
			{
				const rt_symbol* s = &syms.p[k];
				if (s->complexity > fr->max_complexity)
				{
					fr->max_complexity = s->complexity;
					fr->worst_fn_name = pool_add(b, rt_index_name_in(req->index, s->name));
					fr = &FILES(b)[fid];
					fr->worst_fn_line = s->line + 1;
				}
				fr->total_complexity += s->complexity;
				if (s->max_nesting > fr->max_nesting)
				{
					fr->max_nesting = s->max_nesting;
				}
			}
			b->head.total_symbols += fr->symbols;
		}
		if (fr->bytes > b->head.max_file_bytes)
		{
			b->head.max_file_bytes = fr->bytes;
		}
		(void)imap_put_unique(&b->by_path, full, fid);
		if (rt_code_is_code_category((rt_code_category)fr->cat))
		{
			b->has_code = true;
		}
	}
}

// ---- Git and the timeline -----------------------------------------------------------------------------------------------

typedef struct temporal_link
{
	uint32_t a;
	uint32_t b;
	float strength;
} temporal_link;

typedef struct u64_set
{
	uint64_t* slots; // zero: empty; a key is stored plus one
	size_t mask;
} u64_set;

static void u64_set_init(builder* b, u64_set* s, size_t expected)
{
	size_t cap = 64;
	while (cap < expected * 2 + 16)
	{
		cap *= 2;
	}
	s->slots = SCRATCH(b, cap, uint64_t);
	s->mask = cap - 1;
	if (s->slots != NULL)
	{
		memset(s->slots, 0, cap * sizeof *s->slots);
	}
}

// True when key was not yet in the set
static bool u64_set_insert(u64_set* s, uint64_t key)
{
	if (s->slots == NULL)
	{
		return false;
	}
	const uint64_t k = key + 1;
	uint64_t h = key * 0x9E3779B97F4A7C15ULL;
	size_t at = (size_t)(h >> 20) & s->mask;
	while (s->slots[at] != 0)
	{
		if (s->slots[at] == k)
		{
			return false;
		}
		at = (at + 1) & s->mask;
	}
	s->slots[at] = k;
	return true;
}

typedef struct timeline
{
	uint32_t* day_slots; // open addressing: day + 1 in the high half
	size_t day_mask;
	u64_set day_file;   // day index << 32 | file id
	vec day_file_pairs; // pair_u32 {day index, file id}, in the order touched
	vec commit_days;    // uint32 day index per commit record
	vec file_day_pairs; // pair_u32 {file id, day}
	vec temporal;       // temporal_link
} timeline;

static uint32_t ensure_day(builder* b, timeline* t, uint32_t day)
{
	size_t at = (size_t)(day * 2654435761u) & t->day_mask;
	while (t->day_slots != NULL && t->day_slots[at * 2] != 0)
	{
		if (t->day_slots[at * 2] == day)
		{
			return t->day_slots[at * 2 + 1];
		}
		at = (at + 1) & t->day_mask;
	}
	const uint32_t index = b->days.len;
	rt_explore_day* d = VEC_PUSH(b, &b->days, rt_explore_day);
	d->day = day;
	if (t->day_slots != NULL)
	{
		t->day_slots[at * 2] = day;
		t->day_slots[at * 2 + 1] = index;
	}
	return index;
}

static void touch_day(builder* b, timeline* t, uint32_t di, uint32_t fid, uint32_t day)
{
	// A day the arena refused has an id past the days, and the build has failed
	if (di >= b->days.len || !u64_set_insert(&t->day_file, ((uint64_t)di << 32) | fid))
	{
		return;
	}
	pair_u32* p = VEC_PUSH(b, &t->day_file_pairs, pair_u32);
	p->u = di;
	p->v = fid;
	rt_explore_day* d = &VEC_AT(b->days, rt_explore_day, di);
	++d->file_count;
	++d->category_touches[FILES(b)[fid].cat];
	pair_u32* q = VEC_PUSH(b, &t->file_day_pairs, pair_u32);
	q->u = fid;
	q->v = day;
}

static void overlay_git_and_timeline(builder* b, timeline* t)
{
	const rt_explore_request* req = b->req;
	const dd_block* hb = req->histories;
	size_t touches_total = 0;
	size_t commits_total = 0;
	for (size_t ri = 0; ri < req->repo_count; ++ri)
	{
		if (req->repos[ri].history != NULL && hb != NULL)
		{
			size_t nc = 0;
			size_t nt = 0;
			(void)rt_git_commits(hb, req->repos[ri].history, &nc);
			(void)rt_git_touches(hb, req->repos[ri].history, &nt);
			commits_total += nc;
			touches_total += nt;
		}
	}
	size_t day_cap = 64;
	while (day_cap < (commits_total + req->file_count) * 2 + 16)
	{
		day_cap *= 2;
	}
	t->day_slots = SCRATCH(b, day_cap * 2, uint32_t);
	t->day_mask = day_cap - 1;
	if (t->day_slots != NULL)
	{
		memset(t->day_slots, 0, day_cap * 2 * sizeof *t->day_slots);
	}
	u64_set_init(b, &t->day_file, touches_total + req->file_count);

	for (size_t ri = 0; ri < req->repo_count; ++ri)
	{
		const rt_explore_repo_snap* r = &req->repos[ri];
		const dd_string prefix = b->repo_norm[ri];
		if (r->status_known)
		{
			for (size_t k = 0; k < r->status_count; ++k)
			{
				const rt_explore_status_snap* f = &r->status[k];
				++b->head.uncommitted_files;
				b->head.uncommitted_added += f->added > 0 ? f->added : 0;
				b->head.uncommitted_removed += f->removed > 0 ? f->removed : 0;
				uint32_t fid = 0;
				if (file_lookup(b, join2(b, prefix, f->path), b->arena, &fid))
				{
					rt_explore_file* fr = &FILES(b)[fid];
					fr->git_code = (uint8_t)f->code;
					fr->git_added = f->added > 0 ? f->added : 0;
					fr->git_removed = f->removed > 0 ? f->removed : 0;
					*VEC_PUSH(b, &b->uncommitted, uint32_t) = fid;
				}
			}
		}
		if (r->history == NULL || hb == NULL)
		{
			continue;
		}
		const rt_git_repo_info* h = r->history;
		size_t commit_count = 0;
		size_t touch_count = 0;
		size_t churn_count = 0;
		size_t couple_count = 0;
		size_t burst_count = 0;
		const rt_git_commit* commits = rt_git_commits(hb, h, &commit_count);
		const rt_git_touch* touches = rt_git_touches(hb, h, &touch_count);
		const rt_git_churn* churn = dd_block_array(hb, h->churn, sizeof(rt_git_churn), _Alignof(rt_git_churn),
		                                           &churn_count);
		const rt_git_couple* couples = rt_git_couples(hb, h, &couple_count);
		const rt_git_burst* bursts = rt_git_bursts(hb, h, &burst_count);
		size_t sum_count = 0;
		const uint32_t* sums = dd_block_array(hb, h->sums, sizeof(uint32_t), _Alignof(uint32_t), &sum_count);
		b->head.total_commits += (uint32_t)commit_count;

		const size_t path_count = h->paths.count;
		int32_t* path_to_fid = SCRATCH(b, path_count, int32_t);
		if (path_to_fid == NULL)
		{
			continue;
		}
		for (size_t pid = 0; pid < path_count; ++pid)
		{
			path_to_fid[pid] = -1;
			const dd_arena_mark inner = dd_arena_save(b->arena);
			uint32_t fid = 0;
			const bool found = file_lookup(b, join2(b, prefix, rt_git_path_at(hb, h, (uint32_t)pid)), b->arena, &fid);
			dd_arena_restore(b->arena, inner);
			if (!found)
			{
				continue;
			}
			path_to_fid[pid] = (int32_t)fid;
			rt_explore_file* fr = &FILES(b)[fid];
			if (pid < churn_count)
			{
				fr->commits += churn[pid].commits;
				fr->recent_commits_90d += churn[pid].recent_commits_90d;
				fr->churn_lines += churn[pid].added + churn[pid].removed;
				if (churn[pid].last_day > fr->last_commit_day)
				{
					fr->last_commit_day = churn[pid].last_day;
				}
				if (fr->churn_lines > b->head.max_file_churn)
				{
					b->head.max_file_churn = fr->churn_lines;
				}
			}
			if (pid < sum_count)
			{
				fr->sum_of_coupling += sums[pid];
			}
		}
		for (size_t k = 0; k < couple_count; ++k)
		{
			const rt_git_couple* tc = &couples[k];
			if (tc->path_a >= path_count || tc->path_b >= path_count || path_to_fid[tc->path_a] < 0 ||
			    path_to_fid[tc->path_b] < 0)
			{
				continue;
			}
			const uint32_t fa = (uint32_t)path_to_fid[tc->path_a];
			const uint32_t fb = (uint32_t)path_to_fid[tc->path_b];
			temporal_link* l = VEC_PUSH(b, &t->temporal, temporal_link);
			l->a = fa;
			l->b = fb;
			l->strength = tc->strength;
			rt_explore_couple* c = VEC_PUSH(b, &b->couples, rt_explore_couple);
			c->file_a = fa;
			c->file_b = fb;
			c->shared_commits = tc->shared_commits;
			c->strength = tc->strength;
			c->cross_folder = !ieq(folder_of(file_rel(b, fa)), folder_of(file_rel(b, fb)));
		}
		const dd_ref repo_name = pool_add(b, r->name);
		for (size_t k = 0; k < commit_count; ++k)
		{
			const rt_git_commit* c = &commits[k];
			if (c->day == 0)
			{
				continue;
			}
			const uint32_t di = ensure_day(b, t, c->day);
			// A day the arena refused has an id past the days, and the build has failed
			if (di >= b->days.len)
			{
				continue;
			}
			rt_explore_day* td = &VEC_AT(b->days, rt_explore_day, di);
			td->from_git = true;
			++td->commits;
			td->added += c->total_added;
			td->removed += c->total_removed;
			const uint32_t ci = b->commits.len;
			rt_explore_commit* ref = VEC_PUSH(b, &b->commits, rt_explore_commit);
			ref->repo_index = (int16_t)ri;
			ref->repo_name = repo_name;
			ref->added = c->total_added;
			ref->removed = c->total_removed;
			ref->files_touched = c->touch_count;
			const dd_ref hash = pool_add(b, dd_block_string(hb, c->hash));
			const dd_ref author = pool_add(b, dd_block_string(hb, c->author));
			const dd_ref subject = pool_add(b, dd_block_string(hb, c->subject));
			if (ci < b->commits.len)
			{
				ref = &VEC_AT(b->commits, rt_explore_commit, ci);
				ref->hash = hash;
				ref->author = author;
				ref->subject = subject;
			}
			*VEC_PUSH(b, &t->commit_days, uint32_t) = di;
			for (uint32_t ti = 0; ti < c->touch_count; ++ti)
			{
				if ((size_t)c->first_touch + ti >= touch_count)
				{
					break;
				}
				const uint32_t pid = touches[c->first_touch + ti].path;
				if (pid < path_count && path_to_fid[pid] >= 0)
				{
					touch_day(b, t, di, (uint32_t)path_to_fid[pid], c->day);
				}
			}
		}
		for (size_t k = 0; k < burst_count; ++k)
		{
			const rt_git_burst* gb = &bursts[k];
			const dd_string label = dd_block_string(hb, gb->label);
			const dd_ref lr = pool_add(b, req->repo_count > 1 ? join2(b, join2(b, r->name, dd_string_cstr(": ")), label)
			                                                  : label);
			const dd_ref oldest = pool_add(b, dd_block_string(hb, gb->oldest_hash));
			const dd_ref newest = pool_add(b, dd_block_string(hb, gb->newest_hash));
			rt_explore_burst* out = VEC_PUSH(b, &b->bursts, rt_explore_burst);
			out->first_day = gb->first_day;
			out->last_day = gb->last_day;
			out->commits = gb->commits;
			out->files_touched = gb->files_touched;
			out->added = gb->added;
			out->removed = gb->removed;
			out->label = lr;
			out->repo_name = repo_name;
			out->repo_index = (int16_t)ri;
			out->oldest_hash = oldest;
			out->newest_hash = newest;
		}
	}

	if (b->days.len == 0)
	{
		for (uint32_t fid = 0; fid < b->files.len; ++fid)
		{
			const uint32_t day = FILES(b)[fid].modified_day;
			if (day != 0)
			{
				touch_day(b, t, ensure_day(b, t, day), fid, day);
			}
		}
	}
}

typedef struct day_order
{
	uint32_t day;
	uint32_t index;
} day_order;

static int32_t day_desc(const void* a, const void* c)
{
	const day_order* x = a;
	const day_order* y = c;
	if (x->day != y->day)
	{
		return x->day > y->day ? -1 : 1;
	}
	return x->index < y->index ? -1 : x->index > y->index ? 1 : 0;
}

static int32_t burst_desc(const void* a, const void* c)
{
	const rt_explore_burst* x = a;
	const rt_explore_burst* y = c;
	return x->last_day > y->last_day ? -1 : x->last_day < y->last_day ? 1 : 0;
}

static int32_t u32_desc(const void* a, const void* c)
{
	const uint32_t x = *(const uint32_t*)a;
	const uint32_t y = *(const uint32_t*)c;
	return x > y ? -1 : x < y ? 1 : 0;
}

// Days newest first, each with its files and commits in the order they came; each file's days newest first, distinct
static void finish_timeline(builder* b, timeline* t)
{
	const uint32_t n = b->days.len;
	day_order* order = SCRATCH(b, n, day_order);
	uint32_t* new_of = SCRATCH(b, n, uint32_t);
	rt_explore_day* sorted = SCRATCH(b, n, rt_explore_day);
	if (order == NULL || new_of == NULL || sorted == NULL)
	{
		return;
	}
	rt_explore_day* days = b->days.p;
	for (uint32_t i = 0; i < n; ++i)
	{
		order[i] = (day_order){days[i].day, i};
	}
	rt_sort(order, n, sizeof *order, day_desc);
	for (uint32_t i = 0; i < n; ++i)
	{
		new_of[order[i].index] = i;
		sorted[i] = days[order[i].index];
		sorted[i].file_count = 0;
		sorted[i].commit_count = 0;
	}
	// The files: counted, placed, then filled in the order touched
	const pair_u32* dfp = t->day_file_pairs.p;
	for (uint32_t k = 0; k < t->day_file_pairs.len; ++k)
	{
		++sorted[new_of[dfp[k].u]].file_count;
	}
	const uint32_t* cd = t->commit_days.p;
	for (uint32_t k = 0; k < t->commit_days.len; ++k)
	{
		++sorted[new_of[cd[k]]].commit_count;
	}
	uint32_t file_at = 0;
	uint32_t commit_at = 0;
	for (uint32_t i = 0; i < n; ++i)
	{
		sorted[i].first_file = file_at;
		sorted[i].first_commit = commit_at;
		file_at += sorted[i].file_count;
		commit_at += sorted[i].commit_count;
	}
	uint32_t* fill = SCRATCH(b, n, uint32_t);
	uint32_t* files_out = SCRATCH(b, file_at, uint32_t);
	rt_explore_commit* commits_out = SCRATCH(b, commit_at, rt_explore_commit);
	if (fill == NULL || files_out == NULL || commits_out == NULL)
	{
		return;
	}
	memset(fill, 0, n * sizeof *fill);
	for (uint32_t k = 0; k < t->day_file_pairs.len; ++k)
	{
		const uint32_t d = new_of[dfp[k].u];
		files_out[sorted[d].first_file + fill[d]++] = dfp[k].v;
	}
	memset(fill, 0, n * sizeof *fill);
	const rt_explore_commit* commits = b->commits.p;
	for (uint32_t k = 0; k < t->commit_days.len; ++k)
	{
		const uint32_t d = new_of[cd[k]];
		commits_out[sorted[d].first_commit + fill[d]++] = commits[k];
	}
	if (n != 0) memcpy(days, sorted, (size_t)n * sizeof *days);
	b->day_files.p = files_out;
	b->day_files.len = b->day_files.cap = file_at;
	b->commits.p = commits_out;
	b->commits.len = b->commits.cap = commit_at;

	rt_sort(b->bursts.p, b->bursts.len, sizeof(rt_explore_burst), burst_desc);
	b->head.max_day_churn = 1;
	for (uint32_t i = 0; i < n; ++i)
	{
		const int64_t score = days[i].from_git ? days[i].added + days[i].removed + (int64_t)days[i].commits * 15
		                                       : (int64_t)days[i].file_count;
		if (score > b->head.max_day_churn)
		{
			b->head.max_day_churn = score;
		}
	}

	// Each file's days
	const uint32_t nf = b->files.len;
	rt_explore_file* files = FILES(b);
	const pair_u32* fdp = t->file_day_pairs.p;
	for (uint32_t k = 0; k < t->file_day_pairs.len; ++k)
	{
		++files[fdp[k].u].day_count;
	}
	uint32_t at = 0;
	for (uint32_t f = 0; f < nf; ++f)
	{
		files[f].first_day = at;
		at += files[f].day_count;
		files[f].day_count = 0;
	}
	uint32_t* fd = SCRATCH(b, at, uint32_t);
	if (fd == NULL)
	{
		return;
	}
	for (uint32_t k = 0; k < t->file_day_pairs.len; ++k)
	{
		rt_explore_file* f = &files[fdp[k].u];
		fd[f->first_day + f->day_count++] = fdp[k].v;
	}
	uint32_t write = 0;
	for (uint32_t f = 0; f < nf; ++f)
	{
		uint32_t* list = fd + files[f].first_day;
		rt_sort(list, files[f].day_count, sizeof *list, u32_desc);
		const uint32_t first = write;
		for (uint32_t k = 0; k < files[f].day_count; ++k)
		{
			if (write == first || fd[write - 1] != list[k])
			{
				fd[write++] = list[k];
			}
		}
		files[f].first_day = first;
		files[f].day_count = write - first;
	}
	b->file_days.p = fd;
	b->file_days.len = b->file_days.cap = write;
}

// ---- The repositories graph ---------------------------------------------------------------------------------------------

typedef struct edge_list
{
	builder* b;
	vec* edges;
} edge_list;

static void add_edge(builder* b, vec* edges, uint32_t from, uint32_t to)
{
	rt_explore_edge* e = VEC_PUSH(b, edges, rt_explore_edge);
	e->from = from;
	e->to = to;
}

static void add_if_repo(builder* b, const imap* by_name, size_t i, dd_string name)
{
	const rt_explore_request* req = b->req;
	uint32_t j = 0;
	if (imap_find(by_name, name, &j) && j != i)
	{
		add_edge(b, &b->graph_edges[RT_GRAPH_REPOS], (uint32_t)i, j);
		return;
	}
	// A grouped repository, "apps/libdesktop", matches its leaf name
	for (size_t k = 0; k < req->repo_count; ++k)
	{
		if (k != i && ieq(leaf_of(req->repos[k].name), name))
		{
			add_edge(b, &b->graph_edges[RT_GRAPH_REPOS], (uint32_t)i, (uint32_t)k);
			return;
		}
	}
}

static int32_t edge_compare(const void* a, const void* c)
{
	const rt_explore_edge* x = a;
	const rt_explore_edge* y = c;
	if (x->from != y->from)
	{
		return x->from < y->from ? -1 : 1;
	}
	return x->to < y->to ? -1 : x->to > y->to ? 1 : 0;
}

static void sort_unique_edges(vec* edges)
{
	rt_explore_edge* e = edges->p;
	rt_sort(e, edges->len, sizeof *e, edge_compare);
	uint32_t w = 0;
	for (uint32_t i = 0; i < edges->len; ++i)
	{
		if (w == 0 || e[w - 1].from != e[i].from || e[w - 1].to != e[i].to)
		{
			e[w++] = e[i];
		}
	}
	edges->len = w;
}

static void degrees_and_layers(rt_explore_dep_node* nodes, size_t node_count, const rt_explore_edge* edges,
                               size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		// An end past the nodes is the id of a node the arena refused, so the build has failed
		if (edges[i].from < node_count && edges[i].to < node_count)
		{
			++nodes[edges[i].from].out_degree;
			++nodes[edges[i].to].in_degree;
		}
	}
	for (size_t i = 0; i < node_count; ++i)
	{
		rt_explore_dep_node* n = &nodes[i];
		n->layer = (uint8_t)(n->in_degree > n->out_degree ? 0u : (n->out_degree > 0 ? 2u : 1u));
	}
}

static dd_string next_line(dd_string text, size_t* pos)
{
	size_t end = find_byte(text, '\n', *pos);
	if (end == SIZE_MAX)
	{
		end = text.len;
	}
	const dd_string ln = sub(text, *pos, end - *pos);
	*pos = end + 1;
	size_t s = 0;
	while (s < ln.len && (ln.p[s] == ' ' || ln.p[s] == '\t'))
	{
		++s;
	}
	return sub(ln, s, ln.len);
}

static dd_string toml_key(dd_string ln)
{
	const size_t eq = find_byte(ln, '=', 0);
	return eq == SIZE_MAX ? dd_string_make(NULL, 0) : trim_blanks(sub(ln, 0, eq));
}

static void repo_manifest_edges(builder* b, const imap* by_name, size_t i)
{
	const rt_explore_repo_snap* r = &b->req->repos[i];
	const dd_string manifest = join2(b, r->path, dd_string_cstr("/cmake/dd-dependencies.json"));
	const dd_string text = rt_cmake_read_text(manifest, SMALL_FILE_MAX, b->arena);
	if (text.len != 0)
	{
		const txt_json* doc = NULL;
		dd_error error = {0};
		if (rt_json_parse(text, b->arena, &doc, &error) == DD_OK && doc != NULL)
		{
			const txt_json_node root = txt_json_root(doc);
			if (txt_json_kind_of(doc, root) == TXT_JSON_OBJECT)
			{
				const txt_json_node deps = txt_json_find(doc, root, dd_string_cstr("dependencies"));
				const txt_json_kind kind = deps != TXT_JSON_NONE ? txt_json_kind_of(doc, deps) : TXT_JSON_NULL;
				if (kind == TXT_JSON_OBJECT)
				{
					for (size_t k = 0; k < txt_json_member_count(doc, deps); ++k)
					{
						add_if_repo(b, by_name, i, txt_json_member_key(doc, deps, k));
						const txt_json_node val = txt_json_member_value(doc, deps, k);
						if (txt_json_kind_of(doc, val) == TXT_JSON_OBJECT)
						{
							const txt_json_node nm = txt_json_find(doc, val, dd_string_cstr("name"));
							if (nm != TXT_JSON_NONE && txt_json_kind_of(doc, nm) == TXT_JSON_STRING &&
							    txt_json_string(doc, nm).len != 0)
							{
								add_if_repo(b, by_name, i, txt_json_string(doc, nm));
							}
						}
					}
				}
				else if (kind == TXT_JSON_ARRAY)
				{
					for (size_t k = 0; k < txt_json_element_count(doc, deps); ++k)
					{
						const txt_json_node el = txt_json_element(doc, deps, k);
						if (txt_json_kind_of(doc, el) != TXT_JSON_OBJECT)
						{
							continue;
						}
						const txt_json_node nm = txt_json_find(doc, el, dd_string_cstr("name"));
						if (nm != TXT_JSON_NONE && txt_json_kind_of(doc, nm) == TXT_JSON_STRING &&
						    txt_json_string(doc, nm).len != 0)
						{
							add_if_repo(b, by_name, i, txt_json_string(doc, nm));
						}
					}
				}
			}
			rt_json_free(doc);
		}
	}

	const dd_string cargo = rt_cmake_read_text(join2(b, r->path, dd_string_cstr("/Cargo.toml")), SMALL_FILE_MAX,
	                                           b->arena);
	if (cargo.len == 0)
	{
		return;
	}
	if (i < b->graph_nodes[RT_GRAPH_REPOS].len)
	{
		VEC_AT(b->graph_nodes[RT_GRAPH_REPOS], rt_explore_dep_node, i).cat = (uint8_t)RT_CODE_RUST;
	}
	bool in_deps = false;
	size_t pos = 0;
	while (pos < cargo.len)
	{
		const dd_string ln = next_line(cargo, &pos);
		if (ln.len == 0 || ln.p[0] == '#')
		{
			continue;
		}
		if (ln.p[0] == '[')
		{
			in_deps = starts(ln, "[dependencies") || starts(ln, "[dev-dependencies") ||
			          starts(ln, "[workspace.dependencies");
			continue;
		}
		if (in_deps)
		{
			const size_t eq = find_byte(ln, '=', 0);
			if (eq != SIZE_MAX)
			{
				add_if_repo(b, by_name, i, toml_key(ln));
			}
		}
	}
}

static void build_repos_graph(builder* b)
{
	const rt_explore_request* req = b->req;
	imap by_name;
	imap_init(b, &by_name, req->repo_count);
	for (size_t i = 0; i < req->repo_count; ++i)
	{
		const rt_explore_repo_snap* r = &req->repos[i];
		const dd_ref label = pool_add(b, r->name);
		const dd_ref subtitle = pool_add(b, r->status_known ? r->branch : dd_string_make(NULL, 0));
		rt_explore_dep_node* n = VEC_PUSH(b, &b->graph_nodes[RT_GRAPH_REPOS], rt_explore_dep_node);
		n->label = label;
		n->subtitle = subtitle;
		n->file_id = -1;
		n->repo_index = (int16_t)i;
		n->cat = (uint8_t)RT_CODE_BUILD;
		n->dirty = r->status_known && r->changes > 0;
		n->health_score = 10.0f;
		n->layer = 1;
		size_t commits = 0;
		if (r->history != NULL && req->histories != NULL)
		{
			(void)rt_git_commits(req->histories, r->history, &commits);
		}
		n->commits = (uint32_t)commits;
		(void)imap_put_unique(&by_name, r->name, (uint32_t)i);
	}
	for (size_t i = 0; i < req->repo_count; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(b->arena);
		const uint32_t edges_before = b->graph_edges[RT_GRAPH_REPOS].cap;
		repo_manifest_edges(b, &by_name, i);
		// The texts are done with, unless the edge list grew over them
		if (b->graph_edges[RT_GRAPH_REPOS].cap == edges_before)
		{
			dd_arena_restore(b->arena, mark);
		}
	}
	vec* edges = &b->graph_edges[RT_GRAPH_REPOS];
	sort_unique_edges(edges);
	degrees_and_layers(b->graph_nodes[RT_GRAPH_REPOS].p, b->graph_nodes[RT_GRAPH_REPOS].len, edges->p, edges->len);
}

// ---- The targets graph --------------------------------------------------------------------------------------------------

typedef struct manifest_ref
{
	uint32_t from;
	dd_string name;
} manifest_ref;

typedef struct target_rank
{
	int64_t score;
	uint32_t index;
} target_rank;

static int32_t rank_desc(const void* a, const void* c)
{
	const target_rank* x = a;
	const target_rank* y = c;
	if (x->score != y->score)
	{
		return x->score > y->score ? -1 : 1;
	}
	return x->index < y->index ? -1 : x->index > y->index ? 1 : 0;
}

static rt_explore_dep_node* push_target(builder* b, vec* nodes, dd_string label, dd_string subtitle, int16_t repo,
                                        rt_code_category cat, uint8_t layer)
{
	const dd_ref l = pool_add(b, label);
	const dd_ref s = pool_add(b, subtitle);
	rt_explore_dep_node* n = VEC_PUSH(b, nodes, rt_explore_dep_node);
	n->label = l;
	n->subtitle = s;
	n->file_id = -1;
	n->repo_index = repo;
	n->cat = (uint8_t)cat;
	n->layer = layer;
	n->health_score = 10.0f;
	return n;
}

static void csproj_refs(builder* b, vec* refs, uint32_t nid, dd_string text)
{
	size_t pos = 0;
	while ((pos = find_text(text, "ProjectReference", pos)) != SIZE_MAX)
	{
		const size_t inc = find_text(text, "Include=\"", pos);
		const size_t end_tag = find_byte(text, '>', pos);
		if (inc != SIZE_MAX && (end_tag == SIZE_MAX || inc < end_tag))
		{
			const size_t q1 = inc + 9;
			const size_t q2 = find_byte(text, '"', q1);
			if (q2 != SIZE_MAX)
			{
				dd_string ref = sub(text, q1, q2 - q1);
				const size_t a = rfind_byte(ref, '/', ref.len);
				const size_t c = rfind_byte(ref, '\\', ref.len);
				const size_t sl = a == SIZE_MAX ? c : c == SIZE_MAX ? a : (a > c ? a : c);
				if (sl != SIZE_MAX)
				{
					ref = sub(ref, sl + 1, ref.len);
				}
				if (ref.len > 7 && iends(ref, ".csproj"))
				{
					ref.len -= 7;
				}
				if (ref.len != 0)
				{
					manifest_ref* m = VEC_PUSH(b, refs, manifest_ref);
					m->from = nid;
					m->name = ref;
				}
			}
		}
		pos += 16;
	}
}

static void cargo_crate(builder* b, vec* nodes, vec* refs, imap* proj, uint32_t fid, dd_string text)
{
	dd_string crate = {NULL, 0};
	bool in_pkg = false;
	bool in_deps = false;
	const uint32_t refs_before = refs->len;
	size_t pos = 0;
	while (pos < text.len)
	{
		const dd_string ln = next_line(text, &pos);
		if (ln.len == 0 || ln.p[0] == '#')
		{
			continue;
		}
		if (ln.p[0] == '[')
		{
			in_pkg = starts(ln, "[package]");
			in_deps = starts(ln, "[dependencies") || starts(ln, "[dev-dependencies");
			continue;
		}
		if (in_pkg && starts(ln, "name"))
		{
			const size_t q1 = find_byte(ln, '"', 0);
			const size_t q2 = q1 == SIZE_MAX ? SIZE_MAX : find_byte(ln, '"', q1 + 1);
			if (q2 != SIZE_MAX)
			{
				crate = sub(ln, q1 + 1, q2 - q1 - 1);
			}
		}
		else if (in_deps)
		{
			const dd_string key = toml_key(ln);
			if (key.len != 0)
			{
				manifest_ref* m = VEC_PUSH(b, refs, manifest_ref);
				m->from = NONE;
				m->name = key;
			}
		}
	}
	if (crate.len == 0)
	{
		refs->len = refs_before;
		return;
	}
	const uint32_t nid = nodes->len;
	rt_explore_dep_node* n = push_target(b, nodes, crate, file_rel(b, fid), FILES(b)[fid].repo_index, RT_CODE_RUST, 1);
	n->file_id = (int32_t)fid;
	(void)imap_put_unique(proj, crate, nid);
	for (uint32_t k = refs_before; k < refs->len; ++k)
	{
		VEC_AT(*refs, manifest_ref, k).from = nid;
	}
}

// Every build target - CMake's, Cargo's crates and .csproj projects - ranked by connectivity, the 42 most central kept
static void build_targets_graph(builder* b)
{
	const rt_explore_request* req = b->req;
	int16_t active_repo = -1;
	uint32_t afid = 0;
	if (req->active_file.len != 0 && file_lookup(b, req->active_file, b->arena, &afid))
	{
		active_repo = FILES(b)[afid].repo_index;
	}
	vec nodes = {NULL, 0, 0};
	vec edges = {NULL, 0, 0};
	vec refs = {NULL, 0, 0};
	imap proj;
	imap_init(b, &proj, b->files.len / 8 + 64);

	for (size_t ri = 0; ri < req->repo_count; ++ri)
	{
		const rt_explore_repo_snap* r = &req->repos[ri];
		if (r->target_count == 0)
		{
			continue;
		}
		uint32_t repo_node = NONE;
		if (req->repo_count > 1)
		{
			repo_node = nodes.len;
			(void)push_target(b, &nodes, r->name, dd_string_cstr("CMake project"), (int16_t)ri, RT_CODE_BUILD, 0);
		}
		for (size_t k = 0; k < r->target_count; ++k)
		{
			const rt_explore_target_snap* t = &r->targets[k];
			const bool exe = dd_string_eq(t->type, dd_string_cstr("EXECUTABLE"));
			const uint32_t tid = nodes.len;
			(void)push_target(b, &nodes, t->name, t->type, (int16_t)ri, exe ? RT_CODE_CPP_SOURCE : RT_CODE_CPP_HEADER,
			                  exe ? 2 : 1);
			if (repo_node != NONE)
			{
				add_edge(b, &edges, tid, repo_node);
			}
		}
	}

	for (uint32_t fid = 0; fid < b->files.len; ++fid)
	{
		const dd_string name = file_name(b, fid);
		const bool is_csproj = name.len > 7 && iends(name, ".csproj");
		const bool is_cargo = ieq_c(name, "Cargo.toml");
		if (!is_csproj && !is_cargo)
		{
			continue;
		}
		const dd_string text = rt_cmake_read_text(b->req->files[fid].path, SMALL_FILE_MAX, b->arena);
		if (text.len == 0)
		{
			continue;
		}
		if (is_csproj)
		{
			const dd_string stem = sub(name, 0, name.len - 7);
			const uint32_t nid = nodes.len;
			rt_explore_dep_node* n = push_target(b, &nodes, stem, file_rel(b, fid), FILES(b)[fid].repo_index,
			                                     RT_CODE_CSHARP, 1);
			n->file_id = (int32_t)fid;
			(void)imap_put_unique(&proj, stem, nid);
			csproj_refs(b, &refs, nid, text);
		}
		else
		{
			cargo_crate(b, &nodes, &refs, &proj, fid, text);
		}
	}
	for (uint32_t k = 0; k < refs.len; ++k)
	{
		const manifest_ref* m = &VEC_AT(refs, manifest_ref, k);
		uint32_t to = 0;
		if (imap_find(&proj, m->name, &to) && to != m->from)
		{
			add_edge(b, &edges, m->from, to);
		}
	}
	if (nodes.len == 0)
	{
		return;
	}
	sort_unique_edges(&edges);
	rt_explore_dep_node* all = nodes.p;
	degrees_and_layers(all, nodes.len, edges.p, edges.len);

	target_rank* order = SCRATCH(b, nodes.len, target_rank);
	int32_t* remap = SCRATCH(b, nodes.len, int32_t);
	if (order == NULL || remap == NULL)
	{
		return;
	}
	size_t keep = nodes.len;
	for (uint32_t i = 0; i < nodes.len; ++i)
	{
		const int64_t boost = active_repo >= 0 && all[i].repo_index == active_repo ? 20 : 0;
		order[i].score = (int64_t)all[i].in_degree * 4 + (int64_t)all[i].out_degree * 2 + boost;
		order[i].index = i;
		remap[i] = -1;
	}
	if (keep > TARGETS_MAX)
	{
		rt_sort(order, keep, sizeof *order, rank_desc);
		keep = TARGETS_MAX;
	}
	for (size_t i = 0; i < keep; ++i)
	{
		remap[order[i].index] = (int32_t)b->graph_nodes[RT_GRAPH_TARGETS].len;
		*VEC_PUSH(b, &b->graph_nodes[RT_GRAPH_TARGETS], rt_explore_dep_node) = all[order[i].index];
	}
	const rt_explore_edge* e = edges.p;
	for (uint32_t i = 0; i < edges.len; ++i)
	{
		if (e[i].from < nodes.len && e[i].to < nodes.len && remap[e[i].from] >= 0 && remap[e[i].to] >= 0)
		{
			add_edge(b, &b->graph_edges[RT_GRAPH_TARGETS], (uint32_t)remap[e[i].from], (uint32_t)remap[e[i].to]);
		}
	}
}

// ---- The includes graph -------------------------------------------------------------------------------------------------

typedef struct ns_list
{
	uint32_t first;
	uint32_t count;
} ns_list;

typedef struct import_lookup
{
	imap by_basename;
	imap by_stem;
	imap by_mod_dir;
	imap by_namespace;
	ns_list* own;        // per file: its C# namespaces in names
	vec names;           // dd_string
	int32_t* rust_crate; // per file: its crate, the nearest folder above it with a Cargo.toml, or -1
} import_lookup;

static void rust_crates(builder* b, int32_t* out)
{
	const uint32_t n = b->files.len;
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		out[fid] = -1;
	}
	uint32_t manifests = 0;
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		manifests += ieq_c(file_name(b, fid), "Cargo.toml") ? 1u : 0u;
	}
	if (manifests == 0)
	{
		return;
	}
	imap roots;
	imap_init(b, &roots, manifests);
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		if (ieq_c(file_name(b, fid), "Cargo.toml"))
		{
			(void)imap_put_unique(&roots, folder_of(file_rel(b, fid)), roots.count);
		}
	}
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		if (FILES(b)[fid].cat != RT_CODE_RUST)
		{
			continue;
		}
		dd_string dir = file_rel(b, fid);
		for (;;)
		{
			dir = folder_of(dir);
			uint32_t id = 0;
			if (imap_find(&roots, dir, &id))
			{
				out[fid] = (int32_t)id;
				break;
			}
			if (dir.len == 0)
			{
				break;
			}
		}
	}
}

static uint32_t imap_count_of(const imap* m, dd_string key)
{
	imap_iter it = imap_begin(m, key);
	uint32_t v = 0;
	uint32_t count = 0;
	while (imap_next(&it, &v))
	{
		++count;
	}
	return count;
}

static void build_import_lookup(builder* b, import_lookup* lk)
{
	const uint32_t n = b->files.len;
	const dd_block* idx = b->req->index;
	lk->rust_crate = SCRATCH(b, n, int32_t);
	lk->own = SCRATCH(b, n, ns_list);
	if (lk->rust_crate == NULL || lk->own == NULL)
	{
		return;
	}
	memset(lk->own, 0, (size_t)n * sizeof *lk->own);
	rust_crates(b, lk->rust_crate);
	imap_init(b, &lk->by_basename, n);
	imap_init(b, &lk->by_stem, n);
	imap_init(b, &lk->by_mod_dir, n / 8 + 16);
	imap_init(b, &lk->by_namespace, b->head.category_counts[RT_CODE_CSHARP] * 8 + 16);

	for (uint32_t fid = 0; fid < n; ++fid)
	{
		const rt_code_category cat = (rt_code_category)FILES(b)[fid].cat;
		if (!rt_code_is_code_category(cat))
		{
			continue;
		}
		const dd_string name = file_name(b, fid);
		(void)imap_add(&lk->by_basename, name, fid);
		const size_t dot = rfind_byte(name, '.', name.len);
		if (dot != SIZE_MAX && dot > 0)
		{
			(void)imap_add(&lk->by_stem, sub(name, 0, dot), fid);
		}
		if (ieq_c(name, "mod.rs") || ieq_c(name, "lib.rs") || ieq_c(name, "__init__.py") || ieq_c(name, "index.ts") ||
		    ieq_c(name, "index.js"))
		{
			const dd_string rel = file_rel(b, fid);
			const size_t s1 = rfind_byte(rel, '/', rel.len);
			if (s1 != SIZE_MAX && s1 > 0)
			{
				const size_t s0 = rfind_byte(rel, '/', s1);
				const dd_string dir = s0 == SIZE_MAX ? sub(rel, 0, s1) : sub(rel, s0 + 1, s1 - s0 - 1);
				if (dir.len != 0 && !ieq_c(dir, "src"))
				{
					(void)imap_add(&lk->by_mod_dir, dir, fid);
				}
			}
		}
		if (cat != RT_CODE_CSHARP || idx == NULL)
		{
			continue;
		}
		uint32_t idx_fid = 0;
		if (!rt_index_find_file_in(idx, b->req->files[fid].path, &idx_fid))
		{
			continue;
		}
		const rt_symbol_view syms = rt_index_in_file_in(idx, idx_fid);
		lk->own[fid].first = lk->names.len;
		for (size_t k = 0; k < syms.len; ++k)
		{
			const rt_symbol* sym = &syms.p[k];
			if (sym->kind != RT_SYM_NAMESPACE)
			{
				continue;
			}
			const dd_string ns_name = rt_index_name_in(idx, sym->name);
			if (ns_name.len == 0)
			{
				continue;
			}
			const dd_string scope = sym->scope != 0 ? rt_index_name_in(idx, sym->scope) : dd_string_make(NULL, 0);
			const dd_string full = scope.len == 0 ? ns_name : join2(b, join2(b, scope, dd_string_cstr(".")), ns_name);
			bool seen = false;
			for (uint32_t j = 0; j < lk->own[fid].count; ++j)
			{
				const dd_string* mine = (const dd_string*)lk->names.p + lk->own[fid].first;
				seen = seen || ieq(mine[j], full);
			}
			if (!seen)
			{
				const uint32_t before = lk->names.len;
				*VEC_PUSH(b, &lk->names, dd_string) = full;
				lk->own[fid].count += lk->names.len - before; // a name the arena refused is not counted
			}
			if (imap_count_of(&lk->by_namespace, full) < NAMESPACE_FILES_MAX)
			{
				(void)imap_add(&lk->by_namespace, full, fid);
			}
		}
	}
}

static bool file_has_namespace(const import_lookup* lk, uint32_t fid, dd_string ns)
{
	const dd_string* list = (const dd_string*)lk->names.p + lk->own[fid].first;
	for (uint32_t j = 0; j < lk->own[fid].count; ++j)
	{
		if (ieq(list[j], ns))
		{
			return true;
		}
	}
	return false;
}

static void push_pair(builder* b, uint32_t u, uint32_t v)
{
	pair_u32* p = VEC_PUSH(b, &b->pairs, pair_u32);
	p->u = u;
	p->v = v;
}

// A C# using names a namespace: the files declaring it, in its own repository first, never one sharing a namespace with
// the file - two at most. True when the using was answered, even by the file's own namespace
static bool resolve_csharp_using(builder* b, const import_lookup* lk, uint32_t src, dd_string raw)
{
	const bool has_own = lk->own[src].count != 0;
	if (has_own && file_has_namespace(lk, src, raw))
	{
		return true;
	}
	if (imap_count_of(&lk->by_namespace, raw) == 0)
	{
		return false;
	}
	const int16_t src_repo = FILES(b)[src].repo_index;
	uint32_t added = 0;
	for (int32_t pass = 0; pass < 2; ++pass)
	{
		const bool same_repo_only = pass == 0;
		imap_iter it = imap_begin(&lk->by_namespace, raw);
		uint32_t cand = 0;
		while (imap_next(&it, &cand))
		{
			if (cand == src || same_repo_only != (FILES(b)[cand].repo_index == src_repo))
			{
				continue;
			}
			if (has_own && lk->own[cand].count != 0)
			{
				bool shared = false;
				const dd_string* list = (const dd_string*)lk->names.p + lk->own[src].first;
				for (uint32_t j = 0; j < lk->own[src].count && !shared; ++j)
				{
					shared = file_has_namespace(lk, cand, list[j]);
				}
				if (shared)
				{
					continue;
				}
			}
			push_pair(b, src, cand);
			if (++added >= 2)
			{
				return true;
			}
		}
		if (added > 0)
		{
			return true;
		}
	}
	return false;
}

// "../x/y" against the folder of src_rel
static dd_string resolve_relative_import(builder* b, dd_string src_rel, dd_string rel_imp)
{
	dd_string parts[64];
	size_t count = 0;
	const size_t last_sl = rfind_byte(src_rel, '/', src_rel.len);
	if (last_sl != SIZE_MAX)
	{
		for (size_t p = 0; p < last_sl;)
		{
			const size_t sl = find_byte(src_rel, '/', p);
			const size_t end = sl == SIZE_MAX || sl > last_sl ? last_sl : sl;
			if (end > p && count < 64)
			{
				parts[count++] = sub(src_rel, p, end - p);
			}
			p = end + 1;
		}
	}
	for (size_t p = 0; p < rel_imp.len;)
	{
		const size_t sl = find_byte(rel_imp, '/', p);
		const size_t end = sl == SIZE_MAX ? rel_imp.len : sl;
		const dd_string seg = sub(rel_imp, p, end - p);
		if (dd_string_eq(seg, dd_string_cstr("..")))
		{
			if (count > 0)
			{
				--count;
			}
		}
		else if (seg.len != 0 && !dd_string_eq(seg, dd_string_cstr(".")) && count < 64)
		{
			parts[count++] = seg;
		}
		p = end + 1;
	}
	size_t total = 0;
	for (size_t i = 0; i < count; ++i)
	{
		total += parts[i].len + (i != 0 ? 1 : 0);
	}
	uint8_t* out = dd_arena_alloc_uninit(b->arena, total + 1, 1);
	if (out == NULL)
	{
		b->failed = true;
		return dd_string_make(NULL, 0);
	}
	size_t at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (i != 0)
		{
			out[at++] = '/';
		}
		if (parts[i].len != 0) memcpy(out + at, parts[i].p, parts[i].len);
		at += parts[i].len;
	}
	out[at] = 0;
	return dd_string_make(out, at);
}

static dd_string normalize_import_hint(builder* b, rt_code_category cat, dd_string src_rel, dd_string raw)
{
	dd_string inc = norm_path(b, raw);
	if (cat == RT_CODE_RUST)
	{
		if (starts(inc, "crate::") || starts(inc, "super::"))
		{
			inc = sub(inc, 7, inc.len);
		}
		else if (starts(inc, "self::"))
		{
			inc = sub(inc, 6, inc.len);
		}
		uint8_t* w = dd_arena_alloc_uninit(b->arena, inc.len + 1, 1);
		if (w == NULL)
		{
			b->failed = true;
			return dd_string_make(NULL, 0);
		}
		// "a::b" to "a/b": the result is never longer
		size_t out = 0;
		for (size_t k = 0; k < inc.len; ++k)
		{
			if (inc.p[k] == ':' && k + 1 < inc.len && inc.p[k + 1] == ':')
			{
				w[out++] = '/';
				++k;
			}
			else
			{
				w[out++] = inc.p[k];
			}
		}
		w[out] = 0;
		return dd_string_make(w, out);
	}
	if (cat == RT_CODE_TYPESCRIPT)
	{
		if (starts(inc, "node:"))
		{
			return dd_string_make(NULL, 0);
		}
		if (starts(inc, "./") || starts(inc, "../"))
		{
			return resolve_relative_import(b, src_rel, inc);
		}
		return inc;
	}
	if (cat == RT_CODE_CSHARP || cat == RT_CODE_SCRIPTS)
	{
		uint8_t* w = dd_arena_alloc_uninit(b->arena, inc.len + 1, 1);
		if (w == NULL)
		{
			b->failed = true;
			return dd_string_make(NULL, 0);
		}
		for (size_t k = 0; k < inc.len; ++k)
		{
			w[k] = inc.p[k] == '.' ? '/' : inc.p[k];
		}
		w[inc.len] = 0;
		return dd_string_make(w, inc.len);
	}
	return inc;
}

static bool ends_at_boundary(dd_string hay, dd_string needle)
{
	return hay.len >= needle.len && ieq(sub(hay, hay.len - needle.len, needle.len), needle) &&
	       (hay.len == needle.len || hay.p[hay.len - needle.len - 1] == '/');
}

typedef struct import_match
{
	uint32_t best;
	int32_t best_score;
} import_match;

static void score_list(builder* b, const import_lookup* lk, uint32_t src, bool bare_angled_cpp, dd_string full_hint,
                       const imap* map, dd_string seg, int32_t base_bonus, import_match* m)
{
	const rt_explore_file* files = FILES(b);
	const int16_t src_repo = files[src].repo_index;
	const rt_code_category src_cat = (rt_code_category)files[src].cat;
	// A Rust module names code of its own crate; a Python import or a TypeScript package, code of its own repository:
	// a file of that name elsewhere is a namesake, as each repository's logging.rs is
	const bool own_repo_only = src_cat == RT_CODE_SCRIPTS || src_cat == RT_CODE_TYPESCRIPT;
	const bool own_crate_only = src_cat == RT_CODE_RUST;
	imap_iter it = imap_begin(map, seg);
	uint32_t cand = 0;
	while (imap_next(&it, &cand))
	{
		if (cand == src || (own_repo_only && files[cand].repo_index != src_repo))
		{
			continue;
		}
		if (own_crate_only && (files[cand].repo_index != src_repo || lk->rust_crate[cand] != lk->rust_crate[src]))
		{
			continue;
		}
		const dd_string rel = file_rel(b, cand);
		if (bare_angled_cpp && find_byte(rel, '/', 0) != SIZE_MAX)
		{
			continue;
		}
		const size_t dot = rfind_byte(rel, '.', rel.len);
		const size_t last_sl = rfind_byte(rel, '/', rel.len);
		const dd_string rel_no_ext = dot != SIZE_MAX && (last_sl == SIZE_MAX || dot > last_sl) ? sub(rel, 0, dot) : rel;
		int32_t score = base_bonus;
		if (ends_at_boundary(rel, full_hint) || ends_at_boundary(rel_no_ext, full_hint))
		{
			score += 100;
		}
		else if (ifind(rel, full_hint))
		{
			score += 60;
		}
		if (files[cand].repo_index == src_repo)
		{
			score += 25;
		}
		if (files[cand].cat == src_cat || (src_cat == RT_CODE_CPP_SOURCE && files[cand].cat == RT_CODE_CPP_HEADER))
		{
			score += 10;
		}
		if (score > m->best_score)
		{
			m->best_score = score;
			m->best = cand;
		}
	}
}

static uint32_t match_import_segment(builder* b, const import_lookup* lk, uint32_t src, bool bare_angled_cpp,
                                     dd_string full_hint, dd_string seg)
{
	if (seg.len == 0)
	{
		return NONE;
	}
	import_match m = {NONE, -1};
	score_list(b, lk, src, bare_angled_cpp, full_hint, &lk->by_basename, seg, 0, &m);
	score_list(b, lk, src, bare_angled_cpp, full_hint, &lk->by_stem, seg, 0, &m);
	score_list(b, lk, src, bare_angled_cpp, full_hint, &lk->by_mod_dir, seg, 5, &m);
	return m.best_score >= 35 ? m.best : NONE;
}

static rt_explore_dep_node file_dep_node(builder* b, uint32_t fid, uint8_t layer)
{
	const rt_explore_file* f = &FILES(b)[fid];
	rt_explore_dep_node n;
	memset(&n, 0, sizeof n);
	n.file_id = (int32_t)fid;
	n.repo_index = f->repo_index;
	n.cat = f->cat;
	n.in_degree = f->in_degree;
	n.out_degree = f->out_degree;
	n.commits = f->commits;
	n.instability = f->instability;
	n.in_cycle = f->in_cycle;
	n.dirty = f->git_code != 0 || f->in_review;
	n.layer = layer;
	n.health_score = f->health_score;
	n.subtitle = f->rel_path;
	n.label = pool_add(b, graph_file_label(b, fid));
	return n;
}

static void push_file_node(builder* b, rt_explore_graph_id g, uint32_t fid, uint8_t layer)
{
	const rt_explore_dep_node n = file_dep_node(b, fid, layer);
	*VEC_PUSH(b, &b->graph_nodes[g], rt_explore_dep_node) = n;
}

typedef struct scored_file
{
	int64_t score;
	uint32_t fid;
} scored_file;

static int32_t scored_desc(const void* a, const void* c)
{
	const scored_file* x = a;
	const scored_file* y = c;
	if (x->score != y->score)
	{
		return x->score > y->score ? -1 : 1;
	}
	return x->fid < y->fid ? -1 : x->fid > y->fid ? 1 : 0;
}

static void edges_between(builder* b, rt_explore_graph_id g, const int32_t* node_of)
{
	const pair_u32* pairs = b->pairs.p;
	const rt_explore_file* files = FILES(b);
	for (uint32_t i = 0; i < b->pairs.len; ++i)
	{
		const int32_t nu = node_of[pairs[i].u];
		const int32_t nv = node_of[pairs[i].v];
		if (nu >= 0 && nv >= 0)
		{
			rt_explore_edge* e = VEC_PUSH(b, &b->graph_edges[g], rt_explore_edge);
			e->from = (uint32_t)nu;
			e->to = (uint32_t)nv;
			e->in_cycle = files[pairs[i].u].in_cycle && files[pairs[i].v].in_cycle;
		}
	}
}

// The most central files of three layers: the core everything includes, the middle, and the consumers
static void build_stratified_includes(builder* b)
{
	const uint32_t n = b->files.len;
	const rt_explore_file* files = FILES(b);
	scored_file* lists[3] = {SCRATCH(b, n, scored_file), SCRATCH(b, n, scored_file), SCRATCH(b, n, scored_file)};
	int32_t* node_of = SCRATCH(b, n, int32_t);
	if (lists[0] == NULL || lists[1] == NULL || lists[2] == NULL || node_of == NULL)
	{
		return;
	}
	size_t counts[3] = {0, 0, 0};
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		const rt_explore_file* f = &files[fid];
		node_of[fid] = -1;
		if (f->in_degree + f->out_degree == 0)
		{
			continue;
		}
		const int64_t in = f->in_degree;
		const int64_t out = f->out_degree;
		if (f->in_degree >= 3 && f->out_degree <= f->in_degree)
		{
			lists[0][counts[0]++] = (scored_file){in * 4 + out, fid};
		}
		else if (f->out_degree > f->in_degree)
		{
			lists[2][counts[2]++] = (scored_file){out * 3 + (int64_t)f->commits * 2, fid};
		}
		else
		{
			lists[1][counts[1]++] = (scored_file){in * 2 + out * 2, fid};
		}
	}
	for (uint8_t layer = 0; layer < 3; ++layer)
	{
		rt_sort(lists[layer], counts[layer], sizeof(scored_file), scored_desc);
		const size_t take = counts[layer] < LAYER_MAX ? counts[layer] : LAYER_MAX;
		for (size_t i = 0; i < take; ++i)
		{
			const uint32_t fid = lists[layer][i].fid;
			if (node_of[fid] < 0)
			{
				node_of[fid] = (int32_t)b->graph_nodes[RT_GRAPH_INCLUDES].len;
				push_file_node(b, RT_GRAPH_INCLUDES, fid, layer);
			}
		}
	}
	edges_between(b, RT_GRAPH_INCLUDES, node_of);
}

static void build_active_file_neighborhood(builder* b)
{
	const dd_string active = b->req->active_file;
	uint32_t afid = 0;
	if (active.len == 0 || !file_lookup(b, active, b->arena, &afid))
	{
		return;
	}
	uint32_t outgoing[SIDE_MAX];
	uint32_t incoming[SIDE_MAX];
	size_t out_count = 0;
	size_t in_count = 0;
	const pair_u32* pairs = b->pairs.p;
	for (uint32_t i = 0; i < b->pairs.len; ++i)
	{
		if (pairs[i].u == afid)
		{
			if (out_count < SIDE_MAX)
			{
				outgoing[out_count++] = pairs[i].v;
			}
		}
		else if (pairs[i].v == afid && in_count < SIDE_MAX)
		{
			incoming[in_count++] = pairs[i].u;
		}
	}
	const rt_explore_file* files = FILES(b);
	push_file_node(b, RT_GRAPH_ACTIVE_FILE, afid, 1);
	for (size_t i = 0; i < out_count; ++i)
	{
		const uint32_t ni = b->graph_nodes[RT_GRAPH_ACTIVE_FILE].len;
		push_file_node(b, RT_GRAPH_ACTIVE_FILE, outgoing[i], 0);
		rt_explore_edge* e = VEC_PUSH(b, &b->graph_edges[RT_GRAPH_ACTIVE_FILE], rt_explore_edge);
		e->from = 0;
		e->to = ni;
		e->in_cycle = files[afid].in_cycle && files[outgoing[i]].in_cycle;
	}
	for (size_t i = 0; i < in_count; ++i)
	{
		const uint32_t ni = b->graph_nodes[RT_GRAPH_ACTIVE_FILE].len;
		push_file_node(b, RT_GRAPH_ACTIVE_FILE, incoming[i], 2);
		rt_explore_edge* e = VEC_PUSH(b, &b->graph_edges[RT_GRAPH_ACTIVE_FILE], rt_explore_edge);
		e->from = ni;
		e->to = 0;
		e->in_cycle = files[incoming[i]].in_cycle && files[afid].in_cycle;
	}
}

static int32_t pair_compare(const void* a, const void* c)
{
	const pair_u32* x = a;
	const pair_u32* y = c;
	if (x->u != y->u)
	{
		return x->u < y->u ? -1 : 1;
	}
	return x->v < y->v ? -1 : x->v > y->v ? 1 : 0;
}

static bool pair_present(const pair_u32* pairs, size_t count, pair_u32 key)
{
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int32_t c = pair_compare(&pairs[mid], &key);
		if (c == 0)
		{
			return true;
		}
		if (c < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return false;
}

typedef struct cycle_order
{
	uint32_t count;
	uint32_t index;
} cycle_order;

static int32_t cycle_desc(const void* a, const void* c)
{
	const cycle_order* x = a;
	const cycle_order* y = c;
	if (x->count != y->count)
	{
		return x->count > y->count ? -1 : 1;
	}
	return x->index < y->index ? -1 : x->index > y->index ? 1 : 0;
}

// Tarjan's components of two files or more, largest first, each listing its files in id order
static void collect_cycles(builder* b, const scc_result* scc)
{
	const uint32_t n = b->files.len;
	rt_explore_file* files = FILES(b);
	int32_t* group_of = SCRATCH(b, scc->comp_count, int32_t);
	if (group_of == NULL)
	{
		return;
	}
	for (uint32_t c = 0; c < scc->comp_count; ++c)
	{
		group_of[c] = -1;
	}
	vec groups = {NULL, 0, 0}; // rt_explore_cycle, first unused while counting
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		const int32_t cid = scc->comp_id[fid];
		if (cid >= 0 && scc->comp_size[cid] >= 2)
		{
			files[fid].in_cycle = true;
			if (group_of[cid] < 0)
			{
				group_of[cid] = (int32_t)groups.len;
				*VEC_PUSH(b, &groups, rt_explore_cycle) = (rt_explore_cycle){0, 0};
			}
			// A group the arena refused has an id past the groups, and the build has failed
			if ((uint32_t)group_of[cid] >= groups.len)
			{
				return;
			}
			++VEC_AT(groups, rt_explore_cycle, group_of[cid]).count;
		}
	}
	const uint32_t g = groups.len;
	cycle_order* order = SCRATCH(b, g, cycle_order);
	uint32_t* at = SCRATCH(b, g, uint32_t);
	if (order == NULL || at == NULL)
	{
		return;
	}
	const rt_explore_cycle* raw = groups.p;
	for (uint32_t i = 0; i < g; ++i)
	{
		order[i] = (cycle_order){raw[i].count, i};
	}
	rt_sort(order, g, sizeof *order, cycle_desc);
	uint32_t first = 0;
	for (uint32_t i = 0; i < g; ++i)
	{
		at[order[i].index] = first;
		*VEC_PUSH(b, &b->cycles, rt_explore_cycle) = (rt_explore_cycle){first, order[i].count};
		first += order[i].count;
	}
	uint32_t* list = SCRATCH(b, first, uint32_t);
	if (list == NULL)
	{
		return;
	}
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		const int32_t cid = scc->comp_id[fid];
		if (cid >= 0 && scc->comp_size[cid] >= 2)
		{
			list[at[group_of[cid]]++] = fid;
		}
	}
	b->cycle_files.p = list;
	b->cycle_files.len = b->cycle_files.cap = first;
}

static void build_includes_graph(builder* b)
{
	const dd_block* idx = b->req->index;
	if (idx == NULL)
	{
		return;
	}
	import_lookup lk;
	memset(&lk, 0, sizeof lk);
	build_import_lookup(b, &lk);
	if (lk.own == NULL)
	{
		return;
	}
	const size_t idx_count = rt_index_file_count_in(idx);
	for (size_t i = 0; i < idx_count; ++i)
	{
		const rt_include_view incs = rt_index_includes_in(idx, (uint32_t)i);
		if (incs.len == 0)
		{
			continue;
		}
		uint32_t src = 0;
		if (!file_lookup(b, rt_index_file_in(idx, (uint32_t)i), b->arena, &src))
		{
			continue;
		}
		const rt_code_category src_cat = (rt_code_category)FILES(b)[src].cat;
		const dd_string src_rel = file_rel(b, src);
		const bool is_cpp = src_cat == RT_CODE_CPP_SOURCE || src_cat == RT_CODE_CPP_HEADER;
		for (size_t k = 0; k < incs.len; ++k)
		{
			const rt_include* inc = &incs.p[k];
			// Rust's `mod child;` builds the module tree rather than a use: counting it would make false parent and
			// child cycles wherever a submodule uses crate::
			if (src_cat == RT_CODE_RUST && inc->angled)
			{
				continue;
			}
			const dd_string raw = rt_index_name_in(idx, inc->name);
			if (src_cat == RT_CODE_CSHARP && resolve_csharp_using(b, &lk, src, raw))
			{
				continue;
			}
			const dd_arena_mark mark = dd_arena_save(b->arena);
			const uint32_t pairs_cap = b->pairs.cap;
			const dd_string hint = normalize_import_hint(b, src_cat, src_rel, raw);
			uint32_t best = NONE;
			const size_t slash = rfind_byte(hint, '/', hint.len);
			if (hint.len != 0)
			{
				const bool bare_angled_cpp = is_cpp && inc->angled && slash == SIZE_MAX;
				const dd_string base = slash == SIZE_MAX ? hint : sub(hint, slash + 1, hint.len);
				best = match_import_segment(b, &lk, src, bare_angled_cpp, hint, base);
				if (best == NONE && src_cat == RT_CODE_RUST && slash != SIZE_MAX && slash > 0)
				{
					const dd_string parent = sub(hint, 0, slash);
					best = match_import_segment(b, &lk, src, false, parent, leaf_of(parent));
				}
			}
			if (b->pairs.cap == pairs_cap)
			{
				dd_arena_restore(b->arena, mark);
			}
			if (best != NONE)
			{
				push_pair(b, src, best);
			}
		}
	}

	pair_u32* pairs = b->pairs.p;
	rt_sort(pairs, b->pairs.len, sizeof *pairs, pair_compare);
	uint32_t w = 0;
	for (uint32_t i = 0; i < b->pairs.len; ++i)
	{
		if (w == 0 || pairs[w - 1].u != pairs[i].u || pairs[w - 1].v != pairs[i].v)
		{
			pairs[w++] = pairs[i];
		}
	}
	// A header that includes its implementation part, which includes it back, is one unit and no cycle: the part
	// depends on the header, and the header's include of it only places the definitions
	const uint32_t all = w;
	pair_u32* copy = SCRATCH(b, all, pair_u32);
	if (copy == NULL)
	{
		return;
	}
	if (all != 0) memcpy(copy, pairs, (size_t)all * sizeof *copy);
	w = 0;
	for (uint32_t i = 0; i < all; ++i)
	{
		const pair_u32 e = copy[i];
		const bool back = rt_code_is_implementation_part(file_rel(b, e.v)) &&
		                  !rt_code_is_implementation_part(file_rel(b, e.u)) &&
		                  pair_present(copy, all, (pair_u32){e.v, e.u});
		if (!back)
		{
			pairs[w++] = e;
		}
	}
	b->pairs.len = w;
	b->head.total_include_edges = w;
	if (w == 0)
	{
		return;
	}

	const uint32_t n = b->files.len;
	uint32_t* in_deg = SCRATCH(b, n, uint32_t);
	uint32_t* out_deg = SCRATCH(b, n, uint32_t);
	if (in_deg == NULL || out_deg == NULL)
	{
		return;
	}
	memset(in_deg, 0, (size_t)n * sizeof *in_deg);
	memset(out_deg, 0, (size_t)n * sizeof *out_deg);
	for (uint32_t i = 0; i < w; ++i)
	{
		++out_deg[pairs[i].u];
		++in_deg[pairs[i].v];
	}
	rt_explore_file* files = FILES(b);
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		files[fid].in_degree = in_deg[fid];
		files[fid].out_degree = out_deg[fid];
		const uint32_t deg = in_deg[fid] + out_deg[fid];
		files[fid].instability = deg > 0 ? (float)out_deg[fid] / (float)deg : 0.0f;
	}
	const scc_result scc = tarjan(b, n, pairs, w);
	if (scc.comp_id != NULL)
	{
		b->head.cycle_count = scc.cycle_count;
		b->head.cyclic_files = scc.cyclic_nodes;
		collect_cycles(b, &scc);
	}
	b->head.nccd = lakos_nccd(b, n, pairs, w, in_deg, out_deg);
	build_stratified_includes(b);
	build_active_file_neighborhood(b);
}

// ---- The change briefing ------------------------------------------------------------------------------------------------

typedef struct item_order
{
	double score;
	uint32_t index;
} item_order;

static int32_t item_desc(const void* a, const void* c)
{
	const item_order* x = a;
	const item_order* y = c;
	if (x->score != y->score)
	{
		return x->score > y->score ? -1 : 1;
	}
	return x->index < y->index ? -1 : x->index > y->index ? 1 : 0;
}

typedef struct impact_builder
{
	int32_t* node_of; // per file
	const uint8_t* changed;
} impact_builder;

static void add_impact_node(builder* b, impact_builder* ib, uint32_t fid, uint8_t layer, uint8_t role)
{
	if (ib->node_of[fid] >= 0)
	{
		return;
	}
	ib->node_of[fid] = (int32_t)b->graph_nodes[RT_GRAPH_IMPACT].len;
	rt_explore_dep_node n = file_dep_node(b, fid, layer);
	n.dirty = ib->changed[fid] != 0;
	n.change_role = role;
	*VEC_PUSH(b, &b->graph_nodes[RT_GRAPH_IMPACT], rt_explore_dep_node) = n;
}

static int32_t blast_desc(const void* a, const void* c)
{
	const scored_file* x = a;
	const scored_file* y = c;
	return x->score > y->score ? -1 : x->score < y->score ? 1 : 0;
}

static dd_string stem_of(dd_string name)
{
	const size_t dot = rfind_byte(name, '.', name.len);
	return dot == SIZE_MAX ? name : sub(name, 0, dot);
}

static void build_change_briefing(builder* b, const vec* temporal)
{
	const rt_explore_request* req = b->req;
	const uint32_t n = b->files.len;
	uint8_t* changed = SCRATCH(b, n, uint8_t);
	uint8_t* blast = SCRATCH(b, n, uint8_t);
	uint8_t* twin = SCRATCH(b, n, uint8_t);
	uint32_t* best_twin = SCRATCH(b, n, uint32_t);
	float* best_strength = SCRATCH(b, n, float);
	uint8_t* repo_tests = SCRATCH(b, req->repo_count + 1, uint8_t);
	if (changed == NULL || blast == NULL || twin == NULL || best_twin == NULL || best_strength == NULL ||
	    repo_tests == NULL)
	{
		return;
	}
	memset(changed, 0, n);
	memset(blast, 0, n);
	memset(twin, 0, n);
	memset(repo_tests, 0, req->repo_count + 1);
	rt_explore_file* files = FILES(b);
	uint32_t changed_count = 0;
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		best_twin[fid] = NONE;
		best_strength[fid] = 0.0f;
		const bool is_changed = req->review_known ? files[fid].in_review : files[fid].git_code != 0;
		changed[fid] = is_changed ? 1 : 0;
		changed_count += is_changed ? 1u : 0u;
	}
	if (changed_count == 0)
	{
		return;
	}

	dd_string* all_paths = SCRATCH(b, n, dd_string);
	if (all_paths == NULL)
	{
		return;
	}
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		all_paths[fid] = req->files[fid].path;
	}
	const dd_view_string all_view = {all_paths, n};

	// The one-hop blast radius: the unchanged files including a changed one
	const pair_u32* pairs = b->pairs.p;
	for (uint32_t i = 0; i < b->pairs.len; ++i)
	{
		if (changed[pairs[i].v] && !changed[pairs[i].u])
		{
			blast[pairs[i].u] = 1;
		}
	}
	// Strong temporal couples, half the commits or more, with one side changed and not the other
	const temporal_link* links = temporal->p;
	for (uint32_t i = 0; i < temporal->len; ++i)
	{
		const temporal_link* l = &links[i];
		if (l->strength < 0.50f)
		{
			continue;
		}
		const bool ac = changed[l->a] != 0;
		const bool bc = changed[l->b] != 0;
		const uint32_t from = ac && !bc ? l->a : bc && !ac ? l->b : NONE;
		if (from == NONE)
		{
			continue;
		}
		const uint32_t other = from == l->a ? l->b : l->a;
		twin[other] = 1;
		if (best_twin[from] == NONE || l->strength > best_strength[from])
		{
			best_twin[from] = other;
			best_strength[from] = l->strength;
		}
	}
	// A repository whose shared suite (tests.cpp) was updated has its test: no missing-test warning on every source
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		if (changed[fid] && is_test_filename(file_name(b, fid), file_rel(b, fid)))
		{
			repo_tests[files[fid].repo_index + 1] = 1;
		}
	}
	imap symbols;
	imap_init(b, &symbols, req->symbols_count);
	for (size_t i = 0; i < req->symbols_count; ++i)
	{
		(void)imap_put_unique(&symbols, norm_path(b, req->symbols_by_path[i].path), (uint32_t)i);
	}

	rt_explore_briefing* cb = &b->head.changes;
	size_t dup_checked = 0;
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		if (!changed[fid])
		{
			continue;
		}
		rt_explore_file* f = &FILES(b)[fid];
		const bool is_code = rt_code_is_code_category((rt_code_category)f->cat);
		if (is_code && dup_checked < DUP_BRIEF_MAX)
		{
			f->duplicate_blocks = rt_explore_count_duplicates(req->files[fid].path);
			++dup_checked;
		}
		rt_explore_item item;
		memset(&item, 0, sizeof item);
		item.file_id = fid;
		item.added = req->review_known ? f->review_added : f->git_added;
		item.removed = req->review_known ? f->review_removed : f->git_removed;
		item.complexity_delta = f->complexity_delta;
		item.findings = f->findings;
		item.worst_finding = f->worst_finding;
		item.max_complexity = f->max_complexity;
		item.max_nesting = f->max_nesting;
		item.health_score = f->health_score;
		item.blast_radius_count = f->in_degree;
		item.duplicate_blocks = f->duplicate_blocks;
		item.in_cycle = f->in_cycle;
		item.reviewed = f->is_reviewed;
		const bool is_test = is_test_filename(file_name(b, fid), file_rel(b, fid));
		const bool is_core = is_code && !is_test && (f->cat == RT_CODE_CPP_HEADER || f->in_degree >= 3);
		item.role = (uint8_t)(!is_code  ? RT_ROLE_CONFIG
		                      : is_test ? RT_ROLE_TEST
		                      : is_core ? RT_ROLE_CORE
		                                : RT_ROLE_LOGIC);

		uint32_t si = 0;
		if (imap_find(&symbols, b->norm[fid], &si))
		{
			const dd_view_string names = req->symbols_by_path[si].names;
			item.first_symbol = b->item_symbols.len;
			item.symbol_count = (uint32_t)names.len;
			for (size_t k = 0; k < names.len; ++k)
			{
				const dd_ref r = pool_add(b, names.p[k]);
				*VEC_PUSH(b, &b->item_symbols, dd_ref) = r;
			}
			cb->total_changed_functions += (uint32_t)names.len;
		}

		if (is_code && !is_test)
		{
			dd_string test_path = {NULL, 0};
			uint32_t tid = 0;
			if (rt_refs_test_of(req->files[fid].path, all_view, &test_path) &&
			    file_lookup(b, test_path, b->arena, &tid))
			{
				const dd_string tstem = stem_of(file_name(b, tid));
				const bool generic_suite = ieq_c(tstem, "tests") || ieq_c(tstem, "test");
				if (changed[tid])
				{
					item.has_updated_test = true;
				}
				else if (!generic_suite || !repo_tests[FILES(b)[fid].repo_index + 1])
				{
					item.missing_test = true;
					item.missing_test_name = FILES(b)[tid].name;
					twin[tid] = 1;
				}
			}
			if (!item.missing_test && best_twin[fid] != NONE && b->warnings.len < WARNINGS_MAX)
			{
				char text[512];
				const dd_string a = file_name(b, fid);
				const dd_string t = file_name(b, best_twin[fid]);
				const int32_t len = snprintf(text, sizeof text, "%.*s changed without %.*s (%.0f%% co-change)",
				                             (int)a.len, (const char*)a.p, (int)t.len, (const char*)t.p,
				                             (double)(best_strength[fid] * 100.0f));
				if (len > 0)
				{
					const size_t used = (size_t)len < sizeof text ? (size_t)len : sizeof text - 1;
					const dd_ref r = pool_add(b, dd_string_make((const uint8_t*)text, used));
					*VEC_PUSH(b, &b->warnings, dd_ref) = r;
				}
			}
		}

		// Review order: core and high fan-in, then complexity, nesting, cycles and duplicates, then the rest
		const double role_base = item.role == RT_ROLE_CORE    ? 1000.0
		                         : item.role == RT_ROLE_LOGIC ? 500.0
		                         : item.role == RT_ROLE_TEST  ? 150.0
		                                                      : 40.0;
		const int32_t lines = item.added + item.removed;
		const double risk = (double)item.blast_radius_count * 18.0 + (double)item.max_complexity * 6.0 +
		                    (item.in_cycle ? 120.0 : 0.0) + (item.missing_test ? 55.0 : 0.0) +
		                    (double)item.duplicate_blocks * 25.0 + log1p((double)(lines > 0 ? lines : 0)) * 8.0 +
		                    (double)(item.complexity_delta > 0 ? item.complexity_delta : 0) * 10.0 +
		                    (double)item.findings * (item.worst_finding >= 2 ? 90.0 : 30.0);
		item.priority_score = role_base + risk;

		++cb->total_changed_files;
		cb->net_complexity_delta += item.complexity_delta;
		cb->reviewed_files += item.reviewed ? 1u : 0u;
		cb->total_added += item.added;
		cb->total_removed += item.removed;
		cb->changed_in_cycles += item.in_cycle ? 1u : 0u;
		cb->total_duplicate_blocks += item.duplicate_blocks;
		cb->missing_test_count += item.missing_test ? 1u : 0u;
		*VEC_PUSH(b, &b->items, rt_explore_item) = item;
	}

	const uint32_t count = b->items.len;
	item_order* order = SCRATCH(b, count, item_order);
	rt_explore_item* sorted = SCRATCH(b, count, rt_explore_item);
	if (order == NULL || sorted == NULL)
	{
		return;
	}
	rt_explore_item* items = b->items.p;
	for (uint32_t i = 0; i < count; ++i)
	{
		order[i] = (item_order){items[i].priority_score, i};
	}
	rt_sort(order, count, sizeof *order, item_desc);
	for (uint32_t i = 0; i < count; ++i)
	{
		sorted[i] = items[order[i].index];
	}
	if (count != 0) memcpy(items, sorted, (size_t)count * sizeof *items);

	files = FILES(b);
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		if (blast[fid])
		{
			*VEC_PUSH(b, &b->blast, uint32_t) = fid;
			files[fid].is_blast_radius = true;
		}
		if (twin[fid])
		{
			*VEC_PUSH(b, &b->twins, uint32_t) = fid;
			files[fid].is_missing_twin = true;
		}
	}

	// The impact graph's three columns: the changed core (12 at most), the changed logic (14), and the untouched
	// callers with the updated and missing tests (14)
	impact_builder ib = {SCRATCH(b, n, int32_t), changed};
	if (ib.node_of == NULL)
	{
		return;
	}
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		ib.node_of[fid] = -1;
	}
	size_t c0 = 0;
	size_t c1 = 0;
	size_t c2 = 0;
	items = b->items.p;
	for (uint32_t i = 0; i < count; ++i)
	{
		const rt_explore_item* it = &items[i];
		if (it->role == RT_ROLE_CORE && c0 < 12)
		{
			add_impact_node(b, &ib, it->file_id, 0, RT_CHANGE_CORE);
			++c0;
		}
		else if (it->role == RT_ROLE_LOGIC && c1 < 14)
		{
			add_impact_node(b, &ib, it->file_id, 1, RT_CHANGE_IMPL);
			++c1;
		}
		else if (it->role == RT_ROLE_TEST && c2 < 6)
		{
			add_impact_node(b, &ib, it->file_id, 2, RT_CHANGE_TEST_UPDATED);
			++c2;
		}
	}
	// With no changed core, as when only sources changed, the connected implementations move to the first column
	if (c0 == 0 && c1 > 1)
	{
		rt_explore_dep_node* nodes = b->graph_nodes[RT_GRAPH_IMPACT].p;
		for (uint32_t i = 0; i < b->graph_nodes[RT_GRAPH_IMPACT].len; ++i)
		{
			if (nodes[i].layer == 1 && nodes[i].in_degree > 0 && c0 < 6)
			{
				nodes[i].layer = 0;
				nodes[i].change_role = RT_CHANGE_CORE;
				++c0;
			}
		}
	}
	const uint32_t* twins = b->twins.p;
	for (uint32_t i = 0; i < b->twins.len && c2 < 14; ++i)
	{
		add_impact_node(b, &ib, twins[i], 2, RT_CHANGE_MISSING_TWIN);
		++c2;
	}
	scored_file* by_reach = SCRATCH(b, b->blast.len, scored_file);
	if (by_reach == NULL)
	{
		return;
	}
	const uint32_t* blast_ids = b->blast.p;
	files = FILES(b);
	for (uint32_t i = 0; i < b->blast.len; ++i)
	{
		const rt_explore_file* f = &files[blast_ids[i]];
		by_reach[i] = (scored_file){(int64_t)f->in_degree + f->commits, blast_ids[i]};
	}
	rt_sort(by_reach, b->blast.len, sizeof *by_reach, blast_desc);
	for (uint32_t i = 0; i < b->blast.len && c2 < 14; ++i)
	{
		add_impact_node(b, &ib, by_reach[i].fid, 2, RT_CHANGE_BLAST);
		++c2;
	}
	edges_between(b, RT_GRAPH_IMPACT, ib.node_of);
}

// ---- Health, the matrix and the treemap ---------------------------------------------------------------------------------

static int32_t dup_rank_desc(const void* a, const void* c)
{
	const scored_file* x = a;
	const scored_file* y = c;
	return x->score > y->score ? -1 : x->score < y->score ? 1 : 0;
}

// Duplicates across the workspace, not only the changed files, so Health is the same on a clean tree and a dirty one;
// the 320 likeliest files at most
static void scan_duplicates(builder* b)
{
	const uint32_t n = b->files.len;
	scored_file* cands = SCRATCH(b, n, scored_file);
	if (cands == NULL)
	{
		return;
	}
	size_t count = 0;
	const rt_explore_file* files = FILES(b);
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		const rt_explore_file* f = &files[fid];
		if (!rt_code_is_code_category((rt_code_category)f->cat) || f->is_generated || f->bytes < DUP_MIN_BYTES ||
		    f->duplicate_blocks > 0)
		{
			continue;
		}
		cands[count++] = (scored_file){(int64_t)((uint64_t)f->max_complexity * 400u + f->bytes), fid};
	}
	if (count > DUP_SCAN_MAX)
	{
		rt_sort(cands, count, sizeof *cands, dup_rank_desc);
		count = DUP_SCAN_MAX;
	}
	for (size_t i = 0; i < count; ++i)
	{
		FILES(b)[cands[i].fid].duplicate_blocks = rt_explore_count_duplicates(b->req->files[cands[i].fid].path);
	}
}

// Each file's Code Health, and the workspace's three: the mean, the mean by size, and the mean by recent churn
static void compute_health(builder* b)
{
	double health_sum = 0.0;
	double line_sum = 0.0;
	double line_weight = 0.0;
	double hot_sum = 0.0;
	double hot_weight = 0.0;
	uint32_t health_count = 0;
	rt_explore_head* h = &b->head;
	h->worst_file = -1;
	rt_explore_file* files = FILES(b);
	for (uint32_t fid = 0; fid < b->files.len; ++fid)
	{
		rt_explore_file* f = &files[fid];
		f->health_score = rt_explore_health_of(f).score;
		if (!rt_code_is_code_category((rt_code_category)f->cat) || f->is_generated)
		{
			continue;
		}
		health_sum += (double)f->health_score;
		++health_count;
		const double bytes = (double)(f->bytes > 1 ? f->bytes : 1);
		line_sum += (double)f->health_score * bytes;
		line_weight += bytes;
		const double churn = (double)f->churn_lines + (double)f->recent_commits_90d * 50.0;
		if (churn > 0.0)
		{
			hot_sum += (double)f->health_score * churn;
			hot_weight += churn;
		}
		if (h->worst_file < 0 || f->health_score < files[h->worst_file].health_score)
		{
			h->worst_file = (int32_t)fid;
		}
	}
	h->avg_health = health_count > 0 ? (float)(health_sum / (double)health_count) : 10.0f;
	h->line_weighted_health = line_weight > 0.0 ? (float)(line_sum / line_weight) : h->avg_health;
	h->hotspot_health = hot_weight > 0.0 ? (float)(hot_sum / hot_weight) : h->line_weighted_health;

	rt_explore_item* items = b->items.p;
	for (uint32_t i = 0; i < b->items.len; ++i)
	{
		items[i].health_score = files[items[i].file_id].health_score;
	}
	const rt_explore_graph_id graphs[] = {RT_GRAPH_INCLUDES, RT_GRAPH_ACTIVE_FILE, RT_GRAPH_IMPACT};
	for (size_t g = 0; g < sizeof graphs / sizeof graphs[0]; ++g)
	{
		rt_explore_dep_node* nodes = b->graph_nodes[graphs[g]].p;
		for (uint32_t i = 0; i < b->graph_nodes[graphs[g]].len; ++i)
		{
			if (nodes[i].file_id >= 0)
			{
				nodes[i].health_score = files[nodes[i].file_id].health_score;
			}
		}
	}
}

static int32_t dsm_rank_desc(const void* a, const void* c)
{
	const scored_file* x = a;
	const scored_file* y = c;
	return x->score > y->score ? -1 : x->score < y->score ? 1 : 0;
}

// A Dependency Structure Matrix over the 24 most connected files, in Kahn's order with ties to the more stable, so an
// acyclic part is strictly below the diagonal
static void build_dsm(builder* b)
{
	if (b->pairs.len == 0)
	{
		return;
	}
	const uint32_t nf = b->files.len;
	const rt_explore_file* files = FILES(b);
	scored_file* pool = SCRATCH(b, nf, scored_file);
	int32_t* slot = SCRATCH(b, nf, int32_t);
	if (pool == NULL || slot == NULL)
	{
		return;
	}
	size_t count = 0;
	for (uint32_t fid = 0; fid < nf; ++fid)
	{
		slot[fid] = -1;
		const rt_explore_file* f = &files[fid];
		if (f->in_degree + f->out_degree > 0)
		{
			pool[count++] = (scored_file){(int64_t)f->in_degree * 3 + (int64_t)f->out_degree * 2 +
			                                  (f->in_cycle ? 8 : 0),
			                              fid};
		}
	}
	if (count == 0)
	{
		return;
	}
	if (count > DSM_MAX)
	{
		rt_sort(pool, count, sizeof *pool, dsm_rank_desc);
		count = DSM_MAX;
	}
	const size_t n = count;
	for (size_t i = 0; i < n; ++i)
	{
		slot[pool[i].fid] = (int32_t)i;
	}
	// waits[i]: the dependencies inside the matrix node i still waits on; deps[col * n + row]: row depends on col
	uint32_t waits[DSM_MAX];
	uint8_t deps[DSM_MAX * DSM_MAX];
	uint8_t placed[DSM_MAX];
	uint32_t ordered[DSM_MAX];
	memset(waits, 0, sizeof waits);
	memset(deps, 0, sizeof deps);
	memset(placed, 0, sizeof placed);
	const pair_u32* pairs = b->pairs.p;
	for (uint32_t i = 0; i < b->pairs.len; ++i)
	{
		const int32_t iu = slot[pairs[i].u];
		const int32_t iv = slot[pairs[i].v];
		if (iu < 0 || iv < 0 || iu == iv)
		{
			continue;
		}
		++deps[(size_t)iv * n + (size_t)iu];
		++waits[iu];
	}
	size_t ordered_count = 0;
	for (size_t step = 0; step < n; ++step)
	{
		size_t pick = n;
		uint32_t best_wait = UINT32_MAX;
		for (size_t i = 0; i < n; ++i)
		{
			if (placed[i])
			{
				continue;
			}
			bool better = waits[i] < best_wait;
			if (!better && waits[i] == best_wait && pick < n)
			{
				const rt_explore_file* fi = &files[pool[i].fid];
				const rt_explore_file* fp = &files[pool[pick].fid];
				better = fi->instability < fp->instability ||
				         (fabsf(fi->instability - fp->instability) <= 0.001f && fi->in_degree > fp->in_degree);
			}
			if (better)
			{
				best_wait = waits[i];
				pick = i;
			}
		}
		if (pick == n)
		{
			break;
		}
		placed[pick] = 1;
		ordered[ordered_count++] = pool[pick].fid;
		for (size_t row = 0; row < n; ++row)
		{
			for (uint8_t k = 0; k < deps[pick * n + row]; ++k)
			{
				if (waits[row] > 0)
				{
					--waits[row];
				}
			}
		}
	}
	for (uint32_t fid = 0; fid < nf; ++fid)
	{
		slot[fid] = -1;
	}
	for (size_t i = 0; i < ordered_count; ++i)
	{
		const uint32_t fid = ordered[i];
		slot[fid] = (int32_t)i;
		const rt_explore_dep_node node = file_dep_node(b, fid, 0);
		*VEC_PUSH(b, &b->dsm_nodes, rt_explore_dep_node) = node;
	}
	const size_t m = ordered_count;
	uint8_t* cells = SCRATCH(b, m * m, uint8_t);
	if (cells == NULL)
	{
		return;
	}
	memset(cells, 0, m * m);
	files = FILES(b);
	for (uint32_t i = 0; i < b->pairs.len; ++i)
	{
		const uint32_t u = pairs[i].u;
		const uint32_t v = pairs[i].v;
		const int32_t row = slot[u]; // the dependent
		const int32_t col = slot[v]; // the dependency
		if (row < 0 || col < 0 || row == col)
		{
			continue;
		}
		// A dependency placed after its dependent sits higher, more volatile: an upward edge
		const bool upward = row < col;
		const uint8_t val = upward || (files[u].in_cycle && files[v].in_cycle) ? 2 : 1;
		uint8_t* cell = &cells[(size_t)row * m + (size_t)col];
		if (*cell < val)
		{
			if (val == 2 && *cell != 2)
			{
				++b->head.dsm_cycle_cells;
			}
			*cell = val;
		}
	}
	b->dsm_cells.p = cells;
	b->dsm_cells.len = b->dsm_cells.cap = (uint32_t)(m * m);
}

typedef struct temp_node
{
	dd_string name;
	dd_string rel_path;
	int32_t file_id;
	uint32_t first_child; // a list through next, in insertion order
	uint32_t last_child;
	uint32_t next;
	uint32_t child_count;
} temp_node;

static uint32_t temp_push(builder* b, vec* temp, dd_string name, dd_string rel_path, int32_t file_id)
{
	const uint32_t id = temp->len;
	temp_node* t = VEC_PUSH(b, temp, temp_node);
	t->name = name;
	t->rel_path = rel_path;
	t->file_id = file_id;
	t->first_child = NONE;
	t->last_child = NONE;
	t->next = NONE;
	return id;
}

static void temp_link(vec* temp, uint32_t parent, uint32_t child)
{
	// A node the arena refused has an id past the nodes, and the build has failed
	if (parent >= temp->len || child >= temp->len)
	{
		return;
	}
	temp_node* nodes = temp->p;
	if (nodes[parent].last_child == NONE)
	{
		nodes[parent].first_child = child;
	}
	else
	{
		nodes[nodes[parent].last_child].next = child;
	}
	nodes[parent].last_child = child;
	++nodes[parent].child_count;
}

// The folder tree of the files, flattened breadth first so each node's children are consecutive, then summed up
static void build_treemap(builder* b)
{
	const uint32_t nf = b->files.len;
	const dd_string root_name = b->req->root_name.len != 0 ? b->req->root_name : dd_string_cstr("Workspace");
	vec temp = {NULL, 0, 0};
	imap folders; // the folder's path from the top, case folded -> its temp node
	imap_init(b, &folders, nf + 16);
	(void)temp_push(b, &temp, root_name, dd_string_make(NULL, 0), -1);
	for (uint32_t fid = 0; fid < nf; ++fid)
	{
		const dd_string rel = file_rel(b, fid);
		uint32_t cur = 0;
		size_t pos = 0;
		dd_string accum = {NULL, 0};
		bool clean = true; // accum is a prefix of rel, no empty part skipped
		for (;;)
		{
			const size_t slash = find_byte(rel, '/', pos);
			if (slash == SIZE_MAX)
			{
				break;
			}
			const dd_string part = sub(rel, pos, slash - pos);
			pos = slash + 1;
			if (part.len == 0)
			{
				clean = false;
				continue;
			}
			if (clean)
			{
				accum = sub(rel, 0, slash);
			}
			else
			{
				clean = false;
				accum = accum.len == 0 ? part : join2(b, join2(b, accum, dd_string_cstr("/")), part);
			}
			uint32_t found = 0;
			if (imap_find(&folders, accum, &found))
			{
				cur = found;
				continue;
			}
			const uint32_t nid = temp_push(b, &temp, part, accum, -1);
			(void)imap_add(&folders, accum, nid);
			temp_link(&temp, cur, nid);
			cur = nid;
		}
		const uint32_t leaf = temp_push(b, &temp, file_name(b, fid), rel, (int32_t)fid);
		temp_link(&temp, cur, leaf);
	}
	if (b->failed)
	{
		return;
	}

	const uint32_t count = temp.len;
	const temp_node* tn = temp.p;
	uint32_t* order = SCRATCH(b, count, uint32_t);
	uint32_t* new_of = SCRATCH(b, count, uint32_t);
	rt_explore_node* tree = SCRATCH(b, count, rt_explore_node);
	if (order == NULL || new_of == NULL || tree == NULL)
	{
		return;
	}
	memset(tree, 0, (size_t)count * sizeof *tree);
	const rt_explore_file* files = FILES(b);
	size_t order_len = 0;
	order[order_len++] = 0;
	new_of[0] = 0;
	tree[0].parent = -1;
	tree[0].file_id = -1;
	tree[0].name = pool_add(b, root_name);
	uint32_t next_slot = 1;
	for (size_t qi = 0; qi < order_len; ++qi)
	{
		const uint32_t old_idx = order[qi];
		const uint32_t new_idx = new_of[old_idx];
		tree[new_idx].first_child = next_slot;
		tree[new_idx].child_count = tn[old_idx].child_count;
		for (uint32_t c = tn[old_idx].first_child; c != NONE; c = tn[c].next)
		{
			const uint32_t child_new = next_slot++;
			new_of[c] = child_new;
			order[order_len++] = c;
			rt_explore_node* dst = &tree[child_new];
			dst->parent = (int32_t)new_idx;
			dst->file_id = tn[c].file_id;
			if (tn[c].file_id >= 0)
			{
				dst->name = files[tn[c].file_id].name;
				dst->rel_path = files[tn[c].file_id].rel_path;
			}
			else
			{
				dst->name = pool_add(b, tn[c].name);
				dst->rel_path = pool_add(b, tn[c].rel_path);
			}
		}
	}

	bool has_code = false;
	for (uint32_t fid = 0; fid < nf && !has_code; ++fid)
	{
		has_code = rt_code_is_code_category((rt_code_category)files[fid].cat);
	}
	// Children before parents: the breadth-first order reversed
	for (uint32_t i = count; i-- > 0;)
	{
		rt_explore_node* node = &tree[i];
		if (node->file_id >= 0)
		{
			const rt_explore_file* f = &files[node->file_id];
			// Where the workspace holds code, a file that is not code weighs 16 KB at most, so code fills the map
			const uint64_t capped = has_code && !rt_code_is_code_category((rt_code_category)f->cat) && f->bytes > 16384
			                            ? 16384
			                            : f->bytes;
			node->weight = capped > 256 ? capped : 256;
			node->repo_index = f->repo_index;
			node->file_count = 1;
			node->symbol_count = f->symbols;
			node->commits = f->commits;
			node->churn_lines = f->churn_lines;
			node->dirty_files = f->git_code != 0 || f->in_review ? 1u : 0u;
			node->findings = f->findings;
			node->worst_finding = f->worst_finding;
			node->blast_files = f->is_blast_radius ? 1u : 0u;
			node->missing_twin_files = f->is_missing_twin ? 1u : 0u;
			node->cycle_files = f->in_cycle ? 1u : 0u;
			node->avg_health = f->health_score;
			node->dominant_cat = f->cat;
			continue;
		}
		uint64_t cat_weights[RT_CODE_COUNT];
		memset(cat_weights, 0, sizeof cat_weights);
		int16_t uniform_repo = -2; // -2 unset, -1 mixed or none
		double health_sum = 0.0;
		uint64_t health_weight = 0;
		for (uint32_t k = 0; k < node->child_count; ++k)
		{
			const rt_explore_node* ch = &tree[node->first_child + k];
			node->weight += ch->weight;
			node->file_count += ch->file_count;
			node->symbol_count += ch->symbol_count;
			node->commits += ch->commits;
			node->churn_lines += ch->churn_lines;
			node->dirty_files += ch->dirty_files;
			node->findings += ch->findings;
			node->worst_finding = ch->worst_finding > node->worst_finding ? ch->worst_finding : node->worst_finding;
			node->blast_files += ch->blast_files;
			node->missing_twin_files += ch->missing_twin_files;
			node->cycle_files += ch->cycle_files;
			health_sum += (double)ch->avg_health * (double)ch->weight;
			health_weight += ch->weight;
			cat_weights[ch->dominant_cat] += ch->weight;
			if (ch->repo_index >= 0)
			{
				uniform_repo = uniform_repo == -2 ? ch->repo_index : uniform_repo != ch->repo_index ? -1 : uniform_repo;
			}
		}
		node->avg_health = health_weight > 0 ? (float)(health_sum / (double)health_weight) : 10.0f;
		node->repo_index = uniform_repo >= 0 ? uniform_repo : -1;
		uint64_t best_w = 0;
		for (uint8_t c = 0; c < RT_CODE_COUNT; ++c)
		{
			if (cat_weights[c] > best_w)
			{
				best_w = cat_weights[c];
				node->dominant_cat = c;
			}
		}
	}
	b->tree.p = tree;
	b->tree.len = b->tree.cap = count;
}

static int32_t couple_desc(const void* a, const void* c)
{
	const rt_explore_couple* x = a;
	const rt_explore_couple* y = c;
	if (x->shared_commits != y->shared_commits)
	{
		return x->shared_commits > y->shared_commits ? -1 : 1;
	}
	return x->strength > y->strength ? -1 : x->strength < y->strength ? 1 : 0;
}

static void finish_couples_and_edges(builder* b)
{
	rt_sort(b->couples.p, b->couples.len, sizeof(rt_explore_couple), couple_desc);
	if (b->couples.len > COUPLES_MAX)
	{
		b->couples.len = COUPLES_MAX;
	}
	const pair_u32* pairs = b->pairs.p;
	const rt_explore_file* files = FILES(b);
	for (uint32_t i = 0; i < b->pairs.len; ++i)
	{
		rt_explore_edge* e = VEC_PUSH(b, &b->raw_edges, rt_explore_edge);
		e->from = pairs[i].u;
		e->to = pairs[i].v;
		e->in_cycle = files[pairs[i].u].in_cycle && files[pairs[i].v].in_cycle;
	}
	const uint32_t* cc = b->head.category_counts;
	const uint32_t cpp = cc[RT_CODE_CPP_SOURCE] + cc[RT_CODE_CPP_HEADER];
	const uint32_t other = cc[RT_CODE_RUST] + cc[RT_CODE_CSHARP] + cc[RT_CODE_TYPESCRIPT] + cc[RT_CODE_SCRIPTS];
	b->head.predominantly_polyglot = other > cpp;
}

static int32_t hotspot_desc(const void* a, const void* c)
{
	const rt_explore_hotspot* x = a;
	const rt_explore_hotspot* y = c;
	return x->score > y->score ? -1 : x->score < y->score ? 1 : 0;
}

static double hotspot_y(const rt_explore_file* f, bool use_churn)
{
	const bool touched = f->git_code != 0 || f->in_review;
	if (use_churn)
	{
		return f->commits > 0 ? (double)f->churn_lines + f->commits * 25.0 : (touched ? 20.0 : 0.0);
	}
	return (double)f->max_complexity * 4.0 + (double)f->total_complexity + (touched ? 12.0 : 0.0);
}

static uint64_t hotspot_x(const rt_explore_file* f, bool use_churn)
{
	if (!use_churn)
	{
		return f->bytes;
	}
	const uint64_t by_size = f->bytes / 256u;
	return f->total_complexity > by_size ? f->total_complexity : by_size;
}

static double clamp01(double v)
{
	return v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v;
}

// Cognitive Complexity against churn, as CodeScene draws it; size against complexity until git's history is in
static void build_hotspots(builder* b)
{
	const rt_explore_file* files = FILES(b);
	const uint32_t n = b->files.len;
	bool has_code = false;
	for (uint32_t fid = 0; fid < n && !has_code; ++fid)
	{
		has_code = rt_code_is_code_category((rt_code_category)files[fid].cat);
	}
	const bool use_churn = b->head.total_commits > 0;
	uint64_t max_x = 1;
	double max_y = 1.0;
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		const rt_explore_file* f = &files[fid];
		if (has_code && !rt_code_is_code_category((rt_code_category)f->cat))
		{
			continue;
		}
		const uint64_t x = hotspot_x(f, use_churn);
		const double y = hotspot_y(f, use_churn);
		max_x = x > max_x ? x : max_x;
		max_y = y > max_y ? y : max_y;
	}
	const double log_max_x = log1p((double)max_x);
	const double log_max_y = log1p(max_y);
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		const rt_explore_file* f = &files[fid];
		if ((has_code && !rt_code_is_code_category((rt_code_category)f->cat)) || f->is_generated ||
		    (f->bytes == 0 && f->commits == 0))
		{
			continue;
		}
		const float xn = (float)clamp01(log1p((double)hotspot_x(f, use_churn)) / log_max_x);
		const float yn = (float)clamp01(log1p(hotspot_y(f, use_churn)) / log_max_y);
		const double health_weight = 0.5 + (10.0 - (double)f->health_score) * 0.18;
		const double test_scale = f->is_test ? 0.30 : 1.0;
		const double risk_boost = (f->findings > 0 ? 1.25 : 1.0) * (f->in_cycle ? 1.15 : 1.0);
		rt_explore_hotspot* p = VEC_PUSH(b, &b->hotspots, rt_explore_hotspot);
		p->file_id = fid;
		p->x_norm = xn;
		p->y_norm = yn;
		p->score = (0.35 + (double)xn) * (0.15 + (double)yn) * health_weight * test_scale * risk_boost;
	}
	rt_sort(b->hotspots.p, b->hotspots.len, sizeof(rt_explore_hotspot), hotspot_desc);
	if (b->hotspots.len > HOTSPOTS_MAX)
	{
		b->hotspots.len = HOTSPOTS_MAX;
	}
}

// ---- Packing ------------------------------------------------------------------------------------------------------------

typedef struct path_key
{
	dd_string key;
	uint32_t fid;
} path_key;

static int32_t path_key_compare(const void* a, const void* c)
{
	const path_key* x = a;
	const path_key* y = c;
	const int32_t r = icmp(x->key, y->key);
	if (r != 0)
	{
		return r;
	}
	return x->fid < y->fid ? -1 : x->fid > y->fid ? 1 : 0;
}

static void build_path_order(builder* b)
{
	const uint32_t n = b->files.len;
	path_key* keys = SCRATCH(b, n, path_key);
	if (keys == NULL)
	{
		return;
	}
	for (uint32_t fid = 0; fid < n; ++fid)
	{
		keys[fid] = (path_key){b->norm[fid], fid};
	}
	rt_sort(keys, n, sizeof *keys, path_key_compare);
	for (uint32_t i = 0; i < n; ++i)
	{
		*VEC_PUSH(b, &b->path_order, uint32_t) = keys[i].fid;
	}
}

static dd_span pack_vec(dd_packer* p, const vec* v, size_t size, size_t align)
{
	const dd_span s = dd_pack_array(p, v->len, size, align);
	void* at = dd_packer_records(p, s);
	if (at != NULL)
	{
		memcpy(at, v->p, (size_t)v->len * size);
	}
	return s;
}

#define PACK_VEC(p, v, type) pack_vec((p), (v), sizeof(type), _Alignof(type))

// The header, then the text pool where pool_add's refs expect it, then the arrays
static void layout_model(dd_packer* p, const void* draft)
{
	const builder* b = draft;
	const dd_ref head_ref = dd_pack_space(p, sizeof(rt_explore_head), _Alignof(rt_explore_head));
	const dd_ref pool_ref = dd_pack_space(p, b->pool.len, 1);
	uint8_t* pool_at = dd_packer_at(p, pool_ref);
	if (pool_at != NULL)
	{
		memcpy(pool_at, b->pool.p, b->pool.len);
	}
	rt_explore_head h = b->head;
	h.files = PACK_VEC(p, &b->files, rt_explore_file);
	h.tree = PACK_VEC(p, &b->tree, rt_explore_node);
	for (size_t g = 0; g < RT_GRAPH_COUNT; ++g)
	{
		h.graphs[g].nodes = PACK_VEC(p, &b->graph_nodes[g], rt_explore_dep_node);
		h.graphs[g].edges = PACK_VEC(p, &b->graph_edges[g], rt_explore_edge);
	}
	h.dsm_nodes = PACK_VEC(p, &b->dsm_nodes, rt_explore_dep_node);
	h.dsm_cells = PACK_VEC(p, &b->dsm_cells, uint8_t);
	h.hotspots = PACK_VEC(p, &b->hotspots, rt_explore_hotspot);
	h.days = PACK_VEC(p, &b->days, rt_explore_day);
	h.day_files = PACK_VEC(p, &b->day_files, uint32_t);
	h.commits = PACK_VEC(p, &b->commits, rt_explore_commit);
	h.file_days = PACK_VEC(p, &b->file_days, uint32_t);
	h.bursts = PACK_VEC(p, &b->bursts, rt_explore_burst);
	h.uncommitted = PACK_VEC(p, &b->uncommitted, uint32_t);
	h.cycles = PACK_VEC(p, &b->cycles, rt_explore_cycle);
	h.cycle_files = PACK_VEC(p, &b->cycle_files, uint32_t);
	h.couples = PACK_VEC(p, &b->couples, rt_explore_couple);
	h.raw_edges = PACK_VEC(p, &b->raw_edges, rt_explore_edge);
	h.repos = PACK_VEC(p, &b->repos, rt_explore_repo);
	h.path_order = PACK_VEC(p, &b->path_order, uint32_t);
	h.changes.items = PACK_VEC(p, &b->items, rt_explore_item);
	h.changes.symbols = PACK_VEC(p, &b->item_symbols, dd_ref);
	h.changes.blast_files = PACK_VEC(p, &b->blast, uint32_t);
	h.changes.missing_twin_files = PACK_VEC(p, &b->twins, uint32_t);
	h.changes.temporal_warnings = PACK_VEC(p, &b->warnings, dd_ref);
	rt_explore_head* out = dd_packer_at(p, head_ref);
	if (out != NULL)
	{
		h.block = out->block;
		*out = h;
	}
}

dd_status rt_explore_model_build(const rt_explore_request* req, dd_arena* scratch, const dd_block** out)
{
	if (req == NULL || scratch == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = NULL;
	const dd_arena_mark mark = dd_arena_save(scratch);
	builder* b = dd_arena_alloc(scratch, sizeof *b, _Alignof(builder));
	if (b == NULL)
	{
		return DD_NO_MEMORY;
	}
	b->arena = scratch;
	b->req = req;
	b->head.worst_file = -1;
	b->head.today = req->today != 0 ? req->today : (uint32_t)rt_code_today_day();
	b->head.root_path = pool_add(b, req->root_path);
	b->head.root_name = pool_add(b, req->root_name);

	populate_file_table(b);
	timeline t;
	memset(&t, 0, sizeof t);
	if (!b->failed)
	{
		overlay_git_and_timeline(b, &t);
	}
	// The timeline holds the ids of days and commits the arena refused once the overlay has failed
	if (!b->failed)
	{
		finish_timeline(b, &t);
	}
	if (!b->failed)
	{
		build_repos_graph(b);
		mark_graph_cycles(b, RT_GRAPH_REPOS);
		build_targets_graph(b);
		mark_graph_cycles(b, RT_GRAPH_TARGETS);
		build_includes_graph(b);
	}
	// The briefing comes before Health and the treemap, which read its duplicate, blast-radius and missing-twin flags
	if (!b->failed)
	{
		build_change_briefing(b, &t.temporal);
	}
	if (!b->failed)
	{
		scan_duplicates(b);
		compute_health(b);
		build_dsm(b);
		build_treemap(b);
		finish_couples_and_edges(b);
		build_hotspots(b);
		build_path_order(b);
	}
	dd_status status = DD_NO_MEMORY;
	if (!b->failed)
	{
		const dd_block* block = rt_pack(layout_model, b, RT_EXPLORE_MAGIC, RT_EXPLORE_LAYOUT);
		if (block != NULL)
		{
			*out = block;
			status = DD_OK;
		}
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// ---- Reading a model ----------------------------------------------------------------------------------------------------

const rt_explore_head* rt_explore_head_of(const dd_block* model)
{
	if (model == NULL || model->magic != RT_EXPLORE_MAGIC || model->version != RT_EXPLORE_LAYOUT ||
	    model->size < sizeof(rt_explore_head))
	{
		return NULL;
	}
	return (const rt_explore_head*)model;
}

dd_string rt_explore_text(const dd_block* model, dd_ref ref)
{
	return rt_explore_head_of(model) != NULL ? dd_block_string(model, ref) : dd_string_make(NULL, 0);
}

static const void* records_of(const dd_block* model, dd_span s, size_t size, size_t align, size_t* count)
{
	size_t ignored = 0;
	size_t* n = count != NULL ? count : &ignored;
	*n = 0;
	if (rt_explore_head_of(model) == NULL)
	{
		return NULL;
	}
	return dd_block_array(model, s, size, align, n);
}

#define RECORDS(model, span, type, count)                                                                              \
	((const type*)records_of((model), (span), sizeof(type), _Alignof(type), (count)))

// The run [first, first + len) of records, or none when it passes their end
static const void* run_of(const void* p, size_t total, size_t size, uint32_t first, uint32_t len, size_t* count)
{
	size_t ignored = 0;
	size_t* n = count != NULL ? count : &ignored;
	*n = 0;
	if (p == NULL || (uint64_t)first + len > total || len == 0)
	{
		return NULL;
	}
	*n = len;
	return (const uint8_t*)p + (size_t)first * size;
}

static const rt_explore_head* head_or_zero(const dd_block* model, size_t* count)
{
	if (count != NULL)
	{
		*count = 0;
	}
	return rt_explore_head_of(model);
}

const rt_explore_file* rt_explore_files(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->files, rt_explore_file, count) : NULL;
}

const rt_explore_node* rt_explore_tree(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->tree, rt_explore_node, count) : NULL;
}

const rt_explore_dep_node* rt_explore_graph_nodes(const dd_block* model, rt_explore_graph_id graph, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	if (h == NULL || (uint32_t)graph >= RT_GRAPH_COUNT)
	{
		return NULL;
	}
	return RECORDS(model, h->graphs[graph].nodes, rt_explore_dep_node, count);
}

const rt_explore_edge* rt_explore_graph_edges(const dd_block* model, rt_explore_graph_id graph, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	if (h == NULL || (uint32_t)graph >= RT_GRAPH_COUNT)
	{
		return NULL;
	}
	return RECORDS(model, h->graphs[graph].edges, rt_explore_edge, count);
}

const rt_explore_dep_node* rt_explore_dsm_nodes(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->dsm_nodes, rt_explore_dep_node, count) : NULL;
}

const uint8_t* rt_explore_dsm_cells(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->dsm_cells, uint8_t, count) : NULL;
}

const rt_explore_hotspot* rt_explore_hotspots(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->hotspots, rt_explore_hotspot, count) : NULL;
}

const rt_explore_day* rt_explore_days(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->days, rt_explore_day, count) : NULL;
}

const uint32_t* rt_explore_day_files(const dd_block* model, const rt_explore_day* day, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	if (h == NULL || day == NULL)
	{
		return NULL;
	}
	size_t total = 0;
	const uint32_t* all = RECORDS(model, h->day_files, uint32_t, &total);
	return run_of(all, total, sizeof *all, day->first_file, day->file_count, count);
}

const rt_explore_commit* rt_explore_day_commits(const dd_block* model, const rt_explore_day* day, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	if (h == NULL || day == NULL)
	{
		return NULL;
	}
	size_t total = 0;
	const rt_explore_commit* all = RECORDS(model, h->commits, rt_explore_commit, &total);
	return run_of(all, total, sizeof *all, day->first_commit, day->commit_count, count);
}

const uint32_t* rt_explore_file_days(const dd_block* model, uint32_t file, size_t* count)
{
	size_t files_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &files_count);
	const rt_explore_head* h = head_or_zero(model, count);
	if (h == NULL || files == NULL || file >= files_count)
	{
		return NULL;
	}
	size_t total = 0;
	const uint32_t* all = RECORDS(model, h->file_days, uint32_t, &total);
	return run_of(all, total, sizeof *all, files[file].first_day, files[file].day_count, count);
}

const rt_explore_burst* rt_explore_bursts(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->bursts, rt_explore_burst, count) : NULL;
}

const uint32_t* rt_explore_uncommitted(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->uncommitted, uint32_t, count) : NULL;
}

const rt_explore_cycle* rt_explore_cycles(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->cycles, rt_explore_cycle, count) : NULL;
}

const uint32_t* rt_explore_cycle_files(const dd_block* model, const rt_explore_cycle* cycle, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	if (h == NULL || cycle == NULL)
	{
		return NULL;
	}
	size_t total = 0;
	const uint32_t* all = RECORDS(model, h->cycle_files, uint32_t, &total);
	return run_of(all, total, sizeof *all, cycle->first, cycle->count, count);
}

const rt_explore_couple* rt_explore_couples(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->couples, rt_explore_couple, count) : NULL;
}

const rt_explore_edge* rt_explore_raw_edges(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->raw_edges, rt_explore_edge, count) : NULL;
}

const rt_explore_repo* rt_explore_repos(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->repos, rt_explore_repo, count) : NULL;
}

const rt_explore_item* rt_explore_items(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->changes.items, rt_explore_item, count) : NULL;
}

const dd_ref* rt_explore_item_symbols(const dd_block* model, const rt_explore_item* item, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	if (h == NULL || item == NULL)
	{
		return NULL;
	}
	size_t total = 0;
	const dd_ref* all = RECORDS(model, h->changes.symbols, dd_ref, &total);
	return run_of(all, total, sizeof *all, item->first_symbol, item->symbol_count, count);
}

const uint32_t* rt_explore_blast_files(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->changes.blast_files, uint32_t, count) : NULL;
}

const uint32_t* rt_explore_missing_twin_files(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->changes.missing_twin_files, uint32_t, count) : NULL;
}

const dd_ref* rt_explore_temporal_warnings(const dd_block* model, size_t* count)
{
	const rt_explore_head* h = head_or_zero(model, count);
	return h != NULL ? RECORDS(model, h->changes.temporal_warnings, dd_ref, count) : NULL;
}

static uint8_t fold_path_byte(uint8_t c)
{
	return lower(c == '\\' ? (uint8_t)'/' : c);
}

// icmp over the paths with '\' read as '/': the order path_order was sorted in
static int32_t path_fold_compare(dd_string a, dd_string c)
{
	const size_t n = a.len < c.len ? a.len : c.len;
	for (size_t i = 0; i < n; ++i)
	{
		const uint8_t x = fold_path_byte(a.p[i]);
		const uint8_t y = fold_path_byte(c.p[i]);
		if (x != y)
		{
			return x < y ? -1 : 1;
		}
	}
	return a.len < c.len ? -1 : a.len > c.len ? 1 : 0;
}

bool rt_explore_find_file(const dd_block* model, dd_string path, uint32_t* file)
{
	size_t file_count = 0;
	size_t order_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &file_count);
	const rt_explore_head* h = rt_explore_head_of(model);
	if (h == NULL || files == NULL || path.len == 0)
	{
		return false;
	}
	const uint32_t* order = RECORDS(model, h->path_order, uint32_t, &order_count);
	size_t lo = 0;
	size_t hi = order_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const uint32_t fid = order[mid];
		if (fid >= file_count)
		{
			return false;
		}
		const int32_t r = path_fold_compare(rt_explore_text(model, files[fid].path), path);
		if (r == 0)
		{
			if (file != NULL)
			{
				*file = fid;
			}
			return true;
		}
		if (r < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return false;
}

// ---- The treemap's tiles ------------------------------------------------------------------------------------------------

typedef struct tile_sink
{
	const rt_explore_node* tree;
	size_t tree_count;
	dd_arena* arena;
	rt_explore_tile* tiles;
	size_t len;
	size_t cap;
	bool failed;
} tile_sink;

static int32_t rect_w(rt_explore_rect r)
{
	return r.right - r.left;
}

static int32_t rect_h(rt_explore_rect r)
{
	return r.bottom - r.top;
}

static int32_t round_i(double v)
{
	return (int32_t)lround(v);
}

static int32_t clamp_i(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static void tile_push(tile_sink* s, rt_explore_tile t)
{
	if (s->len == s->cap)
	{
		s->failed = true;
		return;
	}
	s->tiles[s->len++] = t;
}

// The worst aspect ratio of row laid across a strip of side
static double worst_ratio(const double* row, size_t count, double sum_row, double side)
{
	if (count == 0 || side <= 0.0 || sum_row <= 0.0)
	{
		return 1e18;
	}
	const double s2 = side * side;
	const double sum2 = sum_row * sum_row;
	double worst = 0.0;
	for (size_t i = 0; i < count; ++i)
	{
		const double a = row[i];
		if (a <= 0.0)
		{
			continue;
		}
		const double x = (s2 * a) / sum2;
		const double y = sum2 / (s2 * a);
		const double r = x > y ? x : y;
		worst = r > worst ? r : worst;
	}
	return worst;
}

typedef struct weighted_child
{
	uint64_t weight;
	uint32_t node;
} weighted_child;

static int32_t weight_desc(const void* a, const void* c)
{
	const weighted_child* x = a;
	const weighted_child* y = c;
	return x->weight > y->weight ? -1 : x->weight < y->weight ? 1 : 0;
}

static void squarify_children(tile_sink* s, uint32_t first, uint32_t child_count, rt_explore_rect rect,
                              int32_t header_h, int32_t min_tile)
{
	if (child_count == 0 || rect_w(rect) < min_tile || rect_h(rect) < min_tile || s->failed)
	{
		return;
	}
	if ((uint64_t)first + child_count > s->tree_count)
	{
		return;
	}
	const dd_arena_mark mark = dd_arena_save(s->arena);
	weighted_child* kids = dd_arena_array(s->arena, child_count, sizeof *kids, _Alignof(weighted_child));
	double* areas = dd_arena_array(s->arena, child_count, sizeof *areas, _Alignof(double));
	if (kids == NULL || areas == NULL)
	{
		s->failed = true;
		dd_arena_restore(s->arena, mark);
		return;
	}
	uint64_t total_w = 0;
	for (uint32_t i = 0; i < child_count; ++i)
	{
		kids[i] = (weighted_child){s->tree[first + i].weight, first + i};
		total_w += kids[i].weight;
	}
	rt_sort(kids, child_count, sizeof *kids, weight_desc);
	rt_explore_rect rem = rect;
	size_t pos = 0;
	while (total_w != 0 && pos < child_count && rect_w(rem) >= min_tile && rect_h(rem) >= min_tile && !s->failed)
	{
		const double rem_area = (double)rect_w(rem) * (double)rect_h(rem);
		uint64_t rem_weight = 0;
		for (size_t i = pos; i < child_count; ++i)
		{
			rem_weight += kids[i].weight;
		}
		if (rem_weight == 0)
		{
			break;
		}
		const bool vertical_strip = rect_w(rem) >= rect_h(rem);
		const double side = (double)(vertical_strip ? rect_h(rem) : rect_w(rem));
		size_t area_count = 0;
		double row_sum = 0.0;
		size_t end = pos;
		while (end < child_count)
		{
			const double a = rem_area * ((double)kids[end].weight / (double)rem_weight);
			if (area_count != 0)
			{
				const double before = worst_ratio(areas, area_count, row_sum, side);
				areas[area_count] = a;
				const double after = worst_ratio(areas, area_count + 1, row_sum + a, side);
				if (after > before)
				{
					break;
				}
			}
			areas[area_count++] = a;
			row_sum += a;
			++end;
		}
		if (end == pos)
		{
			end = pos + 1;
			row_sum = rem_area;
		}
		const int32_t strip_thick = clamp_i(round_i(row_sum / (side > 1.0 ? side : 1.0)), 1,
		                                    vertical_strip ? rect_w(rem) : rect_h(rem));
		int32_t cursor = vertical_strip ? rem.top : rem.left;
		const int32_t limit = vertical_strip ? rem.bottom : rem.right;
		for (size_t i = pos; i < end; ++i)
		{
			const uint32_t node_idx = kids[i].node;
			const double frac = row_sum > 0.0 && i - pos < area_count ? areas[i - pos] / row_sum
			                                                          : 1.0 / (double)(end - pos);
			int32_t span = 0;
			if (i + 1 == end)
			{
				span = limit - cursor > 1 ? limit - cursor : 1;
			}
			else
			{
				const int32_t want = round_i(frac * side);
				span = limit - cursor < want ? limit - cursor : want;
				span = span > 1 ? span : 1;
			}
			const rt_explore_rect tile = vertical_strip
			                                 ? (rt_explore_rect){rem.left, cursor, rem.left + strip_thick,
			                                                     cursor + span}
			                                 : (rt_explore_rect){cursor, rem.top, cursor + span, rem.top + strip_thick};
			cursor += span;

			const rt_explore_node* node = &s->tree[node_idx];
			const int32_t inner_w = rect_w(tile) - 4;
			const int32_t inner_h = rect_h(tile) - header_h - 3;
			const int64_t inner_area = inner_w > 0 && inner_h > 0 ? (int64_t)inner_w * inner_h : 0;
			const int64_t min_child_area = (int64_t)min_tile * min_tile * 12;
			const bool can_recurse = node->file_id < 0 && node->child_count > 0 && rect_w(tile) >= min_tile * 8 &&
			                         rect_h(tile) >= header_h + min_tile * 6 &&
			                         inner_area >= (int64_t)node->child_count * min_child_area;
			if (can_recurse)
			{
				tile_push(s, (rt_explore_tile){{tile.left, tile.top, tile.right, tile.top + header_h},
				                               node_idx,
				                               -1,
				                               true});
				const rt_explore_rect inner = {tile.left + 2, tile.top + header_h + 1, tile.right - 2, tile.bottom - 2};
				squarify_children(s, node->first_child, node->child_count, inner, header_h - 2 > 12 ? header_h - 2 : 12,
				                  min_tile);
			}
			else if (rect_w(tile) >= min_tile && rect_h(tile) >= min_tile)
			{
				tile_push(s, (rt_explore_tile){tile, node_idx, node->file_id, false});
			}
		}
		if (vertical_strip)
		{
			rem.left += strip_thick;
		}
		else
		{
			rem.top += strip_thick;
		}
		pos = end;
	}
	dd_arena_restore(s->arena, mark);
}

dd_status rt_explore_layout_treemap(const dd_block* model, uint32_t root, rt_explore_rect bounds, int32_t header_h,
                                    int32_t min_tile, dd_arena* arena, rt_explore_tiles* out)
{
	if (out == NULL || arena == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	out->p = NULL;
	out->len = 0;
	size_t count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &count);
	if (tree == NULL || root >= count || rect_w(bounds) < min_tile || rect_h(bounds) < min_tile)
	{
		return DD_OK;
	}
	// The tree is breadth first, so a subtree lies after its root: one tile per node at most
	tile_sink s = {tree, count, arena, NULL, 0, count - root, false};
	s.tiles = dd_arena_array(arena, s.cap, sizeof *s.tiles, _Alignof(rt_explore_tile));
	if (s.tiles == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (tree[root].child_count == 0)
	{
		tile_push(&s, (rt_explore_tile){bounds, root, tree[root].file_id, false});
	}
	else
	{
		squarify_children(&s, tree[root].first_child, tree[root].child_count, bounds, header_h, min_tile);
	}
	if (s.failed)
	{
		return DD_NO_MEMORY;
	}
	out->p = s.tiles;
	out->len = s.len;
	return DD_OK;
}

dd_status rt_explore_subtree_files(const dd_block* model, uint32_t node, dd_arena* arena, dd_view_u32* out)
{
	if (out == NULL || arena == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	out->p = NULL;
	out->len = 0;
	size_t count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &count);
	if (tree == NULL || node >= count)
	{
		return DD_OK;
	}
	const size_t cap = tree[node].file_count != 0 ? tree[node].file_count : 1;
	uint32_t* files = dd_arena_array(arena, cap, sizeof *files, _Alignof(uint32_t));
	if (files == NULL)
	{
		return DD_NO_MEMORY;
	}
	const dd_arena_mark mark = dd_arena_save(arena);
	uint32_t* stack = dd_arena_array(arena, count, sizeof *stack, _Alignof(uint32_t));
	if (stack == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t depth = 0;
	size_t len = 0;
	stack[depth++] = node;
	while (depth > 0)
	{
		const uint32_t idx = stack[--depth];
		const rt_explore_node* n = &tree[idx];
		if (n->file_id >= 0)
		{
			if (len < cap)
			{
				files[len++] = (uint32_t)n->file_id;
			}
			continue;
		}
		for (uint32_t k = 0; k < n->child_count && depth < count; ++k)
		{
			if ((uint64_t)n->first_child + k < count)
			{
				stack[depth++] = n->first_child + k;
			}
		}
	}
	dd_arena_restore(arena, mark);
	out->p = files;
	out->len = len;
	return DD_OK;
}
