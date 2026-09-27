// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the review model: candidates to entries in path order, each with the lines it added and removed, the packed RREV and
// RCKP blocks, and the prompt. Pure over the job's scratch and the blocks; the module (rt_review.c) owns the state and the jobs.

#include "rt_review_model.h"

#include "rt_diff.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------------------------------------------------------
// Text, built in an arena

typedef struct rev_text
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
	bool failed;
} rev_text;

static void rev_text_begin(rev_text* t, dd_arena* arena)
{
	t->arena = arena;
	t->p = NULL;
	t->len = 0;
	t->cap = 0;
	t->failed = false;
}

static void rev_text_add(rev_text* t, dd_string s)
{
	if (s.len == 0 || t->failed)
	{
		return;
	}
	if (t->len + s.len > t->cap)
	{
		size_t cap = t->cap == 0 ? 256 : t->cap;
		while (cap < t->len + s.len)
		{
			cap *= 2;
		}
		uint8_t* grown = (uint8_t*)dd_arena_grow(t->arena, t->p, t->cap, cap, 1);
		if (grown == NULL)
		{
			t->failed = true;
			return;
		}
		t->p = grown;
		t->cap = cap;
	}
	memcpy(t->p + t->len, s.p, s.len);
	t->len += s.len;
}

static void rev_text_cstr(rev_text* t, const char* s)
{
	rev_text_add(t, dd_string_cstr(s));
}

static void rev_text_int(rev_text* t, int64_t value)
{
	char buf[32];
	const int32_t n = snprintf(buf, sizeof buf, "%" PRId64, (int64_t)value);
	if (n > 0)
	{
		rev_text_add(t, ld_string_make((const uint8_t*)buf, (size_t)n));
	}
}

