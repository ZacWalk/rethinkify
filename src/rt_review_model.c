// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The review model (review_model.cpp): candidates to entries, the signals and the dependencies each entry carries,
// the priority and the order, the packed RREV and RCKP blocks, and the prompt. Pure over the job's scratch and the blocks; the
// module (rt_review.c) owns the state and the jobs.

#include "rt_review_model.h"

#include <stdio.h>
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

dd_string rev_dependency_key(dd_arena* arena, rt_deps_ecosystem eco, dd_string name)
{
	const dd_string eco_name = rt_deps_ecosystem_name(eco);
	const size_t len = eco_name.len + 1 + name.len;
	uint8_t* key = (uint8_t*)dd_arena_alloc_uninit(arena, len, 1);
	if (key == NULL)
	{
		return (dd_string){0};
	}
	memcpy(key, eco_name.p, eco_name.len);
	key[eco_name.len] = ':';
	if (name.len > 0)
	{
		memcpy(key + eco_name.len + 1, name.p, name.len);
	}
	for (size_t i = 0; i < len; ++i)
	{
		key[i] = rev_lower(key[i]);
	}
	return ld_string_make(key, len);
}

// ---------------------------------------------------------------------------------------------------------------------------
// Signals, entries and their order

static bool rev_signal_before(const rt_signal* a, const rt_signal* b)
{
	if (a->level != b->level)
	{
		return a->level > b->level;
	}
	return a->line < b->line;
}

// Stable: an element moves only past one it is strictly before.
static void rev_sort_signals(rt_signal* s, size_t n)
{
	for (size_t i = 1; i < n; ++i)
	{
		const rt_signal x = s[i];
		size_t j = i;
		while (j > 0 && rev_signal_before(&x, &s[j - 1]))
		{
			s[j] = s[j - 1];
			--j;
		}
		s[j] = x;
	}
}

static bool rev_entry_before(const rev_entry* a, const rev_entry* b)
{
	if (a->priority != b->priority)
	{
		return a->priority > b->priority;
	}
	const size_t n = a->rel_path.len < b->rel_path.len ? a->rel_path.len : b->rel_path.len;
	const int32_t c = n == 0 ? 0 : memcmp(a->rel_path.p, b->rel_path.p, n);
	return c != 0 ? c < 0 : a->rel_path.len < b->rel_path.len;
}

static void rev_sort_entries(rev_entry* e, size_t n)
{
	for (size_t i = 1; i < n; ++i)
	{
		const rev_entry x = e[i];
		size_t j = i;
		while (j > 0 && rev_entry_before(&x, &e[j - 1]))
		{
			e[j] = e[j - 1];
			--j;
		}
		e[j] = x;
	}
}

// review_model.cpp's finish_entry: the counts, the worst level and what needs eyes first.
static void rev_finish_entry(rev_entry* e)
{
	e->warnings = 0;
	e->cautions = 0;
	e->worst = RT_SIGNAL_INFO;
	for (size_t i = 0; i < e->signal_count; ++i)
	{
		const rt_signal_level level = e->signals[i].level;
		if (level == RT_SIGNAL_WARNING)
		{
			e->warnings += 1;
		}
		else if (level == RT_SIGNAL_CAUTION)
		{
			e->cautions += 1;
		}
		if (level > e->worst)
		{
			e->worst = level;
		}
	}
	const int32_t changed = e->added_lines + e->removed_lines;
	const int32_t rise = e->complexity_delta > 0 ? e->complexity_delta : 0;
	const int32_t size_part = changed / 4 < 300 ? changed / 4 : 300;
	e->priority = e->warnings * 1000 + e->cautions * 300 + rise * 30 + size_part + (e->is_code ? 50 : 0) +
	              (e->is_test && changed > 0 ? 20 : 0);
}

// ---------------------------------------------------------------------------------------------------------------------------
// Dependencies

static const rt_review_verdict* rev_find_verdict(const rt_review_verdict* list, size_t count, dd_string key)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (list[i].found && rev_equal(list[i].key, key))
		{
			return &list[i];
		}
	}
	return NULL;
}

