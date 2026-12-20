// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The change-wide checks of the review signals (review_signals.cpp's clone_finder, find_moved_tests,
// find_untested and find_unresolved_imports): what the change copied or moved, what it moved between tests, what no test
// names, and which imports do not resolve. They read the texts the per-file analysis scanned, and the workspace through
// the queries; a workspace text is scanned once and kept for the analysis.

#include "rt_sig_internal.h"

#include "libdesktop/text/compare.h"

#include <string.h>

enum
{
	RT_SIG_CLONE_MAX_FILE_BYTES = 8 * 1024 * 1024,
	RT_SIG_CLONE_MAX_CANDIDATES = 16,
	RT_SIG_CLONE_MAX_MOVE_CANDIDATES = 64,
	RT_SIG_CLONE_MAX_NAMES = 20,
	RT_SIG_CLONE_MAX_UNTESTED_ASKS = 20,
};

// A removed significant line of a baseline, by hash: the file and its index in that file's removed list.
typedef struct clone_removed
{
	uint64_t hash;
	uint32_t file;
	uint32_t index;
} clone_removed;

// A workspace file a copy may come from: its path, its input when the change holds it, its scan and its significant lines.
typedef struct clone_other
{
	dd_string path;
	int32_t input;
	rt_sig_scanned scan;
	rt_sig_array sig;
} clone_other;

// A needle the workspace was asked about, and the paths that contain it.
typedef struct clone_asked
{
	dd_string needle;
	dd_view_string paths;
} clone_asked;

// A candidate import path: the folder it is relative to and the name as written.
typedef struct clone_candidate
{
	dd_string folder;
	dd_string rel;
} clone_candidate;

typedef struct clone_ctx
{
	rt_sig_file* files;
	size_t count;
	const rt_signal_queries* q;
	dd_arena* arena;
	size_t min_lines;
	size_t queries;
	size_t max_queries;
	rt_sig_array removed; // clone_removed, by hash
	rt_sig_array others;  // clone_other
	rt_sig_array asked;   // clone_asked
} clone_ctx;

static bool clone_removed_before(const void* a, const void* b)
{
	return ((const clone_removed*)a)->hash < ((const clone_removed*)b)->hash;
}

static bool clone_same_line(const rt_sig_sigline* a, const rt_sig_sigline* b)
{
	return a->hash == b->hash && rt_sig_normal_equal(a->text, b->text);
}

static dd_status clone_emit(clone_ctx* c, size_t file, rt_signal_kind kind, rt_signal_level level, int32_t line,
                            dd_string message, dd_string evidence, dd_string other_path, int32_t other_line)
{
	rt_signal s;
	s.kind = kind;
	s.level = level;
	s.line = line;
	s.other_line = other_line;
	s.symbol = (dd_string){0};
	s.message = message;
	s.evidence = rt_sig_clip(c->arena, evidence, RT_SIGNAL_EVIDENCE_MAX);
	s.other_path = other_path;
	return rt_sig_array_push(c->arena, &c->files[file].signals, &s) ? DD_OK : DD_NO_MEMORY;
}

static dd_string clone_counted(dd_arena* arena, size_t n, dd_string noun)
{
	rt_sig_text t;
	rt_sig_text_begin(&t, arena);
	rt_sig_text_counted(&t, n, noun);
	return rt_sig_text_end(&t);
}

// The workspace file a path names, scanned once: the change's own input when it holds the path, else the text read from
// the workspace.
static dd_status clone_load_other(clone_ctx* c, dd_string path, size_t* index)
{
	const clone_other* known = (const clone_other*)c->others.items;
	for (size_t i = 0; i < c->others.len; ++i)
	{
		if (rt_sig_equal(known[i].path, path))
		{
			*index = i;
			return DD_OK;
		}
	}
	clone_other o;
	o.path = path;
	o.input = -1;
	for (size_t i = 0; i < c->count && o.input < 0; ++i)
	{
		if (rt_sig_equal(c->files[i].in->path, path))
		{
			o.input = (int32_t)i;
		}
	}
	if (o.input >= 0)
	{
		o.scan = c->files[(size_t)o.input].cur;
	}
	else
	{
		dd_string text = {0};
		if (c->q != NULL && c->q->read_file != NULL)
		{
			dd_string read = {0};
			if (c->q->read_file(c->q->ctx, path, c->arena, &read) && read.len <= RT_SIG_CLONE_MAX_FILE_BYTES)
			{
				text = read;
			}
		}
		const dd_status st = rt_sig_scan(text, rt_sig_kind_of(path).dia, c->arena, c->files[0].work, &o.scan);
		if (st != DD_OK)
		{
			return st;
		}
	}
	const dd_status sig = rt_sig_significant_lines(&o.scan, c->arena, &o.sig);
	if (sig != DD_OK || !rt_sig_array_push(c->arena, &c->others, &o))
	{
		return DD_NO_MEMORY;
	}
	*index = c->others.len - 1;
	return DD_OK;
}