static dd_status rev_text_end(const rev_text* t, dd_string* out)
{
	*out = ld_string_make(t->p, t->len);
	return t->failed ? DD_NO_MEMORY : DD_OK;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Strings

static uint8_t rev_lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool rev_equal(dd_string a, dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

// Whether text holds part, ignoring ASCII case; part is lower case.
static bool rev_has_ci(dd_string text, dd_string part)
{
	if (part.len == 0 || text.len < part.len)
	{
		return false;
	}
	for (size_t i = 0; i + part.len <= text.len; ++i)
	{
		size_t k = 0;
		while (k < part.len && rev_lower(text.p[i + k]) == part.p[k])
		{
			++k;
		}
		if (k == part.len)
		{
			return true;
		}
	}
	return false;
}

static bool rev_starts_ci(dd_string text, dd_string prefix)
{
	return text.len >= prefix.len && rev_has_ci(ld_string_sub(text, 0, prefix.len), prefix);
}

// The text after the last '/' of rel_path, or the whole of it.
static dd_string rev_name_of(dd_string rel_path)
{
	size_t slash = rel_path.len;
	while (slash > 0 && rel_path.p[slash - 1] != '/')
	{
		--slash;
	}
	if (slash == 0)
	{
		return rel_path;
	}
	return ld_string_sub(rel_path, slash, rel_path.len - slash);
}

bool rev_is_test_path(dd_string rel_path)
{
	const dd_string name = rev_name_of(rel_path);
	if (rev_has_ci(name, dd_string_cstr("test")) || rev_has_ci(name, dd_string_cstr("_spec.")) ||
	    rev_has_ci(name, dd_string_cstr(".spec.")))
	{
		return true;
	}
	return rev_has_ci(rel_path, dd_string_cstr("/tests/")) || rev_has_ci(rel_path, dd_string_cstr("/test/")) ||
	       rev_starts_ci(rel_path, dd_string_cstr("tests/")) || rev_starts_ci(rel_path, dd_string_cstr("test/"));
}

bool rev_is_binary(dd_string text)
{
	const size_t n = text.len < 8000 ? text.len : 8000;
	return n > 0 && memchr(text.p, 0, n) != NULL;
}

uint64_t rev_hash_text(dd_string text)
{
	// FNV-1a: whether a file changed since it was marked, not a defence against anyone
	uint64_t h = UINT64_C(1469598103934665603);
	for (size_t i = 0; i < text.len; ++i)
	{
		h ^= text.p[i];
		h *= UINT64_C(1099511628211);
	}
	return h;
}

dd_string rev_path_key(dd_arena* arena, dd_string path)
{
	if (path.len == 0 || memchr(path.p, '\\', path.len) == NULL)
	{
		return path;
	}
	uint8_t* key = (uint8_t*)dd_arena_alloc_uninit(arena, path.len, 1);
	if (key == NULL)
	{
		return (dd_string){0};
	}
	for (size_t i = 0; i < path.len; ++i)
	{
		key[i] = path.p[i] == '\\' ? (uint8_t)'/' : path.p[i];
	}
	return ld_string_make(key, path.len);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The model

static int rev_by_rel_path(const void* a, const void* b)
{
	const dd_string x = ((const rev_entry*)a)->rel_path;
	const dd_string y = ((const rev_entry*)b)->rel_path;
	const size_t n = x.len < y.len ? x.len : y.len;
	const int c = n == 0 ? 0 : memcmp(x.p, y.p, n);
	if (c != 0) return c;
	return x.len == y.len ? 0 : x.len < y.len ? -1 : 1;
}

// The lines an entry's change added and removed. The added lines' runs are copied to scratch; the diff itself is work's,
// restored before the return.
static dd_status rev_count_lines(rev_entry* e, dd_string before, dd_string after, dd_arena* work, dd_arena* scratch)
{
	const dd_arena_mark mark = dd_arena_save(work);
	rt_diff_edits edits = {0};
	const dd_status st = rt_diff_lines(work, before, after, &edits);
	if (st != DD_OK) return st;

	size_t runs = 0;
	for (size_t i = 0; i < edits.len; ++i)
	{
		if (edits.p[i].kind == RT_DIFF_REMOVED) e->removed_lines += 1;
		if (edits.p[i].kind != RT_DIFF_ADDED) continue;
		e->added_lines += 1;
		if (i == 0 || edits.p[i - 1].kind != RT_DIFF_ADDED) runs += 1;
	}
	rt_line_range* ranges = runs == 0 ? NULL : dd_arena_array(scratch, runs, sizeof *ranges, _Alignof(rt_line_range));
	if (runs != 0 && ranges == NULL) return DD_NO_MEMORY;
	size_t at = 0;
	for (size_t i = 0; i < edits.len; ++i)
	{
		if (edits.p[i].kind != RT_DIFF_ADDED) continue;
		const int32_t line = edits.p[i].after;
		if (i == 0 || edits.p[i - 1].kind != RT_DIFF_ADDED) ranges[at++] = (rt_line_range){line, line};
		else ranges[at - 1].last = line;
	}
	e->added_ranges.p = ranges;
	e->added_ranges.len = runs;
	dd_arena_restore(work, mark);
	return DD_OK;
}

dd_status rev_model_build(const rt_review_candidate* candidates, size_t count, dd_arena* scratch, rev_model* out)
{
	memset(out, 0, sizeof *out);
	if (count == 0) return DD_OK;
	rev_entry* entries = dd_arena_array(scratch, count, sizeof *entries, _Alignof(rev_entry));
	if (entries == NULL) return DD_NO_MEMORY;

	dd_arena work;
	dd_arena_init_growable(&work, rt_alloc(), (size_t)64 * 1024);
	dd_status st = DD_OK;
	size_t m = 0;
	for (size_t i = 0; st == DD_OK && i < count; ++i)
	{
		const rt_review_candidate* c = &candidates[i];
		if (!c->too_large && !c->has_baseline && !c->has_current) continue;
		if (!c->too_large && c->has_baseline && c->has_current && rev_equal(c->baseline, c->current)) continue;

		rev_entry* e = &entries[m++];
		memset(e, 0, sizeof *e);
		e->path = c->path;
		e->rel_path = c->rel_path;
		e->repo_name = c->repo_name;
		e->code = c->code;
		e->key = rev_path_key(scratch, c->path);
		e->is_new = c->too_large ? (c->code == 'A' || c->code == 'U') : !c->has_baseline;
		e->is_deleted = !c->too_large && !c->has_current;
		e->is_test = rev_is_test_path(c->rel_path);
		e->is_code = rt_code_language_of(c->rel_path) != RT_LANG_NONE;
		e->is_binary = c->too_large || (c->has_baseline && rev_is_binary(c->baseline)) ||
		               (c->has_current && rev_is_binary(c->current));
		e->text_hash = c->has_current ? rev_hash_text(c->current) : 0;
		if (e->is_binary) continue;
		st = rev_count_lines(e, c->has_baseline ? c->baseline : (dd_string){0},
		                     c->has_current ? c->current : (dd_string){0}, &work, scratch);
		out->added += e->added_lines;
		out->removed += e->removed_lines;
	}
	dd_arena_free(&work);
	if (st != DD_OK) return st;

	qsort(entries, m, sizeof *entries, rev_by_rel_path);
	out->entries = entries;
	out->count = m;
	return DD_OK;
}

// ---------------------------------------------------------------------------------------------------------------------------
// The RREV block

typedef struct rev_draft
{
	const rev_model* model;
	const uint32_t* by_path;
} rev_draft;

static void rev_layout(dd_packer* p, const void* draft_v)
{
	const rev_draft* d = (const rev_draft*)draft_v;
	const rev_model* m = d->model;
	const dd_ref head_ref = dd_pack_space(p, sizeof(rev_header), 8);
	const dd_span entries_ref = dd_pack_array(p, m->count, sizeof(rev_entry_rec), _Alignof(rev_entry_rec));
	const dd_span by_path_ref = dd_pack_array(p, m->count, sizeof(uint32_t), _Alignof(uint32_t));
	rev_header* h = (rev_header*)dd_packer_at(p, head_ref);
	rev_entry_rec* entries = (rev_entry_rec*)dd_packer_records(p, entries_ref);
	uint32_t* by_path = (uint32_t*)dd_packer_records(p, by_path_ref);

	for (size_t i = 0; i < m->count; ++i)
	{
		const rev_entry* e = &m->entries[i];
		rev_entry_rec r;
		memset(&r, 0, sizeof r);
		r.path = dd_pack_string(p, e->path);
		r.key = dd_pack_string(p, e->key);
		r.rel_path = dd_pack_string(p, e->rel_path);
		r.repo_name = dd_pack_string(p, e->repo_name);
		r.added_ranges = dd_pack_array(p, e->added_ranges.len, sizeof(rt_line_range), _Alignof(rt_line_range));
		rt_line_range* added = dd_packer_records(p, r.added_ranges);
		if (added != NULL && e->added_ranges.len != 0)
		{
			memcpy(added, e->added_ranges.p, e->added_ranges.len * sizeof *added);
		}
		r.code = e->code;
		r.flags = (e->is_test ? RT_REV_FLAG_TEST : 0) | (e->is_code ? RT_REV_FLAG_CODE : 0) |
		          (e->is_binary ? RT_REV_FLAG_BINARY : 0) | (e->is_new ? RT_REV_FLAG_NEW : 0) |
		          (e->is_deleted ? RT_REV_FLAG_DELETED : 0);
		r.text_hash = e->text_hash;
		r.added_lines = e->added_lines;
		r.removed_lines = e->removed_lines;
		if (entries != NULL)
		{
			entries[i] = r;
		}
	}
	if (by_path != NULL && m->count != 0) memcpy(by_path, d->by_path, m->count * sizeof *by_path);
	if (h != NULL)
	{
		h->entries = entries_ref;
		h->by_path = by_path_ref;
		h->checkpoint_time = m->checkpoint_time;
		h->since_checkpoint = m->since_checkpoint ? 1u : 0u;
		h->added = m->added;
		h->removed = m->removed;
	}
}

dd_status rev_model_pack(const rev_model* model, dd_arena* scratch, const dd_block** out)
{
	*out = NULL;
	rev_draft d;
	memset(&d, 0, sizeof d);
	d.model = model;
	// The lookup by path: the entries' indices sorted by key, then by index, so the first of equal keys is the one a model keeps
	uint32_t* order = model->count == 0 ? NULL : (uint32_t*)dd_arena_array(scratch, model->count, sizeof *order, 4);
	if (model->count != 0 && order == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < model->count; ++i)
	{
		size_t j = i;
		while (j > 0)
		{
			const dd_string a = model->entries[order[j - 1]].key;
			const dd_string b = model->entries[i].key;
			const size_t n = a.len < b.len ? a.len : b.len;
			const int32_t c = n == 0 ? 0 : memcmp(a.p, b.p, n);
			if (c < 0 || (c == 0 && a.len <= b.len))
			{
				break;
			}
			order[j] = order[j - 1];
			--j;
		}
		order[j] = (uint32_t)i;
	}
	d.by_path = order;
	*out = rt_pack(rev_layout, &d, RT_REVIEW_MAGIC, RT_REVIEW_MODEL_VERSION);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

// Readers of the RREV block: the arrays, each read through its ref.
const rev_entry_rec* rev_entries_of(const dd_block* model, size_t* count)
{
	*count = 0;
	if (model == NULL)
	{
		return NULL;
	}
	const rev_header* h = (const rev_header*)model;
	return (const rev_entry_rec*)dd_block_array(model, h->entries, sizeof(rev_entry_rec), _Alignof(rev_entry_rec),
	                                            count);
}

const uint32_t* rev_by_path_of(const dd_block* model, size_t* count)
{
	*count = 0;
	if (model == NULL)
	{
		return NULL;
	}
	const rev_header* h = (const rev_header*)model;
	return (const uint32_t*)dd_block_array(model, h->by_path, sizeof(uint32_t), 4, count);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The prompt

dd_status rev_prompt_write(const rt_note* notes, size_t note_count, dd_string baseline, dd_arena* arena, dd_string* out)
{
	rev_text t;
	rev_text_begin(&t, arena);
	rev_text_cstr(&t, "I reviewed the changes since ");
	rev_text_add(&t, baseline);
	rev_text_cstr(&t, ". ");
	if (note_count > 0)
	{
		rev_text_cstr(&t, "Please address these review notes:\n\n");
		for (size_t i = 0; i < note_count; ++i)
		{
			const rt_note* note = &notes[i];
			rev_text_int(&t, (int64_t)(i + 1));
			rev_text_cstr(&t, ". ");
			rev_text_add(&t, note->rel_path);
			if (note->line >= 0)
			{
				rev_text_cstr(&t, ":");
				rev_text_int(&t, (int64_t)note->line + 1);
			}
			rev_text_cstr(&t, " - ");
			rev_text_add(&t, note->text);
			rev_text_cstr(&t, "\n");
			dd_string context = note->context;
			while (context.len > 0 && (context.p[0] == ' ' || context.p[0] == '\t'))
			{
				context = ld_string_sub(context, 1, context.len - 1);
			}
			if (context.len > 0)
			{
				rev_text_cstr(&t, "   > ");
				rev_text_add(&t, ld_string_sub(context, 0, context.len < 160 ? context.len : 160));
				rev_text_cstr(&t, "\n");
			}
		}
		rev_text_cstr(&t, "\n");
	}

	if (note_count == 0)
	{
		rev_text_cstr(&t, "Nothing needs changing.\n");
	}
	else
	{
		rev_text_cstr(&t,
		              "Fix what is wrong rather than weakening tests or silencing errors, and say which of these you "
		              "changed and why.\n");
	}
	return rev_text_end(&t, out);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The RCKP block

typedef struct rckp_draft
{
	int64_t time;
	const dd_string* repos;
	const dd_string* heads;
	size_t head_count;
	const rev_checkpoint_file* files;
	size_t text_count;
	const uint32_t* order;
} rckp_draft;

static void rckp_layout(dd_packer* p, const void* draft_v)
{
	const rckp_draft* d = (const rckp_draft*)draft_v;
	const dd_ref head_ref = dd_pack_space(p, sizeof(rckp_header), 8);
	const dd_span heads_ref = dd_pack_array(p, d->head_count, sizeof(rckp_head_rec), _Alignof(rckp_head_rec));
	const dd_span texts_ref = dd_pack_array(p, d->text_count, sizeof(rckp_text_rec), _Alignof(rckp_text_rec));
	rckp_header* h = (rckp_header*)dd_packer_at(p, head_ref);
	rckp_head_rec* heads = (rckp_head_rec*)dd_packer_records(p, heads_ref);
	rckp_text_rec* texts = (rckp_text_rec*)dd_packer_records(p, texts_ref);
	for (size_t i = 0; i < d->head_count; ++i)
	{
		rckp_head_rec r;
		r.repo = dd_pack_string(p, d->repos[i]);
		r.oid = dd_pack_string(p, d->heads[i]);
		if (heads != NULL)
		{
			heads[i] = r;
		}
	}
	for (size_t k = 0; k < d->text_count; ++k)
	{
		const size_t i = d->order[k];
		rckp_text_rec r = {0};
		r.key = dd_pack_string(p, d->files[i].key);
		r.text = dd_pack_string(p, d->files[i].text);
		r.exists = d->files[i].exists;
		if (texts != NULL)
		{
			texts[k] = r;
		}
	}
	if (h != NULL)
	{
		h->time = d->time;
		h->heads = heads_ref;
		h->texts = texts_ref;
		h->head_count = (uint32_t)d->head_count;
		h->text_count = (uint32_t)d->text_count;
	}
}

// The kept texts sorted by their lowercase keys, which is how a path finds one (ASCII case ignored, as the review's map does).
static bool rckp_key_before(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	for (size_t i = 0; i < n; ++i)
	{
		const uint8_t x = rev_lower(a.p[i]);
		const uint8_t y = rev_lower(b.p[i]);
		if (x != y)
		{
			return x < y;
		}
	}
	return a.len < b.len;
}

dd_status rev_checkpoint_pack(int64_t time, const dd_string* repos, const dd_string* heads, size_t head_count,
                              const rev_checkpoint_file* files, size_t file_count, dd_arena* scratch,
                              const dd_block** out)
{
	*out = NULL;
	uint32_t* order = file_count == 0 ? NULL : (uint32_t*)dd_arena_array(scratch, file_count, sizeof *order, 4);
	if (file_count != 0 && order == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < file_count; ++i)
	{
		size_t j = i;
		while (j > 0 && rckp_key_before(files[i].key, files[order[j - 1]].key))
		{
			order[j] = order[j - 1];
			--j;
		}
		order[j] = (uint32_t)i;
	}
	rckp_draft d;
	memset(&d, 0, sizeof d);
	d.time = time;
	d.repos = repos;
	d.heads = heads;
	d.head_count = head_count;
	d.files = files;
	d.text_count = file_count;
	d.order = order;
	*out = rt_pack(rckp_layout, &d, RT_CHECKPOINT_MAGIC, RT_CHECKPOINT_VERSION);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}