// review_model.cpp's dependency_signal: a dependency's finding, from its registry's answer when one is cached.
static dd_status rev_dep_signal(const rt_dependency* d, const rt_dep_verdict* v, int32_t today, dd_arena* arena,
                                rt_signal* out)
{
	const dd_string where = rt_deps_ecosystem_name(d->ecosystem);
	rev_text ev;
	rev_text_begin(&ev, arena);
	rev_text_add(&ev, d->name);
	if (d->version.len > 0)
	{
		rev_text_cstr(&ev, " ");
		rev_text_add(&ev, d->version);
	}
	dd_string evidence;
	if (rev_text_end(&ev, &evidence) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	rt_signal s;
	memset(&s, 0, sizeof s);
	s.line = d->line;
	s.other_line = -1;
	s.symbol = d->name;
	s.evidence = evidence;
	rev_text m;
	rev_text_begin(&m, arena);
	const bool checked = v != NULL && v->checked;
	if (checked && !v->exists)
	{
		s.kind = RT_SIG_DEPENDENCY_UNVERIFIED;
		s.level = RT_SIGNAL_WARNING;
		rev_text_add(&m, d->name);
		rev_text_cstr(&m, " is not on ");
		rev_text_add(&m, where);
		rev_text_cstr(&m, ": a name that may have been invented");
	}
	else if (checked && rt_deps_very_new(v, (uint32_t)today))
	{
		s.kind = RT_SIG_DEPENDENCY_UNVERIFIED;
		s.level = RT_SIGNAL_WARNING;
		rev_text_add(&m, d->name);
		rev_text_cstr(&m, " was first published on ");
		rev_text_add(&m, where);
		rev_text_cstr(&m, " ");
		rev_text_int(&m, (int64_t)today - (int64_t)v->created_day);
		rev_text_cstr(&m, " days ago");
	}
	else if (checked && rt_deps_little_used(v))
	{
		s.kind = RT_SIG_DEPENDENCY_UNVERIFIED;
		s.level = RT_SIGNAL_CAUTION;
		rev_text_add(&m, d->name);
		rev_text_cstr(&m, " is little used on ");
		rev_text_add(&m, where);
		rev_text_cstr(&m, ": ");
		rev_text_int(&m, v->downloads);
		rev_text_cstr(&m, " downloads");
	}
	else
	{
		s.kind = RT_SIG_DEPENDENCY_ADDED;
		s.level = RT_SIGNAL_INFO;
		if (checked)
		{
			rev_text_cstr(&m, "adds ");
			rev_text_add(&m, evidence);
			rev_text_cstr(&m, " from ");
			rev_text_add(&m, where);
		}
		else if (rt_deps_can_check_online(d->ecosystem))
		{
			rev_text_cstr(&m, "adds ");
			rev_text_add(&m, evidence);
			rev_text_cstr(&m, " from ");
			rev_text_add(&m, where);
			rev_text_cstr(&m, ", not checked online");
		}
		else
		{
			rev_text_cstr(&m, "adds ");
			rev_text_add(&m, evidence);
			rev_text_cstr(&m, " (");
			rev_text_add(&m, where);
			rev_text_cstr(&m, ")");
		}
	}
	if (rev_text_end(&m, &s.message) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	*out = s;
	return DD_OK;
}

// ---------------------------------------------------------------------------------------------------------------------------
// The model

dd_status rev_model_build(const rev_build_args* a, dd_arena* scratch, rev_model* out)
{
	memset(out, 0, sizeof *out);
	const size_t n = a->candidate_count;
	rev_entry* entries = n == 0 ? NULL : (rev_entry*)dd_arena_array(scratch, n, sizeof *entries, _Alignof(rev_entry));
	rt_signal_input* inputs = n == 0 ? NULL
	                                 : (rt_signal_input*)dd_arena_array(scratch, n, sizeof *inputs,
	                                                                    _Alignof(rt_signal_input));
	size_t* text_entry = n == 0 ? NULL : (size_t*)dd_arena_array(scratch, n, sizeof *text_entry, _Alignof(size_t));
	if (n != 0 && (entries == NULL || inputs == NULL || text_entry == NULL))
	{
		return DD_NO_MEMORY;
	}

	// Each candidate with a change becomes an entry; the text ones are the analysis's inputs
	size_t m = 0;
	size_t texts = 0;
	for (size_t i = 0; i < n; ++i)
	{
		const rt_review_candidate* c = &a->candidates[i];
		if (!c->too_large && !c->has_baseline && !c->has_current)
		{
			continue;
		}
		if (!c->too_large && c->has_baseline && c->has_current && rev_equal(c->baseline, c->current))
		{
			continue;
		}
		rev_entry* e = &entries[m];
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
		if (!e->is_binary)
		{
			rt_signal_input* in = &inputs[texts];
			memset(in, 0, sizeof *in);
			in->path = c->rel_path;
			in->baseline = c->has_baseline ? c->baseline : (dd_string){0};
			in->current = c->has_current ? c->current : (dd_string){0};
			in->is_new = e->is_new;
			in->is_deleted = e->is_deleted;
			in->is_test = e->is_test;
			in->is_vendored = rt_code_is_generated_or_vendored(c->rel_path) ||
			                  rt_signals_looks_generated(e->is_deleted ? in->baseline : in->current);
			text_entry[texts] = m;
			texts += 1;
		}
		m += 1;
	}

	// Each text is analysed alone and then as a change, once
	rt_file_report* reports = texts == 0 ? NULL
	                                     : (rt_file_report*)dd_arena_array(scratch, texts, sizeof *reports,
	                                                                       _Alignof(rt_file_report));
	if (texts != 0 && reports == NULL)
	{
		return DD_NO_MEMORY;
	}
	dd_status st = rt_signals_analyse_change(inputs, texts, a->queries, a->limits, scratch, a->work, reports);
	if (st != DD_OK)
	{
		return st;
	}

	// What each entry carries: the analysis's signals, the dependencies a manifest adds and their findings
	size_t k = 0;
	for (size_t i = 0; i < m; ++i)
	{
		rev_entry* e = &entries[i];
		rt_file_report none;
		memset(&none, 0, sizeof none);
		const rt_file_report* r = &none;
		const rt_signal_input* in = NULL;
		if (!e->is_binary)
		{
			r = &reports[k];
			in = &inputs[k];
			k += 1;
		}
		e->added_lines = r->added_lines;
		e->added_ranges = r->added_ranges;
		e->removed_lines = r->removed_lines;
		e->complexity_delta = r->complexity_delta;
		e->functions = r->functions.p;
		e->function_count = r->functions.len;

		const rt_dependency* deps = NULL;
		size_t dep_count = 0;
		if (in != NULL && rt_deps_is_manifest(rev_name_of(e->rel_path)))
		{
			st = rt_deps_added(rev_name_of(e->rel_path), in->baseline, in->current, scratch, &deps, &dep_count);
			if (st != DD_OK)
			{
				return st;
			}
		}

		const size_t sc = r->signals.len;
		rt_signal* sigs = sc + dep_count == 0
		                      ? NULL
		                      : (rt_signal*)dd_arena_array(scratch, sc + dep_count, sizeof *sigs, _Alignof(rt_signal));
		rev_dep* rdeps = dep_count == 0
		                     ? NULL
		                     : (rev_dep*)dd_arena_array(scratch, dep_count, sizeof *rdeps, _Alignof(rev_dep));
		if ((sc + dep_count != 0 && sigs == NULL) || (dep_count != 0 && rdeps == NULL))
		{
			return DD_NO_MEMORY;
		}
		if (sc > 0)
		{
			memcpy(sigs, r->signals.p, sc * sizeof *sigs);
		}
		for (size_t d = 0; d < dep_count; ++d)
		{
			const rt_dependency* dep = &deps[d];
			rev_dep* rd = &rdeps[d];
			rd->eco = dep->ecosystem;
			rd->name = dep->name;
			rd->version = dep->version;
			rd->line = dep->line;
			rd->key = rev_dependency_key(scratch, dep->ecosystem, dep->name);
			const rt_review_verdict* v = rev_find_verdict(a->verdicts, a->verdict_count, rd->key);
			rd->has_verdict = v != NULL;
			st = rev_dep_signal(dep, v != NULL ? &v->verdict : NULL, a->today, scratch, &sigs[sc + d]);
			if (st != DD_OK)
			{
				return st;
			}
		}
		if (dep_count > 0)
		{
			rev_sort_signals(sigs, sc + dep_count);
		}
		e->signals = sigs;
		e->signal_count = sc + dep_count;
		e->deps = rdeps;
		e->dep_count = dep_count;
		rev_finish_entry(e);
	}

	rev_sort_entries(entries, m);
	out->entries = entries;
	out->count = m;
	for (size_t i = 0; i < m; ++i)
	{
		out->added += entries[i].added_lines;
		out->removed += entries[i].removed_lines;
		out->complexity_delta += entries[i].complexity_delta;
		out->warnings += entries[i].warnings;
		out->cautions += entries[i].cautions;
	}
	return DD_OK;
}

// ---------------------------------------------------------------------------------------------------------------------------
// The RREV block

typedef struct rev_draft
{
	const rev_model* model;
	size_t signal_total;
	size_t function_total;
	size_t dep_total;
	const uint32_t* by_path;
} rev_draft;

static void rev_layout(dd_packer* p, const void* draft_v)
{
	const rev_draft* d = (const rev_draft*)draft_v;
	const rev_model* m = d->model;
	const dd_ref head_ref = dd_pack_space(p, sizeof(rev_header), 8);
	const dd_span entries_ref = dd_pack_array(p, m->count, sizeof(rev_entry_rec), _Alignof(rev_entry_rec));
	const dd_span signals_ref = dd_pack_array(p, d->signal_total, sizeof(rev_signal_rec), _Alignof(rev_signal_rec));
	const dd_span functions_ref = dd_pack_array(p, d->function_total, sizeof(rev_function_rec),
	                                            _Alignof(rev_function_rec));
	const dd_span deps_ref = dd_pack_array(p, d->dep_total, sizeof(rev_dep_rec), _Alignof(rev_dep_rec));
	const dd_span by_path_ref = dd_pack_array(p, m->count, sizeof(uint32_t), _Alignof(uint32_t));
	rev_header* h = (rev_header*)dd_packer_at(p, head_ref);
	rev_entry_rec* entries = (rev_entry_rec*)dd_packer_records(p, entries_ref);
	rev_signal_rec* signals = (rev_signal_rec*)dd_packer_records(p, signals_ref);
	rev_function_rec* functions = (rev_function_rec*)dd_packer_records(p, functions_ref);
	rev_dep_rec* deps = (rev_dep_rec*)dd_packer_records(p, deps_ref);
	uint32_t* by_path = (uint32_t*)dd_packer_records(p, by_path_ref);
	uint32_t signal_at = 0;
	uint32_t function_at = 0;
	uint32_t dep_at = 0;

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
		r.priority = e->priority;
		r.worst = (int32_t)e->worst;
		r.warnings = e->warnings;
		r.cautions = e->cautions;
		r.added_lines = e->added_lines;
		r.removed_lines = e->removed_lines;
		r.complexity_delta = e->complexity_delta;
		r.signal_first = signal_at;
		r.signal_count = (uint32_t)e->signal_count;
		r.function_first = function_at;
		r.function_count = (uint32_t)e->function_count;
		r.dep_first = dep_at;
		r.dep_count = (uint32_t)e->dep_count;
		if (entries != NULL)
		{
			entries[i] = r;
		}

		for (size_t s = 0; s < e->signal_count; ++s)
		{
			const rt_signal* sig = &e->signals[s];
			rev_signal_rec sr;
			memset(&sr, 0, sizeof sr);
			sr.kind = (int32_t)sig->kind;
			sr.level = (int32_t)sig->level;
			sr.line = sig->line;
			sr.other_line = sig->other_line;
			sr.symbol = dd_pack_string(p, sig->symbol);
			sr.message = dd_pack_string(p, sig->message);
			sr.evidence = dd_pack_string(p, sig->evidence);
			sr.other_path = dd_pack_string(p, sig->other_path);
			if (signals != NULL)
			{
				signals[signal_at] = sr;
			}
			signal_at += 1;
		}
		for (size_t f = 0; f < e->function_count; ++f)
		{
			const rt_function_change* fc = &e->functions[f];
			rev_function_rec fr;
			memset(&fr, 0, sizeof fr);
			fr.name = dd_pack_string(p, fc->name);
			fr.scope = dd_pack_string(p, fc->scope);
			fr.line = fc->line;
			fr.end_line = fc->end_line;
			fr.old_complexity = fc->old_complexity;
			fr.new_complexity = fc->new_complexity;
			fr.old_nesting = fc->old_nesting;
			fr.new_nesting = fc->new_nesting;
			fr.old_lines = fc->old_lines;
			fr.new_lines = fc->new_lines;
			if (functions != NULL)
			{
				functions[function_at] = fr;
			}
			function_at += 1;
		}
		for (size_t j = 0; j < e->dep_count; ++j)
		{
			const rev_dep* dep = &e->deps[j];
			rev_dep_rec dr;
			memset(&dr, 0, sizeof dr);
			dr.key = dd_pack_string(p, dep->key);
			dr.name = dd_pack_string(p, dep->name);
			dr.version = dd_pack_string(p, dep->version);
			dr.ecosystem = (int32_t)dep->eco;
			dr.line = dep->line;
			dr.has_verdict = dep->has_verdict ? 1u : 0u;
			if (deps != NULL)
			{
				deps[dep_at] = dr;
			}
			dep_at += 1;
		}
	}
	for (size_t k = 0; by_path != NULL && k < m->count; ++k)
	{
		by_path[k] = d->by_path[k];
	}
	if (h != NULL)
	{
		h->entries = entries_ref;
		h->signals = signals_ref;
		h->functions = functions_ref;
		h->deps = deps_ref;
		h->by_path = by_path_ref;
		h->entry_count = (uint32_t)m->count;
		h->signal_count = signal_at;
		h->function_count = function_at;
		h->dep_count = dep_at;
		h->checkpoint_time = m->checkpoint_time;
		h->since_checkpoint = m->since_checkpoint ? 1u : 0u;
		h->added = m->added;
		h->removed = m->removed;
		h->complexity_delta = m->complexity_delta;
		h->warnings = m->warnings;
		h->cautions = m->cautions;
	}
}

dd_status rev_model_pack(const rev_model* model, dd_arena* scratch, const dd_block** out)
{
	*out = NULL;
	rev_draft d;
	memset(&d, 0, sizeof d);
	d.model = model;
	for (size_t i = 0; i < model->count; ++i)
	{
		d.signal_total += model->entries[i].signal_count;
		d.function_total += model->entries[i].function_count;
		d.dep_total += model->entries[i].dep_count;
	}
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

const rev_signal_rec* rev_signals_of(const dd_block* model, size_t* count)
{
	*count = 0;
	if (model == NULL)
	{
		return NULL;
	}
	const rev_header* h = (const rev_header*)model;
	return (const rev_signal_rec*)dd_block_array(model, h->signals, sizeof(rev_signal_rec), _Alignof(rev_signal_rec),
	                                             count);
}

const rev_function_rec* rev_functions_of(const dd_block* model, size_t* count)
{
	*count = 0;
	if (model == NULL)
	{
		return NULL;
	}
	const rev_header* h = (const rev_header*)model;
	return (const rev_function_rec*)dd_block_array(model, h->functions, sizeof(rev_function_rec),
	                                               _Alignof(rev_function_rec), count);
}

const rev_dep_rec* rev_deps_of(const dd_block* model, size_t* count)
{
	*count = 0;
	if (model == NULL)
	{
		return NULL;
	}
	const rev_header* h = (const rev_header*)model;
	return (const rev_dep_rec*)dd_block_array(model, h->deps, sizeof(rev_dep_rec), _Alignof(rev_dep_rec), count);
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
// The prompt (review_model.cpp's make_prompt)

static const size_t rev_prompt_findings_max = 60;

// The findings to write, in order: warnings then cautions, each in model order, those in files not marked reviewed.
static size_t rev_count_findings(const rev_entry_rec* entries, size_t entry_count, const bool* reviewed,
                                 const rev_signal_rec* signals, rt_signal_level level)
{
	size_t total = 0;
	for (size_t i = 0; i < entry_count; ++i)
	{
		if (reviewed != NULL && reviewed[i])
		{
			continue;
		}
		for (size_t s = 0; s < entries[i].signal_count; ++s)
		{
			if (signals[entries[i].signal_first + s].level == (int32_t)level)
			{
				total += 1;
			}
		}
	}
	return total;
}

dd_status rev_prompt_write(const dd_block* model, const rt_note* notes, size_t note_count, dd_string baseline,
                           const bool* reviewed, dd_arena* arena, dd_string* out)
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

	size_t entry_count = 0;
	const rev_entry_rec* entries = rev_entries_of(model, &entry_count);
	size_t signal_count = 0;
	const rev_signal_rec* signals = rev_signals_of(model, &signal_count);
	(void)signal_count;
	const size_t total = rev_count_findings(entries, entry_count, reviewed, signals, RT_SIGNAL_WARNING) +
	                     rev_count_findings(entries, entry_count, reviewed, signals, RT_SIGNAL_CAUTION);
	if (total > 0)
	{
		rev_text_cstr(&t, note_count == 0 ? "Please look at what an automated review found:\n\n"
		                                  : "An automated review also found:\n\n");
		size_t written = 0;
		const rt_signal_level levels[2] = {RT_SIGNAL_WARNING, RT_SIGNAL_CAUTION};
		for (size_t pass = 0; pass < 2; ++pass)
		{
			for (size_t i = 0; i < entry_count; ++i)
			{
				if (reviewed != NULL && reviewed[i])
				{
					continue;
				}
				const rev_entry_rec* e = &entries[i];
				for (size_t s = 0; s < e->signal_count; ++s)
				{
					const rev_signal_rec* sig = &signals[e->signal_first + s];
					if (sig->level != (int32_t)levels[pass] || written == rev_prompt_findings_max)
					{
						continue;
					}
					written += 1;
					rev_text_cstr(&t, "- ");
					rev_text_add(&t, dd_block_string(model, e->rel_path));
					if (sig->line >= 0)
					{
						rev_text_cstr(&t, ":");
						rev_text_int(&t, (int64_t)sig->line + 1);
					}
					rev_text_cstr(&t, " [");
					rev_text_add(&t, rt_signal_kind_name((rt_signal_kind)sig->kind));
					rev_text_cstr(&t, "] ");
					rev_text_add(&t, dd_block_string(model, sig->message));
					const dd_string evidence = dd_block_string(model, sig->evidence);
					if (evidence.len > 0)
					{
						rev_text_cstr(&t, ": `");
						rev_text_add(&t, evidence);
						rev_text_cstr(&t, "`");
					}
					rev_text_cstr(&t, "\n");
				}
			}
		}
		if (total > rev_prompt_findings_max)
		{
			rev_text_cstr(&t, "- and ");
			rev_text_int(&t, (int64_t)(total - rev_prompt_findings_max));
			rev_text_cstr(&t, " more\n");
		}
		rev_text_cstr(&t, "\n");
	}
	if (note_count == 0 && total == 0)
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