// The paths of the workspace that contain a needle, asked once per needle.
static dd_status clone_containing(clone_ctx* c, dd_string needle, dd_view_string* out)
{
	const clone_asked* known = (const clone_asked*)c->asked.items;
	for (size_t i = 0; i < c->asked.len; ++i)
	{
		if (rt_sig_equal(known[i].needle, needle))
		{
			*out = known[i].paths;
			return DD_OK;
		}
	}
	++c->queries;
	dd_view_string paths = ld_view_string_make(NULL, 0);
	if (c->q->files_containing(c->q->ctx, needle, c->arena, &paths) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	clone_asked a;
	a.needle = needle;
	a.paths = paths;
	if (!rt_sig_array_push(c->arena, &c->asked, &a))
	{
		return DD_NO_MEMORY;
	}
	*out = paths;
	return DD_OK;
}

// Lines of the change's run [r0, r1) that the baseline removed elsewhere, in the same order: a move.
static dd_status clone_find_moves(clone_ctx* c, size_t i, const rt_sig_sigline* sig, size_t r0, size_t r1,
                                  uint8_t* covered)
{
	const clone_removed* removed = (const clone_removed*)c->removed.items;
	const rt_sig_file* here = &c->files[i];
	for (size_t a = r0; a < r1;)
	{
		size_t best_len = 0;
		size_t best_file = 0;
		size_t best_index = 0;
		bool have = false;
		size_t lo = 0;
		size_t hi = c->removed.len;
		while (lo < hi)
		{
			const size_t mid = lo + (hi - lo) / 2;
			if (removed[mid].hash < sig[a].hash)
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		size_t tried = 0;
		for (size_t it = lo;
		     it < c->removed.len && removed[it].hash == sig[a].hash && tried < RT_SIG_CLONE_MAX_MOVE_CANDIDATES;
		     ++it, ++tried)
		{
			const size_t file = removed[it].file;
			const size_t index = removed[it].index;
			const rt_sig_file* from = &c->files[file];
			const rt_sig_sigline* rs = (const rt_sig_sigline*)from->removed_sig.items;
			if (file == i && from->base_gaps.p[rs[index].line] == here->cur_gaps.p[sig[a].line])
			{
				continue;
			}
			size_t len = 0;
			while (a + len < r1 && index + len < from->removed_sig.len && from->consumed.p[index + len] == 0 &&
			       (len == 0 || rs[index + len].rank == rs[index + len - 1].rank + 1) &&
			       clone_same_line(&sig[a + len], &rs[index + len]))
			{
				++len;
			}
			if (len > best_len)
			{
				best_len = len;
				best_file = file;
				best_index = index;
				have = true;
			}
		}
		if (!have || best_len < c->min_lines)
		{
			++a;
			continue;
		}
		const int32_t extent = sig[a + best_len - 1].line - sig[a].line + 1;
		const dd_string path = c->files[best_file].in->path;
		rt_sig_text t;
		rt_sig_text_begin(&t, c->arena);
		rt_sig_text_counted(&t, (size_t)extent, dd_string_cstr("line"));
		if (best_file == i)
		{
			rt_sig_text_add(&t, dd_string_cstr(" moved within the file"));
		}
		else
		{
			rt_sig_text_add(&t, dd_string_cstr(" moved from "));
			rt_sig_text_add(&t, path);
		}
		const rt_sig_sigline* from_line = &((const rt_sig_sigline*)c->files[best_file].removed_sig.items)[best_index];
		const dd_status st = clone_emit(c, i, RT_SIG_CODE_MOVED, RT_SIGNAL_INFO, sig[a].line, rt_sig_text_end(&t),
		                                sig[a].text, path, from_line->line);
		if (st != DD_OK)
		{
			return st;
		}
		uint8_t* consumed = c->files[best_file].consumed.p;
		for (size_t k = 0; k < best_len; ++k)
		{
			consumed[best_index + k] = 1;
			covered[a + k] = 1;
		}
		a += best_len;
	}
	return DD_OK;
}

// The longest copy around line d of the stretch [s0, s1), emitted as a signal; found says whether there was one.
static dd_status clone_best_copy(clone_ctx* c, size_t i, const rt_sig_sigline* sig, size_t s0, size_t s1, size_t d,
                                 const uint8_t* covered, bool* found, size_t* out_start, size_t* out_end)
{
	size_t best_len = 0;
	size_t best_start = 0;
	dd_string best_path = {0};
	int32_t best_line = -1;
	bool have = false;
	dd_view_string paths = ld_view_string_make(NULL, 0);
	const dd_status qs = clone_containing(c, sig[d].text, &paths);
	if (qs != DD_OK)
	{
		return qs;
	}
	size_t candidates = 0;
	for (size_t pi = 0; pi < paths.len; ++pi)
	{
		if (++candidates > RT_SIG_CLONE_MAX_CANDIDATES)
		{
			break;
		}
		size_t oi = 0;
		const dd_status os = clone_load_other(c, paths.p[pi], &oi);
		if (os != DD_OK)
		{
			return os;
		}
		const clone_other* o = &((const clone_other*)c->others.items)[oi];
		const bool self = o->input == (int32_t)i;
		const rt_sig_sigline* osig = (const rt_sig_sigline*)o->sig.items;
		for (size_t q = 0; q < o->sig.len; ++q)
		{
			if ((self && osig[q].line == sig[d].line) || !clone_same_line(&osig[q], &sig[d]))
			{
				continue;
			}
			size_t back = 0;
			while (d - back > s0 && q > back && covered[d - back - 1] == 0 &&
			       clone_same_line(&sig[d - back - 1], &osig[q - back - 1]))
			{
				++back;
			}
			size_t ahead = 1;
			while (d + ahead < s1 && q + ahead < o->sig.len && covered[d + ahead] == 0 &&
			       clone_same_line(&sig[d + ahead], &osig[q + ahead]))
			{
				++ahead;
			}
			const size_t len = back + ahead;
			if (len < c->min_lines || len <= best_len)
			{
				continue;
			}
			const int32_t other_first = osig[q - back].line;
			const int32_t other_last = osig[q + ahead - 1].line;
			const int32_t here_first = sig[d - back].line;
			const int32_t here_last = sig[d + ahead - 1].line;
			if (self && other_first <= here_last && here_first <= other_last)
			{
				continue;
			}
			if (o->input >= 0)
			{
				const rt_sig_file* from = &c->files[(size_t)o->input];
				bool pasted = true;
				for (int32_t k = other_first; k <= other_last && pasted; ++k)
				{
					pasted = from->added.p[(size_t)k] != 0;
				}
				const bool in_order = o->input < (int32_t)i || (o->input == (int32_t)i && other_last < here_first);
				if (pasted && !in_order)
				{
					continue;
				}
			}
			best_len = len;
			best_start = d - back;
			best_path = o->path;
			best_line = other_first;
			have = true;
		}
	}
	if (!have)
	{
		*found = false;
		return DD_OK;
	}
	const int32_t extent = sig[best_start + best_len - 1].line - sig[best_start].line + 1;
	const bool same_file = rt_sig_equal(best_path, c->files[i].in->path);
	rt_sig_text t;
	rt_sig_text_begin(&t, c->arena);
	rt_sig_text_counted(&t, (size_t)extent, dd_string_cstr("line"));
	if (same_file)
	{
		rt_sig_text_add(&t, dd_string_cstr(" repeat code from line "));
		rt_sig_text_int(&t, (int64_t)best_line + 1);
	}
	else
	{
		rt_sig_text_add(&t, dd_string_cstr(" copied from "));
		rt_sig_text_add(&t, best_path);
	}
	const dd_status st = clone_emit(c, i, RT_SIG_CODE_COPIED, RT_SIGNAL_CAUTION, sig[best_start].line,
	                                rt_sig_text_end(&t), sig[d].text, best_path, best_line);
	if (st != DD_OK)
	{
		return st;
	}
	*found = true;
	*out_start = best_start;
	*out_end = best_start + best_len;
	return DD_OK;
}

static dd_status clone_find_copies(clone_ctx* c, size_t i, const rt_sig_sigline* sig, size_t r0, size_t r1,
                                   uint8_t* covered)
{
	if (c->q == NULL || c->q->files_containing == NULL || c->q->read_file == NULL)
	{
		return DD_OK;
	}
	for (size_t s0 = r0; s0 < r1;)
	{
		if (covered[s0] != 0)
		{
			++s0;
			continue;
		}
		size_t s1 = s0;
		while (s1 < r1 && covered[s1] == 0)
		{
			++s1;
		}
		for (size_t pos = s0; s1 - pos >= c->min_lines && c->queries < c->max_queries;)
		{
			const size_t block_end = s1 < pos + 4 * c->min_lines ? s1 : pos + 4 * c->min_lines;
			size_t d = pos;
			for (size_t k = pos; k < block_end; ++k)
			{
				if (sig[k].text.len > sig[d].text.len)
				{
					d = k;
				}
			}
			bool found = false;
			size_t fs = 0;
			size_t fe = 0;
			const dd_status st = clone_best_copy(c, i, sig, s0, s1, d, covered, &found, &fs, &fe);
			if (st != DD_OK)
			{
				return st;
			}
			if (!found)
			{
				pos = block_end;
				continue;
			}
			for (size_t k = fs; k < fe; ++k)
			{
				covered[k] = 1;
			}
			pos = pos + 1 > fe ? pos + 1 : fe;
		}
		s0 = s1;
	}
	return DD_OK;
}

static dd_status clone_run(clone_ctx* c)
{
	for (size_t i = 0; i < c->count; ++i)
	{
		const rt_sig_file* f = &c->files[i];
		if (f->is_test || f->in->is_vendored || f->kind.lang == RT_LANG_NONE || f->cur.lines.len == 0)
		{
			continue;
		}
		rt_sig_array sig_list;
		dd_status st = rt_sig_significant_lines(&f->cur, c->arena, &sig_list);
		if (st != DD_OK)
		{
			return st;
		}
		const rt_sig_sigline* sig = (const rt_sig_sigline*)sig_list.items;
		const size_t n = sig_list.len;
		uint8_t* covered = n == 0 ? NULL : (uint8_t*)dd_arena_alloc(c->arena, n, 1);
		if (n != 0 && covered == NULL)
		{
			return DD_NO_MEMORY;
		}
		for (size_t r0 = 0; r0 < n;)
		{
			size_t r1 = r0;
			while (r1 < n && f->added.p[(size_t)sig[r1].line] != 0)
			{
				++r1;
			}
			if (r1 - r0 >= c->min_lines)
			{
				st = clone_find_moves(c, i, sig, r0, r1, covered);
				if (st == DD_OK)
				{
					st = clone_find_copies(c, i, sig, r0, r1, covered);
				}
				if (st != DD_OK)
				{
					return st;
				}
			}
			r0 = r1 == r0 ? r0 + 1 : r1;
		}
	}
	return DD_OK;
}

// Names too general for a test to mention by chance: entry points, framework hooks, constructors and operators.
static bool clone_generic_name(dd_string name, dd_string scope)
{
	static const dd_string names[] =
		{DD_STR("main"),        DD_STR("init"),    DD_STR("run"),         DD_STR("get"),     DD_STR("set"),
	     DD_STR("draw"),        DD_STR("update"),  DD_STR("render"),      DD_STR("paint"),   DD_STR("setup"),
	     DD_STR("teardown"),    DD_STR("dispose"), DD_STR("tostring"),    DD_STR("equals"),  DD_STR("hashcode"),
	     DD_STR("gethashcode"), DD_STR("clone"),   DD_STR("constructor"), DD_STR("default"), DD_STR("new"),
	     DD_STR("drop"),        DD_STR("from"),    DD_STR("into"),        DD_STR("begin"),   DD_STR("end"),
	     DD_STR("size"),        DD_STR("clear"),   DD_STR("reset"),       DD_STR("start"),   DD_STR("stop"),
	     DD_STR("close"),       DD_STR("open"),    DD_STR("load"),        DD_STR("save"),    DD_STR("show"),
	     DD_STR("hide"),        DD_STR("apply"),   DD_STR("handle"),      DD_STR("execute"), DD_STR("invoke"),
	     DD_STR("build"),       DD_STR("create"),  DD_STR("make"),        DD_STR("test"),    DD_STR("initialize")};
	if (name.len < 4 || rt_sig_starts_with(name, dd_string_cstr("operator")) || name.p[0] == '~' ||
	    (rt_sig_starts_with(name, dd_string_cstr("__")) && rt_sig_ends_with(name, dd_string_cstr("__"))))
	{
		return true;
	}
	dd_string owner = scope;
	for (size_t k = owner.len; k-- > 0;)
	{
		if (owner.p[k] == ':' || owner.p[k] == '.')
		{
			owner = rt_sig_sub(owner, k + 1, owner.len);
			break;
		}
	}
	if (rt_sig_equal(name, owner))
	{
		return true;
	}
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (rt_sig_iequal(name, names[i]))
		{
			return true;
		}
	}
	return false;
}

// Changed functions no test names: the most complex first, at most five, asking the workspace at most twenty times.
static dd_status clone_find_untested(clone_ctx* c)
{
	if (c->q == NULL || c->q->tests_referencing == NULL || !c->q->report_untested)
	{
		return DD_OK;
	}
	for (size_t i = 0; i < c->count; ++i)
	{
		rt_sig_file* f = &c->files[i];
		if (f->is_test || f->in->is_vendored || f->kind.lang == RT_LANG_NONE || f->in->is_deleted)
		{
			continue;
		}
		const rt_function_change* fl = (const rt_function_change*)f->functions.items;
		rt_sig_array cand;
		rt_sig_array_init(&cand, sizeof(const rt_function_change*), _Alignof(const rt_function_change*));
		for (size_t k = 0; k < f->functions.len; ++k)
		{
			const rt_function_change* fc = &fl[k];
			if (fc->new_complexity < 0 || clone_generic_name(fc->name, fc->scope))
			{
				continue;
			}
			bool named = false;
			const rt_function_change* const* have = (const rt_function_change* const*)cand.items;
			for (size_t q = 0; q < cand.len && !named; ++q)
			{
				named = rt_sig_equal(have[q]->name, fc->name);
			}
			if (!named && !rt_sig_array_push(c->arena, &cand, &fc))
			{
				return DD_NO_MEMORY;
			}
		}
		const rt_function_change** list = (const rt_function_change**)cand.items;
		for (size_t a = 1; a < cand.len; ++a)
		{
			const rt_function_change* key = list[a];
			size_t b = a;
			while (b > 0 && list[b - 1]->new_complexity < key->new_complexity)
			{
				list[b] = list[b - 1];
				--b;
			}
			list[b] = key;
		}
		int32_t reported = 0;
		size_t asked = 0;
		for (size_t k = 0; k < cand.len; ++k)
		{
			if (reported == 5 || asked++ == RT_SIG_CLONE_MAX_UNTESTED_ASKS)
			{
				break;
			}
			const rt_function_change* fc = list[k];
			if ((size_t)fc->line >= f->cur.lines.len)
			{
				continue;
			}
			dd_view_string paths = ld_view_string_make(NULL, 0);
			if (c->q->tests_referencing(c->q->ctx, fc->name, c->arena, &paths) != DD_OK)
			{
				return DD_NO_MEMORY;
			}
			if (paths.len > 0)
			{
				continue;
			}
			rt_sig_text t;
			rt_sig_text_begin(&t, c->arena);
			rt_sig_text_add(&t, dd_string_cstr("no test mentions "));
			rt_sig_text_add(&t, fc->name);
			rt_signal s;
			s.kind = RT_SIG_UNTESTED_CHANGE;
			s.level = RT_SIGNAL_INFO;
			s.line = fc->line;
			s.other_line = -1;
			s.symbol = fc->name;
			s.message = rt_sig_text_end(&t);
			s.evidence = rt_sig_clip(c->arena, rt_sig_line_text(&f->cur, (size_t)fc->line), RT_SIGNAL_EVIDENCE_MAX);
			s.other_path = (dd_string){0};
			if (!rt_sig_array_push(c->arena, &f->signals, &s))
			{
				return DD_NO_MEMORY;
			}
			++reported;
		}
	}
	return DD_OK;
}

// folder/rel with '.' and '..' resolved; not ok where the path climbs out of the workspace.
static dd_status clone_join_path(clone_ctx* c, dd_string folder, dd_string rel, dd_string* out, bool* ok)
{
	rt_sig_array parts;
	rt_sig_array_init(&parts, sizeof(dd_string), _Alignof(dd_string));
	*ok = true;
	const dd_string sources[2] = {folder, rel};
	for (size_t si = 0; si < 2 && *ok; ++si)
	{
		const dd_string src = sources[si];
		size_t pos = 0;
		while (pos <= src.len)
		{
			size_t end = pos;
			while (end < src.len && src.p[end] != '/' && src.p[end] != '\\')
			{
				++end;
			}
			const dd_string part = rt_sig_sub(src, pos, end);
			if (rt_sig_equal(part, dd_string_cstr("..")))
			{
				if (parts.len == 0)
				{
					*ok = false;
					break;
				}
				--parts.len;
			}
			else if (part.len != 0 && !rt_sig_equal(part, dd_string_cstr(".")))
			{
				if (!rt_sig_array_push(c->arena, &parts, &part))
				{
					return DD_NO_MEMORY;
				}
			}
			pos = end + 1;
		}
	}
	if (!*ok)
	{
		return DD_OK;
	}
	rt_sig_text t;
	rt_sig_text_begin(&t, c->arena);
	const dd_string* list = (const dd_string*)parts.items;
	for (size_t i = 0; i < parts.len; ++i)
	{
		if (i > 0)
		{
			rt_sig_text_add(&t, dd_string_cstr("/"));
		}
		rt_sig_text_add(&t, list[i]);
	}
	*out = rt_sig_text_end(&t);
	return DD_OK;
}

// Whether any candidate exists; where every candidate climbs out of the workspace, the answer is yes.
static dd_status clone_any_exists(clone_ctx* c, const rt_sig_array* candidates, bool* exists)
{
	bool known = false;
	const clone_candidate* list = (const clone_candidate*)candidates->items;
	*exists = false;
	for (size_t i = 0; i < candidates->len; ++i)
	{
		dd_string path = {0};
		bool ok = false;
		const dd_status st = clone_join_path(c, list[i].folder, list[i].rel, &path, &ok);
		if (st != DD_OK)
		{
			return st;
		}
		if (!ok)
		{
			continue;
		}
		known = true;
		if (c->q->file_exists(c->q->ctx, path))
		{
			*exists = true;
			return DD_OK;
		}
	}
	*exists = !known;
	return DD_OK;
}

static dd_status clone_add(clone_ctx* c, rt_sig_array* list, dd_string folder, dd_string rel)
{
	clone_candidate cand;
	cand.folder = folder;
	cand.rel = rel;
	return rt_sig_array_push(c->arena, list, &cand) ? DD_OK : DD_NO_MEMORY;
}

static dd_status clone_add_joined(clone_ctx* c, rt_sig_array* list, dd_string folder, dd_string a, dd_string b)
{
	rt_sig_text t;
	rt_sig_text_begin(&t, c->arena);
	rt_sig_text_add(&t, a);
	rt_sig_text_add(&t, b);
	return clone_add(c, list, folder, rt_sig_text_end(&t));
}

// The message of a C++ include, a JavaScript or TypeScript import, or a Python relative import that does not resolve; empty
// when it resolves or the line is not one of them.
static dd_status clone_unresolved_import(clone_ctx* c, const rt_sig_file* f, size_t li, rt_sig_dialect d,
                                         dd_string* message)
{
	*message = (dd_string){0};
	const dd_string folder = rt_sig_folder_of(f->in->path);
	const dd_string code = rt_sig_trim(rt_sig_code_line(&f->cur, li));
	rt_sig_array cands;
	rt_sig_array_init(&cands, sizeof(clone_candidate), _Alignof(clone_candidate));
	bool exists = false;
	dd_status st = DD_OK;
	if (d == RT_SIG_DIA_CPP)
	{
		if (!rt_sig_starts_with(code, dd_string_cstr("#")) ||
		    !rt_sig_starts_with(rt_sig_trim(rt_sig_sub(code, 1, code.len)), dd_string_cstr("include")))
		{
			return DD_OK;
		}
		const rt_sig_piece_view quoted = rt_sig_pieces_on(f->cur.strings, li);
		if (quoted.len == 0 || quoted.p[0].length == 0)
		{
			return DD_OK;
		}
		const dd_string name = rt_sig_piece_text(&f->cur, &quoted.p[0]);
		dd_string up = folder;
		st = clone_add(c, &cands, folder, name);
		for (;;)
		{
			if (st == DD_OK)
			{
				st = clone_add(c, &cands, up, name);
			}
			if (st == DD_OK)
			{
				st = clone_add_joined(c, &cands, up, dd_string_cstr("include/"), name);
			}
			if (st == DD_OK)
			{
				st = clone_add_joined(c, &cands, up, dd_string_cstr("src/"), name);
			}
			if (st != DD_OK || up.len == 0)
			{
				break;
			}
			up = rt_sig_folder_of(up);
		}
		if (st != DD_OK)
		{
			return st;
		}
		st = clone_any_exists(c, &cands, &exists);
		if (st == DD_OK && !exists)
		{
			rt_sig_text t;
			rt_sig_text_begin(&t, c->arena);
			rt_sig_text_add(&t, dd_string_cstr("include \""));
			rt_sig_text_add(&t, name);
			rt_sig_text_add(&t, dd_string_cstr("\""));
			*message = rt_sig_text_end(&t);
		}
		return st;
	}
	if (d == RT_SIG_DIA_JS)
	{
		const size_t base = rt_sig_line_offset(&f->cur, li);
		const dd_string line_code = rt_sig_code_line(&f->cur, li);
		static const dd_string extensions[] = {DD_STR(".ts"),  DD_STR(".tsx"), DD_STR(".js"),
		                                       DD_STR(".jsx"), DD_STR(".mjs"), DD_STR(".cjs")};
		static const dd_string pairs_js[] = {DD_STR(".js"), DD_STR(".js"), DD_STR(".jsx"), DD_STR(".mjs"),
		                                     DD_STR(".cjs")};
		static const dd_string pairs_ts[] = {DD_STR(".ts"), DD_STR(".tsx"), DD_STR(".tsx"), DD_STR(".mts"),
		                                     DD_STR(".cts")};
		const rt_sig_piece_view ps = rt_sig_pieces_on(f->cur.strings, li);
		for (size_t pi = 0; pi < ps.len && st == DD_OK; ++pi)
		{
			const dd_string spec = rt_sig_piece_text(&f->cur, &ps.p[pi]);
			if (!rt_sig_starts_with(spec, dd_string_cstr("./")) && !rt_sig_starts_with(spec, dd_string_cstr("../")) &&
			    !rt_sig_equal(spec, dd_string_cstr(".")) && !rt_sig_equal(spec, dd_string_cstr("..")))
			{
				continue;
			}
			const size_t opening = (size_t)ps.p[pi].begin - base;
			const dd_string before = rt_sig_trim(rt_sig_sub(line_code, 0, opening > 0 ? opening - 1 : 0));
			if (!rt_sig_ends_with_word(before, dd_string_cstr("from")) &&
			    !rt_sig_ends_with_word(before, dd_string_cstr("import")) &&
			    !rt_sig_ends_with(before, dd_string_cstr("require(")) &&
			    !rt_sig_ends_with(before, dd_string_cstr("import(")))
			{
				continue;
			}
			cands.len = 0;
			st = clone_add(c, &cands, folder, spec);
			for (size_t e = 0; e < sizeof extensions / sizeof extensions[0] && st == DD_OK; ++e)
			{
				st = clone_add_joined(c, &cands, folder, spec, extensions[e]);
				if (st == DD_OK)
				{
					st = clone_add_joined(c, &cands, folder, rt_sig_sub(spec, 0, spec.len), dd_string_cstr(""));
				}
				if (st == DD_OK)
				{
					rt_sig_text t;
					rt_sig_text_begin(&t, c->arena);
					rt_sig_text_add(&t, spec);
					rt_sig_text_add(&t, dd_string_cstr("/index"));
					rt_sig_text_add(&t, extensions[e]);
					st = clone_add(c, &cands, folder, rt_sig_text_end(&t));
				}
			}
			for (size_t pr = 0; pr < sizeof pairs_js / sizeof pairs_js[0] && st == DD_OK; ++pr)
			{
				if (rt_sig_ends_with(spec, pairs_js[pr]))
				{
					rt_sig_text t;
					rt_sig_text_begin(&t, c->arena);
					rt_sig_text_add(&t, rt_sig_sub(spec, 0, spec.len - pairs_js[pr].len));
					rt_sig_text_add(&t, pairs_ts[pr]);
					st = clone_add(c, &cands, folder, rt_sig_text_end(&t));
				}
			}
			if (st != DD_OK)
			{
				return st;
			}
			st = clone_any_exists(c, &cands, &exists);
			if (st == DD_OK && !exists)
			{
				rt_sig_text t;
				rt_sig_text_begin(&t, c->arena);
				rt_sig_text_add(&t, dd_string_cstr("import '"));
				rt_sig_text_add(&t, spec);
				rt_sig_text_add(&t, dd_string_cstr("'"));
				*message = rt_sig_text_end(&t);
				return DD_OK;
			}
		}
		return st;
	}
	if (d == RT_SIG_DIA_PYTHON && rt_sig_starts_with(code, dd_string_cstr("from .")))
	{
		const dd_string rest = rt_sig_sub(code, 5, code.len);
		size_t dots = 0;
		while (dots < rest.len && rest.p[dots] == '.')
		{
			++dots;
		}
		size_t end = dots;
		while (end < rest.len && (rt_sig_is_ident(rest.p[end]) || rest.p[end] == '.'))
		{
			++end;
		}
		rt_sig_text mt;
		rt_sig_text_begin(&mt, c->arena);
		const dd_string raw_module = rt_sig_sub(rest, dots, end);
		for (size_t k = 0; k < raw_module.len; ++k)
		{
			const uint8_t one = raw_module.p[k] == '.' ? (uint8_t)'/' : raw_module.p[k];
			rt_sig_text_add(&mt, ld_string_make(&one, 1));
		}
		const dd_string module = rt_sig_text_end(&mt);
		dd_string package = folder;
		for (size_t k = 1; k < dots; ++k)
		{
			if (package.len == 0)
			{
				return DD_OK;
			}
			package = rt_sig_folder_of(package);
		}
		if (module.len == 0)
		{
			const dd_string names = rt_sig_trim(rt_sig_sub(rest, end, rest.len));
			if (!rt_sig_starts_with(names, dd_string_cstr("import")))
			{
				return DD_OK;
			}
			const dd_string first = rt_sig_trim(rt_sig_sub(names, 6, names.len));
			size_t e = 0;
			while (e < first.len && rt_sig_is_ident(first.p[e]))
			{
				++e;
			}
			const dd_string id = rt_sig_sub(first, 0, e);
			st = clone_add_joined(c, &cands, package, id, dd_string_cstr(".py"));
			if (st == DD_OK)
			{
				st = clone_add_joined(c, &cands, package, id, dd_string_cstr("/__init__.py"));
			}
			if (st == DD_OK)
			{
				st = clone_add(c, &cands, package, dd_string_cstr("__init__.py"));
			}
		}
		else
		{
			st = clone_add_joined(c, &cands, package, module, dd_string_cstr(".py"));
			if (st == DD_OK)
			{
				st = clone_add_joined(c, &cands, package, module, dd_string_cstr("/__init__.py"));
			}
		}
		if (st != DD_OK)
		{
			return st;
		}
		st = clone_any_exists(c, &cands, &exists);
		if (st == DD_OK && !exists)
		{
			rt_sig_text t;
			rt_sig_text_begin(&t, c->arena);
			rt_sig_text_add(&t, dd_string_cstr("import "));
			rt_sig_text_add(&t, rt_sig_trim(rt_sig_sub(rest, 0, end)));
			*message = rt_sig_text_end(&t);
		}
	}
	return st;
}

static dd_status clone_find_unresolved(clone_ctx* c)
{
	if (c->q == NULL || c->q->file_exists == NULL)
	{
		return DD_OK;
	}
	for (size_t i = 0; i < c->count; ++i)
	{
		const rt_sig_file* f = &c->files[i];
		const rt_sig_dialect d = f->kind.dia;
		if (f->in->is_vendored || (d != RT_SIG_DIA_CPP && d != RT_SIG_DIA_JS && d != RT_SIG_DIA_PYTHON))
		{
			continue;
		}
		for (size_t li = 0; li < f->cur.lines.len; ++li)
		{
			if (f->added.p[li] == 0)
			{
				continue;
			}
			dd_string missing = {0};
			const dd_status st = clone_unresolved_import(c, f, li, d, &missing);
			if (st != DD_OK)
			{
				return st;
			}
			if (missing.len == 0)
			{
				continue;
			}
			rt_sig_text t;
			rt_sig_text_begin(&t, c->arena);
			rt_sig_text_add(&t, missing);
			rt_sig_text_add(&t, dd_string_cstr(" not found"));
			const dd_status es = clone_emit(c, i, RT_SIG_IMPORT_UNRESOLVED, RT_SIGNAL_CAUTION, (int32_t)li,
			                                rt_sig_text_end(&t), rt_sig_line_text(&f->cur, li), (dd_string){0}, -1);
			if (es != DD_OK)
			{
				return es;
			}
		}
	}
	return DD_OK;
}

// The names of the tests a change took out of a test file, as another file names them: the test macros' names, or, where a
// file has none, the functions it lost. Sorted and unique.
static dd_status clone_lost_test_names(clone_ctx* c, const rt_sig_file* f, rt_sig_array* names)
{
	rt_sig_array_init(names, sizeof(dd_string), _Alignof(dd_string));
	rt_sig_array base_units;
	rt_sig_array cur_units;
	dd_status st = rt_sig_test_units(&f->base, f->kind.dia, c->arena, &base_units);
	if (st != DD_OK)
	{
		return st;
	}
	st = rt_sig_test_units(&f->cur, f->kind.dia, c->arena, &cur_units);
	if (st != DD_OK)
	{
		return st;
	}
	rt_sig_array now;
	rt_sig_array_init(&now, sizeof(dd_string), _Alignof(dd_string));
	const rt_sig_test_unit* bu = (const rt_sig_test_unit*)base_units.items;
	const rt_sig_test_unit* cu = (const rt_sig_test_unit*)cur_units.items;
	if (base_units.len == 0 && cur_units.len == 0)
	{
		const rt_sig_function* cf = (const rt_sig_function*)f->cur_fns.items;
		for (size_t k = 0; k < f->cur_fns.len; ++k)
		{
			if (!rt_sig_array_push(c->arena, &now, &cf[k].name))
			{
				return DD_NO_MEMORY;
			}
		}
		const rt_sig_function* bf = (const rt_sig_function*)f->base_fns.items;
		for (size_t k = 0; k < f->base_fns.len; ++k)
		{
			const dd_string* seen = (const dd_string*)now.items;
			bool listed = false;
			for (size_t q = 0; q < now.len && !listed; ++q)
			{
				listed = rt_sig_equal(seen[q], bf[k].name);
			}
			if (bf[k].body && bf[k].end_line > bf[k].line && bf[k].name.len >= 6 && !listed &&
			    !rt_sig_array_push(c->arena, names, &bf[k].name))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	else
	{
		for (size_t k = 0; k < cur_units.len; ++k)
		{
			if (!rt_sig_array_push(c->arena, &now, &cu[k].name))
			{
				return DD_NO_MEMORY;
			}
		}
		for (size_t k = 0; k < base_units.len; ++k)
		{
			const dd_string* seen = (const dd_string*)now.items;
			bool listed = false;
			for (size_t q = 0; q < now.len && !listed; ++q)
			{
				listed = rt_sig_equal(seen[q], bu[k].name);
			}
			if (listed)
			{
				continue;
			}
			dd_string name = bu[k].name;
			for (size_t q = name.len; q-- > 0;)
			{
				if (name.p[q] == '.' || name.p[q] == ':')
				{
					name = rt_sig_sub(name, q + 1, name.len);
					break;
				}
			}
			if (!rt_sig_array_push(c->arena, names, &name))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	dd_string* list = (dd_string*)names->items;
	for (size_t a = 1; a < names->len; ++a)
	{
		const dd_string key = list[a];
		size_t b = a;
		while (b > 0 && txt_icmp(list[b - 1], key) > 0)
		{
			list[b] = list[b - 1];
			--b;
		}
		list[b] = key;
	}
	size_t w = 0;
	for (size_t r = 0; r < names->len; ++r)
	{
		if (list[r].len == 0 || (w > 0 && rt_sig_equal(list[w - 1], list[r])))
		{
			continue;
		}
		list[w++] = list[r];
	}
	names->len = w;
	return DD_OK;
}

// The test file a change moved a test's assertions to, by its added lines: the first file that adds a line keeps it.
static dd_status clone_moved_within(clone_ctx* c, size_t i, const rt_sig_array* added, bool* moved, dd_string* to,
                                    dd_string* what)
{
	*moved = false;
	const rt_sig_file* f = &c->files[i];
	const clone_removed* list = (const clone_removed*)added->items;
	size_t asserts = 0;
	rt_sig_array counts;
	rt_sig_array_init(&counts, sizeof(size_t) * 2, _Alignof(size_t));
	for (size_t li = 0; li < f->base.lines.len; ++li)
	{
		if (f->removed.p[li] == 0 || rt_sig_count_assertions(rt_sig_code_line(&f->base, li), f->kind.dia) == 0)
		{
			continue;
		}
		++asserts;
		const uint64_t h = rt_sig_normal_hash(rt_sig_trim(rt_sig_line_text(&f->base, li)));
		size_t target = c->count;
		for (size_t a = 0; a < added->len && target == c->count; ++a)
		{
			if (list[a].hash == h)
			{
				target = list[a].file;
				break;
			}
		}
		if (target == c->count || target == i)
		{
			continue;
		}
		size_t* pairs = (size_t*)counts.items;
		size_t k = 0;
		while (k < counts.len && pairs[k * 2] != target)
		{
			++k;
		}
		if (k == counts.len)
		{
			const size_t entry[2] = {target, 1};
			if (!rt_sig_array_push(c->arena, &counts, entry))
			{
				return DD_NO_MEMORY;
			}
		}
		else
		{
			++pairs[k * 2 + 1];
		}
	}
	size_t total = 0;
	size_t most_file = 0;
	size_t most_count = 0;
	const size_t* pairs = (const size_t*)counts.items;
	for (size_t k = 0; k < counts.len; ++k)
	{
		total += pairs[k * 2 + 1];
		if (k == 0 || pairs[k * 2 + 1] > most_count)
		{
			most_count = pairs[k * 2 + 1];
			most_file = pairs[k * 2];
		}
	}
	if (asserts == 0 || counts.len == 0 || total * 5 < asserts * 3)
	{
		return DD_OK;
	}
	*to = c->files[most_file].in->path;
	*what = clone_counted(c->arena, total, dd_string_cstr("assertion"));
	*moved = true;
	return DD_OK;
}

// The test file that names most of the tests a file lost, when a test file elsewhere in the workspace holds them.
static dd_status clone_moved_elsewhere(clone_ctx* c, size_t i, bool* moved, dd_string* to, dd_string* what)
{
	*moved = false;
	const rt_sig_file* f = &c->files[i];
	rt_sig_array names;
	dd_status st = clone_lost_test_names(c, f, &names);
	if (st != DD_OK || names.len == 0)
	{
		return st;
	}
	const size_t total_names = names.len > RT_SIG_CLONE_MAX_NAMES ? RT_SIG_CLONE_MAX_NAMES : names.len;
	const dd_string* name_list = (const dd_string*)names.items;
	rt_sig_text ot;
	rt_sig_text_begin(&ot, c->arena);
	rt_sig_text_add(&ot, dd_string_cstr("/"));
	rt_sig_text_add(&ot, f->in->path);
	const dd_string own_suffix = rt_sig_text_end(&ot);
	rt_sig_array found_paths;
	rt_sig_array found_counts;
	rt_sig_array_init(&found_paths, sizeof(dd_string), _Alignof(dd_string));
	rt_sig_array_init(&found_counts, sizeof(size_t), _Alignof(size_t));
	size_t found = 0;
	for (size_t n = 0; n < total_names; ++n)
	{
		dd_view_string paths = ld_view_string_make(NULL, 0);
		if (c->q->tests_referencing(c->q->ctx, name_list[n], c->arena, &paths) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		for (size_t p = 0; p < paths.len; ++p)
		{
			const dd_string path = paths.p[p];
			if (rt_sig_equal(path, f->in->path) || rt_sig_ends_with(path, own_suffix))
			{
				continue;
			}
			const dd_string* plist = (const dd_string*)found_paths.items;
			size_t k = 0;
			while (k < found_paths.len && !rt_sig_equal(plist[k], path))
			{
				++k;
			}
			if (k == found_paths.len)
			{
				if (!rt_sig_array_push(c->arena, &found_paths, &path))
				{
					return DD_NO_MEMORY;
				}
				const size_t one = 1;
				if (!rt_sig_array_push(c->arena, &found_counts, &one))
				{
					return DD_NO_MEMORY;
				}
			}
			else
			{
				++((size_t*)found_counts.items)[k];
			}
			++found;
			break;
		}
	}
	if (found_paths.len == 0 || found * 5 < total_names * 3)
	{
		return DD_OK;
	}
	const dd_string* plist = (const dd_string*)found_paths.items;
	const size_t* cl = (const size_t*)found_counts.items;
	size_t best = 0;
	for (size_t k = 1; k < found_paths.len; ++k)
	{
		if (cl[k] > cl[best])
		{
			best = k;
		}
	}
	*to = plist[best];
	*what = clone_counted(c->arena, found, dd_string_cstr("test"));
	*moved = true;
	return DD_OK;
}

// Tests the change took out of one file and put in another have moved, not gone: their signals become one code_moved.
static dd_status clone_find_moved_tests(clone_ctx* c)
{
	rt_sig_array added;
	rt_sig_array_init(&added, sizeof(clone_removed), _Alignof(clone_removed));
	for (size_t j = 0; j < c->count; ++j)
	{
		const rt_sig_file* f = &c->files[j];
		if (!f->is_test || f->in->is_deleted)
		{
			continue;
		}
		for (size_t li = 0; li < f->cur.lines.len; ++li)
		{
			if (f->added.p[li] == 0 || !rt_sig_is_significant(&f->cur, li))
			{
				continue;
			}
			bool already = false;
			const clone_removed* list = (const clone_removed*)added.items;
			const uint64_t h = rt_sig_normal_hash(rt_sig_trim(rt_sig_line_text(&f->cur, li)));
			for (size_t a = 0; a < added.len && !already; ++a)
			{
				already = list[a].hash == h;
			}
			if (already)
			{
				continue;
			}
			clone_removed e;
			e.hash = h;
			e.file = (uint32_t)j;
			e.index = (uint32_t)li;
			if (!rt_sig_array_push(c->arena, &added, &e))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	for (size_t i = 0; i < c->count; ++i)
	{
		rt_sig_file* f = &c->files[i];
		if (!f->is_test)
		{
			continue;
		}
		const rt_signal* sigs = (const rt_signal*)f->signals.items;
		bool any_lost = false;
		for (size_t k = 0; k < f->signals.len && !any_lost; ++k)
		{
			any_lost = sigs[k].kind == RT_SIG_TEST_DELETED ||
			           (sigs[k].kind == RT_SIG_ASSERTIONS_REMOVED &&
			            rt_sig_find(sigs[k].message, dd_string_cstr(" removed"), 0) != SIZE_MAX);
		}
		if (!any_lost)
		{
			continue;
		}
		bool moved = false;
		dd_string to = {0};
		dd_string what = {0};
		dd_status st = clone_moved_within(c, i, &added, &moved, &to, &what);
		if (st == DD_OK && !moved && c->q != NULL && c->q->tests_referencing != NULL)
		{
			st = clone_moved_elsewhere(c, i, &moved, &to, &what);
		}
		if (st != DD_OK)
		{
			return st;
		}
		if (!moved)
		{
			continue;
		}
		rt_signal* kept = (rt_signal*)f->signals.items;
		size_t w = 0;
		for (size_t k = 0; k < f->signals.len; ++k)
		{
			const bool lost = kept[k].kind == RT_SIG_TEST_DELETED ||
			                  (kept[k].kind == RT_SIG_ASSERTIONS_REMOVED &&
			                   rt_sig_find(kept[k].message, dd_string_cstr(" removed"), 0) != SIZE_MAX);
			if (!lost)
			{
				kept[w++] = kept[k];
			}
		}
		f->signals.len = w;
		rt_sig_text t;
		rt_sig_text_begin(&t, c->arena);
		rt_sig_text_add(&t, what);
		rt_sig_text_add(&t, dd_string_cstr(" moved to "));
		rt_sig_text_add(&t, to);
		rt_signal s;
		s.kind = RT_SIG_CODE_MOVED;
		s.level = RT_SIGNAL_INFO;
		s.line = -1;
		s.other_line = -1;
		s.symbol = (dd_string){0};
		s.message = rt_sig_text_end(&t);
		s.evidence = (dd_string){0};
		s.other_path = to;
		if (!rt_sig_array_push(c->arena, &f->signals, &s))
		{
			return DD_NO_MEMORY;
		}
	}
	return DD_OK;
}

dd_status rt_sig_change_wide(rt_sig_file* files, size_t count, const rt_signal_queries* queries)
{
	if (count == 0)
	{
		return DD_OK;
	}
	for (size_t i = 0; i < count; ++i)
	{
		rt_sig_file* f = &files[i];
		rt_sig_array all;
		dd_status st = rt_sig_significant_lines(&f->base, f->arena, &all);
		if (st != DD_OK)
		{
			return st;
		}
		st = rt_sig_gaps_of(f->arena, ld_slice_u8_view(f->removed), &f->base_gaps);
		if (st != DD_OK)
		{
			return st;
		}
		st = rt_sig_gaps_of(f->arena, ld_slice_u8_view(f->added), &f->cur_gaps);
		if (st != DD_OK)
		{
			return st;
		}
		rt_sig_array_init(&f->removed_sig, sizeof(rt_sig_sigline), _Alignof(rt_sig_sigline));
		const rt_sig_sigline* sl = (const rt_sig_sigline*)all.items;
		for (size_t k = 0; k < all.len; ++k)
		{
			if (f->removed.p[(size_t)sl[k].line] == 0)
			{
				continue;
			}
			rt_sig_sigline e = sl[k];
			e.rank = (int32_t)k;
			if (!rt_sig_array_push(f->arena, &f->removed_sig, &e))
			{
				return DD_NO_MEMORY;
			}
		}
		f->consumed = ld_slice_u8_make(NULL, 0);
		if (f->removed_sig.len > 0)
		{
			uint8_t* used = (uint8_t*)dd_arena_alloc(f->arena, f->removed_sig.len, 1);
			if (used == NULL)
			{
				return DD_NO_MEMORY;
			}
			f->consumed = ld_slice_u8_make(used, f->removed_sig.len);
		}
	}
	clone_ctx c;
	c.files = files;
	c.count = count;
	c.q = queries;
	c.arena = files[0].arena;
	c.min_lines = 6;
	if (queries != NULL && queries->min_clone_lines > 0)
	{
		c.min_lines = (size_t)(queries->min_clone_lines < 2 ? 2 : queries->min_clone_lines);
	}
	c.queries = 0;
	c.max_queries = queries != NULL ? queries->max_clone_queries : 200;
	rt_sig_array_init(&c.removed, sizeof(clone_removed), _Alignof(clone_removed));
	rt_sig_array_init(&c.others, sizeof(clone_other), _Alignof(clone_other));
	rt_sig_array_init(&c.asked, sizeof(clone_asked), _Alignof(clone_asked));
	for (size_t i = 0; i < count; ++i)
	{
		const rt_sig_sigline* sl = (const rt_sig_sigline*)files[i].removed_sig.items;
		for (size_t k = 0; k < files[i].removed_sig.len; ++k)
		{
			clone_removed e;
			e.hash = sl[k].hash;
			e.file = (uint32_t)i;
			e.index = (uint32_t)k;
			if (!rt_sig_array_push(c.arena, &c.removed, &e))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	(void)rt_sig_stable_sort(c.arena, &c.removed, clone_removed_before);
	dd_status st = clone_run(&c);
	if (st == DD_OK)
	{
		st = clone_find_moved_tests(&c);
	}
	if (st == DD_OK)
	{
		st = clone_find_untested(&c);
	}
	if (st == DD_OK)
	{
		st = clone_find_unresolved(&c);
	}
	return st;
}
