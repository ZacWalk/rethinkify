// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The port of review_audit.cpp, and of app_review.cpp's print_review_audit with its git captures and its index of
// the workspace's tests.
#include "rt_audit.h"

#include "rt_alloc.h"
#include "rt_app.h"
#include "rt_cmake.h"
#include "rt_code.h"
#include "rt_deps.h"
#include "rt_git.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_seams.h"
#include "rt_sort.h"
#include "rt_trends.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/sys/time.h"
#include "libdesktop/text/json_write.h"

#include <stdio.h>
#include <string.h>

enum
{
	AUDIT_CHUNK = 256 * 1024,
	MAX_WARNINGS = 400,
	MAX_COMPLEX = 30,
	CAUTIONS_PER_KIND = 8,
	HASH_SHOWN = 9,
	TESTS_NAMED_MAX = 20,
	TEST_FILES_PER_REPOSITORY = 4000,
	TEST_IDENTIFIER_MIN = 6,
};

static const uint64_t TEST_BYTES_MAX = UINT64_C(256) * 1024 * 1024;
static const uint64_t TEST_FILE_BYTES_MAX = UINT64_C(2) * 1024 * 1024;
static const uint64_t FNV_OFFSET = UINT64_C(14695981039346656037);
static const uint64_t FNV_PRIME = UINT64_C(1099511628211);

rt_audit_limits rt_audit_default_limits(void)
{
	const rt_audit_limits lim = {30, 40, UINT64_C(512) * 1024};
	return lim;
}

// ---- Text built as it is written ----------------------------------------------------------------------------------------

// Text grown in an arena of its own, so each growth is in place; a refusal sticks and the result is DD_NO_MEMORY.
typedef struct audit_text
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
	bool failed;
} audit_text;

static void put(audit_text* t, const dd_string s)
{
	if (t->failed || s.len == 0)
	{
		return;
	}
	if (t->len + s.len > t->cap)
	{
		size_t cap = t->cap < 4096 ? 4096 : t->cap * 2;
		while (cap < t->len + s.len)
		{
			cap *= 2;
		}
		uint8_t* grown = dd_arena_grow(t->arena, t->p, t->cap, cap, 1);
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

static void put_cstr(audit_text* t, const char* s)
{
	put(t, dd_string_cstr(s));
}

static void put_byte(audit_text* t, const uint8_t c)
{
	put(t, dd_string_make(&c, 1));
}

static void put_u64(audit_text* t, const uint64_t n)
{
	char buf[32];
	const int32_t len = snprintf(buf, sizeof buf, "%" PRIu64, n);
	put(t, dd_string_make((const uint8_t*)buf, len > 0 ? (size_t)len : 0));
}

static void put_i64(audit_text* t, const int64_t n)
{
	char buf[32];
	const int32_t len = snprintf(buf, sizeof buf, "%" PRId64, n);
	put(t, dd_string_make((const uint8_t*)buf, len > 0 ? (size_t)len : 0));
}

// A line of a commit's subject or a finding's evidence, kept to one line of the report (one_line)
static void put_one_line(audit_text* t, const dd_string text, const size_t limit)
{
	size_t written = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (written >= limit)
		{
			put_cstr(t, "...");
			break;
		}
		const uint8_t c = text.p[i];
		put_byte(t, c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
		++written;
	}
}

static dd_status text_finish(const audit_text* t, dd_arena* arena, dd_string* out)
{
	*out = (dd_string){NULL, 0};
	if (t->failed)
	{
		return DD_NO_MEMORY;
	}
	if (t->len == 0)
	{
		return DD_OK;
	}
	*out = dd_arena_string(arena, dd_string_make(t->p, t->len));
	return out->p != NULL ? DD_OK : DD_NO_MEMORY;
}

static dd_string short_hash(const dd_string hash)
{
	return dd_string_make(hash.p, hash.len < HASH_SHOWN ? hash.len : HASH_SHOWN);
}

static dd_string level_name(const rt_signal_level level)
{
	if (level == RT_SIGNAL_WARNING)
	{
		return dd_string_cstr("warning");
	}
	return dd_string_cstr(level == RT_SIGNAL_CAUTION ? "caution" : "info");
}

static bool starts_with(const dd_string text, const dd_string prefix)
{
	return prefix.len <= text.len && (prefix.len == 0 || memcmp(text.p, prefix.p, prefix.len) == 0);
}

static int32_t compare_text(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int32_t c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	if (c != 0)
	{
		return c;
	}
	return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

// ---- The review over history (review_commits) ---------------------------------------------------------------------------

// The file's path in the repository's folder, with the host's separators (in_repository)
static dd_status in_repository(const dd_string repo, const dd_string rel, dd_arena* arena, dd_string* out)
{
	const uint8_t sep = rt_host_is_windows() ? '\\' : '/';
	const bool ends = repo.len > 0 && (repo.p[repo.len - 1] == '/' || repo.p[repo.len - 1] == '\\');
	const size_t len = repo.len + (ends ? 0 : 1) + rel.len;
	uint8_t* p = dd_arena_alloc_uninit(arena, len == 0 ? 1 : len, 1);
	if (p == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t at = 0;
	if (repo.len > 0)
	{
		memcpy(p, repo.p, repo.len);
		at = repo.len;
	}
	if (!ends)
	{
		p[at++] = sep;
	}
	for (size_t i = 0; i < rel.len; ++i)
	{
		p[at++] = rel.p[i] == '/' ? sep : rel.p[i];
	}
	*out = dd_string_make(p, len);
	return DD_OK;
}

static bool is_root(const rt_audit_context* ctx, const dd_string hash)
{
	if (ctx == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < ctx->roots.len; ++i)
	{
		const dd_string r = ctx->roots.p[i];
		if (r.len > 0 && (starts_with(r, hash) || starts_with(hash, r)))
		{
			return true;
		}
	}
	return false;
}

static dd_status reviews_push(rt_audit_reviews* reviews, dd_arena* arena, const rt_commit_review* r)
{
	if (reviews->len == reviews->cap)
	{
		const size_t cap = reviews->cap < 8 ? 8 : reviews->cap * 2;
		rt_commit_review* grown = dd_arena_grow(arena, reviews->p, reviews->cap * sizeof *grown, cap * sizeof *grown,
		                                        _Alignof(rt_commit_review));
		if (grown == NULL)
		{
			return DD_NO_MEMORY;
		}
		reviews->p = grown;
		reviews->cap = cap;
	}
	reviews->p[reviews->len++] = *r;
	return DD_OK;
}

dd_status rt_audit_review_commits(const dd_block* histories, const rt_git_repo_info* repo, rt_audit_read_fn* read,
                                  void* read_ctx, const rt_audit_limits* lim, const rt_audit_context* ctx,
                                  dd_arena* arena, rt_audit_reviews* reviews)
{
	const rt_audit_limits defaults = rt_audit_default_limits();
	if (lim == NULL)
	{
		lim = &defaults;
	}
	if (read == NULL || repo == NULL)
	{
		return DD_OK;
	}
	size_t commit_count = 0;
	const rt_git_commit* commits = rt_git_commits(histories, repo, &commit_count);
	size_t touch_count = 0;
	const rt_git_touch* touches = rt_git_touches(histories, repo, &touch_count);
	if (commits == NULL)
	{
		return DD_OK;
	}
	const size_t count = commit_count < lim->max_commits ? commit_count : lim->max_commits;
	const dd_string repo_path = dd_block_string(histories, repo->path);
	const dd_string repo_name = dd_block_string(histories, repo->name);
	const size_t per_commit = lim->max_files_per_commit;
	const rt_signal_limits signal_limits = rt_signal_default_limits();

	for (size_t ci = 0; ci < count; ++ci)
	{
		const rt_git_commit* c = &commits[ci];
		const dd_string hash = dd_block_string(histories, c->hash);
		if (hash.len == 0 || is_root(ctx, hash))
		{
			continue;
		}
		uint8_t* parent_bytes = dd_arena_alloc_uninit(arena, hash.len + 1, 1);
		rt_review_candidate* candidates = per_commit == 0 ? NULL
		                                                  : dd_arena_array(arena, per_commit, sizeof *candidates,
		                                                                   _Alignof(rt_review_candidate));
		if (parent_bytes == NULL || (per_commit != 0 && candidates == NULL))
		{
			return DD_NO_MEMORY;
		}
		memcpy(parent_bytes, hash.p, hash.len);
		parent_bytes[hash.len] = '^';
		const dd_string parent = dd_string_make(parent_bytes, hash.len + 1);

		size_t n = 0;
		for (uint32_t ti = 0; ti < c->touch_count && n < per_commit; ++ti)
		{
			if ((size_t)c->first_touch + ti >= touch_count)
			{
				break;
			}
			const rt_git_touch* t = &touches[c->first_touch + ti];
			const dd_string rel = rt_git_path_at(histories, repo, t->path);
			const dd_string name = rt_path_leaf(rel);
			// Code and the manifests a dependency is added in; a binary file's counts, or a mode changed alone, have no
			// lines on either side
			if (rt_code_language_of(rel) == RT_LANG_NONE && !rt_deps_is_manifest(name))
			{
				continue;
			}
			if (t->added == 0 && t->removed == 0)
			{
				continue;
			}

			dd_string after = {NULL, 0};
			dd_string before = {NULL, 0};
			bool after_large = false;
			bool before_large = false;
			const bool has_after = read(read_ctx, hash, rel, lim->max_file_bytes, arena, &after, &after_large);
			const bool has_before = read(read_ctx, parent, rel, lim->max_file_bytes, arena, &before, &before_large);
			// A side git does not give is the file's absence only where numstat counts no lines on it
			if (!has_after && t->added > 0)
			{
				continue;
			}
			if (!has_before && t->removed > 0)
			{
				continue;
			}
			rt_review_candidate* cand = &candidates[n];
			memset(cand, 0, sizeof *cand);
			const dd_status joined = in_repository(repo_path, rel, arena, &cand->path);
			if (joined != DD_OK)
			{
				return joined;
			}
			cand->rel_path = rel;
			cand->repo_name = repo_name;
			cand->code = !has_before ? 'A' : !has_after ? 'D' : 'M';
			cand->too_large = (has_after && (after_large || after.len > lim->max_file_bytes)) ||
			                  (has_before && (before_large || before.len > lim->max_file_bytes));
			if (!cand->too_large)
			{
				cand->has_baseline = has_before;
				cand->baseline = before;
				cand->has_current = has_after;
				cand->current = after;
			}
			++n;
		}
		if (n == 0)
		{
			continue;
		}

		rt_signal_queries queries;
		memset(&queries, 0, sizeof queries);
		queries.ctx = ctx != NULL ? ctx->tests_ctx : NULL;
		queries.tests_referencing = ctx != NULL ? ctx->tests_referencing : NULL;
		queries.report_untested = false;
		queries.min_clone_lines = 6;
		queries.max_clone_queries = 200;

		rev_build_args args;
		memset(&args, 0, sizeof args);
		args.candidates = candidates;
		args.candidate_count = n;
		args.queries = &queries;
		args.limits = &signal_limits;
		args.today = rt_code_today_day();

		rt_commit_review r;
		memset(&r, 0, sizeof r);
		r.repository = repo_name;
		r.hash = hash;
		r.author = dd_block_string(histories, c->author);
		r.subject = dd_block_string(histories, c->subject);
		r.day = c->day;
		const dd_status built = rev_model_build(&args, arena, &r.result);
		if (built != DD_OK)
		{
			return built;
		}
		const dd_status pushed = reviews_push(reviews, arena, &r);
		if (pushed != DD_OK)
		{
			return pushed;
		}
	}
	return DD_OK;
}

// ---- The report (audit_markdown) ----------------------------------------------------------------------------------------

// A finding, with the commit and file it is in
typedef struct located
{
	const rt_commit_review* commit;
	const rev_entry* file;
	const rt_signal* found;
} located;

typedef struct kind_tally
{
	rt_signal_kind kind;
	dd_string name;
	uint64_t levels[RT_SIGNAL_LEVEL_COUNT];
	uint64_t commits;
	const rt_commit_review* last_commit;
	bool seen;
} kind_tally;

typedef struct complex_item
{
	int32_t complexity;
	const located* at;
} complex_item;

static int32_t kind_name_compare(const void* a, const void* b)
{
	return compare_text(((const kind_tally*)a)->name, ((const kind_tally*)b)->name);
}

static uint64_t kind_weight(const kind_tally* t)
{
	return t->levels[RT_SIGNAL_WARNING] * 1000000 + t->levels[RT_SIGNAL_CAUTION] * 1000 + t->levels[RT_SIGNAL_INFO];
}

static int32_t kind_weight_compare(const void* a, const void* b)
{
	const uint64_t wa = kind_weight(a);
	const uint64_t wb = kind_weight(b);
	return wa > wb ? -1 : wa < wb ? 1 : 0;
}

static int32_t complex_compare(const void* a, const void* b)
{
	const int32_t ca = ((const complex_item*)a)->complexity;
	const int32_t cb = ((const complex_item*)b)->complexity;
	return ca > cb ? -1 : ca < cb ? 1 : 0;
}

static void put_describe(audit_text* t, const located* l)
{
	put_byte(t, '`');
	put(t, l->file->rel_path);
	if (l->found->line >= 0)
	{
		put_byte(t, ':');
		put_i64(t, (int64_t)l->found->line + 1);
	}
	put_cstr(t, "` ");
	put(t, rt_signal_kind_name(l->found->kind));
	put_cstr(t, ": ");
	put_one_line(t, l->found->message, 160);
	if (l->found->evidence.len > 0)
	{
		put_cstr(t, " - `");
		put_one_line(t, l->found->evidence, 100);
		put_byte(t, '`');
	}
}

static void put_commit_ref(audit_text* t, const rt_commit_review* commit)
{
	put_cstr(t, "- **");
	put(t, commit->repository);
	put_cstr(t, "** `");
	put(t, short_hash(commit->hash));
	put_cstr(t, "` ");
}

static bool is_complexity(const located* l)
{
	return l->found->kind == RT_SIG_COMPLEX_FUNCTION || l->found->kind == RT_SIG_COMPLEXITY_UP;
}

static bool listed_warning(const located* l)
{
	return l->found->level == RT_SIGNAL_WARNING && !is_complexity(l);
}

static int32_t complexity_after(const located* l)
{
	for (size_t i = 0; i < l->file->function_count; ++i)
	{
		const rt_function_change* f = &l->file->functions[i];
		if (f->line == l->found->line && dd_string_eq(f->name, l->found->symbol))
		{
			return f->new_complexity;
		}
	}
	return 0;
}

static void put_warnings(audit_text* t, const located* all, const size_t total, dd_arena* scratch)
{
	put_cstr(t, "\n## Warnings\n");
	size_t shown = 0;
	const rt_commit_review* last = NULL;
	for (size_t i = 0; i < total; ++i)
	{
		const located* l = &all[i];
		if (!listed_warning(l))
		{
			continue;
		}
		if (++shown > MAX_WARNINGS)
		{
			size_t listed = 0;
			for (size_t k = 0; k < total; ++k)
			{
				listed += listed_warning(&all[k]) ? 1 : 0;
			}
			put_cstr(t, "\n...and ");
			put_u64(t, listed - MAX_WARNINGS);
			put_cstr(t, " more\n");
			break;
		}
		if (l->commit != last)
		{
			last = l->commit;
			const dd_arena_mark mark = dd_arena_save(scratch);
			dd_string day = {NULL, 0};
			(void)rt_code_format_day((int32_t)l->commit->day, scratch, &day);
			put_cstr(t, "\n");
			put_commit_ref(t, l->commit);
			put(t, day);
			put_byte(t, ' ');
			put_one_line(t, l->commit->subject, 100);
			put_cstr(t, " (");
			put(t, l->commit->author);
			put_cstr(t, ")\n");
			dd_arena_restore(scratch, mark);
		}
		put_cstr(t, "  - ");
		put_describe(t, l);
		put_byte(t, '\n');
	}
	if (shown == 0)
	{
		put_cstr(t, "\nNone.\n");
	}
}

static dd_status put_complex(audit_text* t, const located* all, const size_t total, dd_arena* scratch)
{
	size_t n = 0;
	for (size_t i = 0; i < total; ++i)
	{
		n += all[i].found->level == RT_SIGNAL_WARNING && is_complexity(&all[i]) ? 1 : 0;
	}
	complex_item* items = n == 0 ? NULL : dd_arena_array(scratch, n, sizeof *items, _Alignof(complex_item));
	if (n != 0 && items == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t k = 0;
	for (size_t i = 0; i < total; ++i)
	{
		if (all[i].found->level == RT_SIGNAL_WARNING && is_complexity(&all[i]))
		{
			items[k].complexity = complexity_after(&all[i]);
			items[k].at = &all[i];
			++k;
		}
	}
	rt_sort(items, n, sizeof *items, complex_compare);
	put_cstr(t, "\n## The most complex functions written (");
	put_u64(t, n);
	put_cstr(t, " over twice the limit)\n\n");
	for (size_t i = 0; i < n && i < MAX_COMPLEX; ++i)
	{
		const located* l = items[i].at;
		put_commit_ref(t, l->commit);
		put_describe(t, l);
		put_byte(t, '\n');
	}
	if (n == 0)
	{
		put_cstr(t, "None.\n");
	}
	return DD_OK;
}

static bool seen_repository(const dd_string* seen, const size_t count, const dd_string name)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (dd_string_eq(seen[i], name))
		{
			return true;
		}
	}
	return false;
}

static bool seen_signal(const rt_signal* const* listed, const size_t count, const rt_signal* s)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (listed[i] == s)
		{
			return true;
		}
	}
	return false;
}

// A few cautions of each kind, the first of each repository's before a second of any
static dd_status put_cautions(audit_text* t, const located* all, const size_t total, const kind_tally* kinds,
                              const size_t kind_count, const size_t review_count, dd_arena* scratch)
{
	put_cstr(t, "\n## Cautions, a few of each kind\n");
	for (size_t ki = 0; ki < kind_count; ++ki)
	{
		const kind_tally* kt = &kinds[ki];
		if (kt->levels[RT_SIGNAL_CAUTION] == 0)
		{
			continue;
		}
		put_cstr(t, "\n### `");
		put(t, kt->name);
		put_cstr(t, "` (");
		put_u64(t, kt->levels[RT_SIGNAL_CAUTION]);
		put_cstr(t, ")\n\n");

		const dd_arena_mark mark = dd_arena_save(scratch);
		dd_string* repos_seen = dd_arena_array(scratch, review_count + 1, sizeof *repos_seen, _Alignof(dd_string));
		const rt_signal** listed = dd_arena_array(scratch, CAUTIONS_PER_KIND, sizeof *listed, _Alignof(rt_signal*));
		if (repos_seen == NULL || listed == NULL)
		{
			return DD_NO_MEMORY;
		}
		size_t seen_count = 0;
		size_t listed_count = 0;
		for (int32_t pass = 0; pass < 2; ++pass)
		{
			for (size_t i = 0; i < total; ++i)
			{
				const located* l = &all[i];
				if (listed_count == CAUTIONS_PER_KIND)
				{
					break;
				}
				if (l->found->level != RT_SIGNAL_CAUTION || l->found->kind != kt->kind ||
				    seen_signal(listed, listed_count, l->found))
				{
					continue;
				}
				if (pass == 0)
				{
					if (seen_repository(repos_seen, seen_count, l->commit->repository))
					{
						continue;
					}
					if (seen_count <= review_count)
					{
						repos_seen[seen_count++] = l->commit->repository;
					}
				}
				listed[listed_count++] = l->found;
				put_commit_ref(t, l->commit);
				put_describe(t, l);
				put_byte(t, '\n');
			}
		}
		dd_arena_restore(scratch, mark);
	}
	return DD_OK;
}

dd_status rt_audit_markdown(const rt_commit_review* reviews, const size_t count, const dd_string folder,
                            const size_t repositories, const double seconds, dd_arena* arena, dd_string* out)
{
	*out = (dd_string){NULL, 0};
	dd_arena build;
	dd_arena_init_growable(&build, rt_alloc(), AUDIT_CHUNK);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), AUDIT_CHUNK);
	audit_text t = {&build, NULL, 0, 0, false};
	dd_status status = DD_OK;

	// Every finding, with the commit and file it is in
	size_t total = 0;
	size_t files = 0;
	for (size_t r = 0; r < count; ++r)
	{
		files += reviews[r].result.count;
		for (size_t f = 0; f < reviews[r].result.count; ++f)
		{
			total += reviews[r].result.entries[f].signal_count;
		}
	}
	located* all = total == 0 ? NULL : dd_arena_array(&scratch, total, sizeof *all, _Alignof(located));
	kind_tally* kinds = dd_arena_array(&scratch, RT_SIGNAL_KIND_COUNT, sizeof *kinds, _Alignof(kind_tally));
	if ((total != 0 && all == NULL) || kinds == NULL)
	{
		status = DD_NO_MEMORY;
	}

	if (status == DD_OK)
	{
		size_t k = 0;
		for (size_t r = 0; r < count; ++r)
		{
			const rev_model* m = &reviews[r].result;
			for (size_t f = 0; f < m->count; ++f)
			{
				for (size_t s = 0; s < m->entries[f].signal_count; ++s)
				{
					all[k].commit = &reviews[r];
					all[k].file = &m->entries[f];
					all[k].found = &m->entries[f].signals[s];
					++k;
				}
			}
		}

		char head[256];
		const int32_t head_len = snprintf(head, sizeof head,
		                                  ": %zu repositories, %zu commits, %zu file changes read in %.1f s.\n\n",
		                                  repositories, count, files, seconds);
		put_cstr(&t, "# What the review finds in recent commits\n\n");
		put(&t, folder);
		put(&t, dd_string_make((const uint8_t*)head, head_len > 0 ? (size_t)head_len : 0));

		// By kind: how many at each level, and in how many commits
		for (int32_t kind = 0; kind < RT_SIGNAL_KIND_COUNT; ++kind)
		{
			kinds[kind].kind = (rt_signal_kind)kind;
			kinds[kind].name = rt_signal_kind_name((rt_signal_kind)kind);
		}
		for (size_t i = 0; i < total; ++i)
		{
			kind_tally* kt = &kinds[all[i].found->kind];
			kt->seen = true;
			kt->levels[all[i].found->level] += 1;
			if (kt->last_commit != all[i].commit)
			{
				kt->last_commit = all[i].commit;
				kt->commits += 1;
			}
		}
		size_t kind_count = 0;
		for (int32_t kind = 0; kind < RT_SIGNAL_KIND_COUNT; ++kind)
		{
			if (kinds[kind].seen)
			{
				kinds[kind_count++] = kinds[kind];
			}
		}
		rt_sort(kinds, kind_count, sizeof *kinds, kind_name_compare);
		rt_sort(kinds, kind_count, sizeof *kinds, kind_weight_compare);
		put_cstr(&t, "| Signal | Warnings | Cautions | Info | Commits |\n|---|---|---|---|---|\n");
		for (size_t i = 0; i < kind_count; ++i)
		{
			put_cstr(&t, "| `");
			put(&t, kinds[i].name);
			put_cstr(&t, "` | ");
			put_u64(&t, kinds[i].levels[RT_SIGNAL_WARNING]);
			put_cstr(&t, " | ");
			put_u64(&t, kinds[i].levels[RT_SIGNAL_CAUTION]);
			put_cstr(&t, " | ");
			put_u64(&t, kinds[i].levels[RT_SIGNAL_INFO]);
			put_cstr(&t, " | ");
			put_u64(&t, kinds[i].commits);
			put_cstr(&t, " |\n");
		}

		// Every warning but complexity's, commit by commit: complexity has a list of its own, the worst first
		put_warnings(&t, all, total, &scratch);
		status = put_complex(&t, all, total, &scratch);
		if (status == DD_OK)
		{
			status = put_cautions(&t, all, total, kinds, kind_count, count, &scratch);
		}
	}

	if (status == DD_OK)
	{
		status = text_finish(&t, arena, out);
	}
	dd_arena_free(&scratch);
	dd_arena_free(&build);
	return status;
}

// ---- The JSON lines (audit_json_lines) ----------------------------------------------------------------------------------

dd_status rt_audit_json_lines(const rt_commit_review* reviews, const size_t count, dd_arena* arena, dd_string* out)
{
	*out = (dd_string){NULL, 0};
	dd_arena build;
	dd_arena_init_growable(&build, rt_alloc(), AUDIT_CHUNK);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), AUDIT_CHUNK);
	audit_text t = {&build, NULL, 0, 0, false};
	dd_status status = DD_OK;

	for (size_t r = 0; r < count && status == DD_OK; ++r)
	{
		const rt_commit_review* review = &reviews[r];
		for (size_t f = 0; f < review->result.count && status == DD_OK; ++f)
		{
			const rev_entry* e = &review->result.entries[f];
			for (size_t s = 0; s < e->signal_count && status == DD_OK; ++s)
			{
				const rt_signal* sig = &e->signals[s];
				const dd_arena_mark mark = dd_arena_save(&scratch);
				dd_string day = {NULL, 0};
				(void)rt_code_format_day((int32_t)review->day, &scratch, &day);
				const dd_string kind = rt_signal_kind_name(sig->kind);
				const dd_string severity = level_name(sig->level);
				// Every byte may be escaped to six, beside the keys and the punctuation
				const size_t text_bytes = review->repository.len + review->hash.len + day.len + review->author.len +
				                          review->subject.len + e->rel_path.len + kind.len + severity.len +
				                          sig->symbol.len + sig->message.len + sig->evidence.len;
				const size_t capacity = text_bytes * 6 + 512;
				uint8_t* storage = dd_arena_alloc_uninit(&scratch, capacity, 1);
				if (storage == NULL)
				{
					status = DD_NO_MEMORY;
					break;
				}
				txt_json_writer json;
				txt_json_writer_init(&json, dd_slice_u8_make(storage, capacity));
				txt_json_writer_object(&json);
				txt_json_writer_member_text(&json, dd_string_cstr("repository"), review->repository);
				txt_json_writer_member_text(&json, dd_string_cstr("commit"), review->hash);
				txt_json_writer_member_text(&json, dd_string_cstr("day"), day);
				txt_json_writer_member_text(&json, dd_string_cstr("author"), review->author);
				txt_json_writer_member_text(&json, dd_string_cstr("subject"), review->subject);
				txt_json_writer_member_text(&json, dd_string_cstr("path"), e->rel_path);
				txt_json_writer_member_integer(&json, dd_string_cstr("line"), (int64_t)sig->line + 1);
				txt_json_writer_member_text(&json, dd_string_cstr("kind"), kind);
				txt_json_writer_member_text(&json, dd_string_cstr("severity"), severity);
				txt_json_writer_member_text(&json, dd_string_cstr("symbol"), sig->symbol);
				txt_json_writer_member_text(&json, dd_string_cstr("message"), sig->message);
				txt_json_writer_member_text(&json, dd_string_cstr("evidence"), sig->evidence);
				txt_json_writer_end_object(&json);
				dd_string line = {NULL, 0};
				status = txt_json_writer_finish(&json, &line);
				if (status == DD_OK)
				{
					put(&t, line);
					put_byte(&t, '\n');
				}
				dd_arena_restore(&scratch, mark);
			}
		}
	}

	if (status == DD_OK)
	{
		status = text_finish(&t, arena, out);
	}
	dd_arena_free(&scratch);
	dd_arena_free(&build);
	return status;
}

// ---- The run: git's captures, the workspace's tests, and the review of each repository ----------------------------------

// git's whole output a line at a time, each line copied into an arena of the caller's
typedef struct capture
{
	dd_arena* arena;
	dd_string* lines;
	size_t len;
	size_t cap;
	bool failed;
} capture;

static void capture_line(void* ctx, const dd_string line)
{
	capture* c = ctx;
	if (c->failed)
	{
		return;
	}
	if (c->len == c->cap)
	{
		const size_t cap = c->cap < 64 ? 64 : c->cap * 2;
		dd_string* grown = dd_arena_grow(c->arena, c->lines, c->cap * sizeof *grown, cap * sizeof *grown,
		                                 _Alignof(dd_string));
		if (grown == NULL)
		{
			c->failed = true;
			return;
		}
		c->lines = grown;
		c->cap = cap;
	}
	const dd_string copy = line.len == 0 ? line : dd_arena_string(c->arena, line);
	if (line.len != 0 && copy.p == NULL)
	{
		c->failed = true;
		return;
	}
	c->lines[c->len++] = copy;
}

static dd_status run_git(const dd_string git, const dd_string repo, const dd_view_string args,
                         void (*on_line)(void*, dd_string), void* ctx, dd_arena* scratch)
{
	rt_proc_request request;
	memset(&request, 0, sizeof request);
	request.program = git;
	request.args = args;
	request.folder = repo;
	request.on_line = on_line;
	request.ctx = ctx;
	int32_t code = -1;
	dd_error error;
	memset(&error, 0, sizeof error);
	const rt_seams* seams = rt_seams_get();
	const dd_status status = seams->run_process(seams->ctx, &request, scratch, &code, &error);
	if (status != DD_OK)
	{
		return status;
	}
	return code == 0 ? DD_OK : DD_IO;
}

static dd_string trim(dd_string s)
{
	while (s.len > 0 && (s.p[0] == ' ' || s.p[0] == '\t' || s.p[0] == '\r' || s.p[0] == '\n'))
	{
		s = dd_string_make(s.p + 1, s.len - 1);
	}
	while (s.len > 0 &&
	       (s.p[s.len - 1] == ' ' || s.p[s.len - 1] == '\t' || s.p[s.len - 1] == '\r' || s.p[s.len - 1] == '\n'))
	{
		s.len -= 1;
	}
	return s;
}

// The commits with no parent: a repository's first, and any history grafted on whole (root_commits)
static dd_view_string root_commits(const dd_string git, const dd_string repo, dd_arena* arena, dd_arena* scratch)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_slice_string args = {NULL, 0};
	capture c = {arena, NULL, 0, 0, false};
	const bool ran = rt_git_root_commits_arguments(repo, scratch, &args) == DD_OK &&
	                 run_git(git, repo, dd_view_string_make(args.p, args.len), capture_line, &c, scratch) == DD_OK &&
	                 !c.failed;
	dd_arena_restore(scratch, mark);
	if (!ran)
	{
		return dd_view_string_make(NULL, 0);
	}
	size_t n = 0;
	for (size_t i = 0; i < c.len; ++i)
	{
		const dd_string hash = trim(c.lines[i]);
		if (hash.len > 0)
		{
			c.lines[n++] = hash;
		}
	}
	return dd_view_string_make(c.lines, n);
}

// The folder's test files as they are now, by the identifiers in them: where a test a commit took out of one file went, read
// once on the first question (workspace_tests)
typedef struct test_word
{
	dd_string word;
	uint32_t file;
} test_word;

typedef struct workspace_tests
{
	dd_string git;
	dd_arena arena; // the texts read, the paths and the words, growable; freed with the run
	bool loaded;
	dd_string* paths;
	size_t path_count;
	size_t path_cap;
	test_word* words;
	size_t word_count;
	size_t word_cap;
} workspace_tests;

static bool is_ident(const uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static uint64_t hash_word(const dd_string w)
{
	uint64_t h = FNV_OFFSET;
	for (size_t i = 0; i < w.len; ++i)
	{
		h = (h ^ w.p[i]) * FNV_PRIME;
	}
	return h;
}

static bool words_push(workspace_tests* w, const test_word word)
{
	if (w->word_count == w->word_cap)
	{
		const size_t cap = w->word_cap < 1024 ? 1024 : w->word_cap * 2;
		test_word* grown = dd_arena_grow(&w->arena, w->words, w->word_cap * sizeof *grown, cap * sizeof *grown,
		                                 _Alignof(test_word));
		if (grown == NULL)
		{
			return false;
		}
		w->words = grown;
		w->word_cap = cap;
	}
	w->words[w->word_count++] = word;
	return true;
}

static bool paths_push(workspace_tests* w, const dd_string path)
{
	if (w->path_count == w->path_cap)
	{
		const size_t cap = w->path_cap < 64 ? 64 : w->path_cap * 2;
		dd_string* grown = dd_arena_grow(&w->arena, w->paths, w->path_cap * sizeof *grown, cap * sizeof *grown,
		                                 _Alignof(dd_string));
		if (grown == NULL)
		{
			return false;
		}
		w->paths = grown;
		w->path_cap = cap;
	}
	w->paths[w->path_count++] = path;
	return true;
}

// Identifiers long enough to name a test, each once per file; a short one names too much to say where anything went
static void tests_add(workspace_tests* w, const dd_string path, const dd_string text, dd_arena* scratch)
{
	const uint32_t id = (uint32_t)w->path_count;
	if (!paths_push(w, path))
	{
		return;
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	size_t slots = 64;
	while (slots < text.len / 4)
	{
		slots *= 2;
	}
	const size_t mask = slots - 1;
	dd_string* seen = dd_arena_array(scratch, slots, sizeof *seen, _Alignof(dd_string));
	if (seen == NULL)
	{
		dd_arena_restore(scratch, mark);
		return;
	}
	size_t held = 0;
	for (size_t k = 0; k < text.len;)
	{
		if (!is_ident(text.p[k]))
		{
			++k;
			continue;
		}
		size_t e = k;
		while (e < text.len && is_ident(text.p[e]))
		{
			++e;
		}
		if (e - k >= TEST_IDENTIFIER_MIN && held * 2 < slots)
		{
			const dd_string word = dd_string_make(text.p + k, e - k);
			size_t at = (size_t)hash_word(word) & mask;
			while (seen[at].len != 0 && !dd_string_eq(seen[at], word))
			{
				at = (at + 1) & mask;
			}
			if (seen[at].len == 0)
			{
				seen[at] = word;
				++held;
				const test_word tw = {word, id};
				(void)words_push(w, tw);
			}
		}
		k = e;
	}
	dd_arena_restore(scratch, mark);
}

static int32_t word_compare(const void* a, const void* b)
{
	const test_word* l = a;
	const test_word* r = b;
	const int32_t c = compare_text(l->word, r->word);
	if (c != 0)
	{
		return c;
	}
	return l->file < r->file ? -1 : l->file > r->file ? 1 : 0;
}

// Enough of a large folder's tests to find where tests went, without reading a monorepo's every one
static void tests_load(workspace_tests* w)
{
	w->loaded = true;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), AUDIT_CHUNK);
	const rt_workspace_state* ws = &rt_state()->workspace;
	uint64_t bytes = 0;
	for (size_t i = 0; i < ws->repo_count; ++i)
	{
		rt_repo r;
		if (!rt_workspace_repo_at(i, &r) || !r.git)
		{
			continue;
		}
		const dd_arena_mark mark = dd_arena_save(&scratch);
		dd_slice_string args = {NULL, 0};
		capture c = {&scratch, NULL, 0, 0, false};
		if (rt_git_files_arguments(r.path, &scratch, &args) != DD_OK ||
		    run_git(w->git, r.path, dd_view_string_make(args.p, args.len), capture_line, &c, &scratch) != DD_OK)
		{
			dd_arena_restore(&scratch, mark);
			continue;
		}
		size_t files = 0;
		for (size_t k = 0; k < c.len && files < TEST_FILES_PER_REPOSITORY && bytes < TEST_BYTES_MAX; ++k)
		{
			const dd_string rel = trim(c.lines[k]);
			if (!rev_is_test_path(rel) || rt_code_language_of(rel) == RT_LANG_NONE)
			{
				continue;
			}
			dd_string full = {NULL, 0};
			if (in_repository(r.path, rel, &scratch, &full) != DD_OK)
			{
				continue;
			}
			const dd_string text = rt_cmake_read_text(full, TEST_FILE_BYTES_MAX, &w->arena);
			if (text.len == 0)
			{
				continue;
			}
			const size_t len = r.name.len + 1 + rel.len;
			uint8_t* name = dd_arena_alloc_uninit(&w->arena, len, 1);
			if (name == NULL)
			{
				continue;
			}
			memcpy(name, r.name.p, r.name.len);
			name[r.name.len] = '/';
			memcpy(name + r.name.len + 1, rel.p, rel.len);
			tests_add(w, dd_string_make(name, len), text, &scratch);
			bytes += text.len;
			++files;
		}
		dd_arena_restore(&scratch, mark);
	}
	rt_sort(w->words, w->word_count, sizeof *w->words, word_compare);
	dd_arena_free(&scratch);
}

static dd_status tests_naming(void* ctx, const dd_string identifier, dd_arena* arena, dd_view_string* out)
{
	workspace_tests* w = ctx;
	*out = dd_view_string_make(NULL, 0);
	if (!w->loaded)
	{
		tests_load(w);
	}
	size_t lo = 0;
	size_t hi = w->word_count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (compare_text(w->words[mid].word, identifier) < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	size_t n = 0;
	while (lo + n < w->word_count && n < TESTS_NAMED_MAX && dd_string_eq(w->words[lo + n].word, identifier))
	{
		++n;
	}
	if (n == 0)
	{
		return DD_OK;
	}
	dd_string* paths = dd_arena_array(arena, n, sizeof *paths, _Alignof(dd_string));
	if (paths == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < n; ++i)
	{
		paths[i] = w->paths[w->words[lo + i].file];
	}
	*out = dd_view_string_make(paths, n);
	return DD_OK;
}

// One repository's log, parsed and packed as a histories block of one
typedef struct log_feed
{
	rt_git_parser* parser;
} log_feed;

static void feed_log(void* ctx, const dd_string line)
{
	(void)rt_git_parse_line(((log_feed*)ctx)->parser, line);
}

static dd_status read_history(const dd_string git, const rt_repo* r, const rt_audit_options* options, dd_arena* parse,
                              dd_arena* scratch, const dd_block** histories)
{
	*histories = NULL;
	rt_git_parser* parser = NULL;
	dd_status status = rt_git_parser_init(&parser, parse, r->name, r->path);
	dd_slice_string args = {NULL, 0};
	if (status == DD_OK)
	{
		status = rt_git_log_since_arguments(r->path, options->commits, options->since, scratch, &args);
	}
	log_feed feed = {parser};
	if (status == DD_OK)
	{
		status = run_git(git, r->path, dd_view_string_make(args.p, args.len), feed_log, &feed, scratch);
	}
	if (status == DD_OK)
	{
		status = rt_git_parser_finish(parser, options->commits, rt_code_today_day());
	}
	if (status == DD_OK)
	{
		rt_git_parser* const parsers[] = {parser};
		status = rt_git_pack(parsers, 1, histories);
	}
	return status;
}

// The texts of the commits, read through one `git cat-file --batch` process
typedef struct batch_read
{
	rt_trends_batch_reader* batch;
} batch_read;

static bool read_from_batch(void* ctx, const dd_string rev, const dd_string path, const uint64_t max_bytes,
                            dd_arena* arena, dd_string* text, bool* too_large)
{
	batch_read* b = ctx;
	b->batch->scratch = arena;
	bool found = false;
	uint64_t size = 0;
	if (rt_trends_batch_read_sized(b->batch, rev, path, max_bytes, text, &found, &size) != DD_OK)
	{
		return false;
	}
	*too_large = found && size > max_bytes;
	return found;
}

dd_status rt_audit_run_with(const rt_audit_options* options, const bool json, dd_arena* arena, dd_string* report)
{
	*report = (dd_string){NULL, 0};
	const uint64_t started = sys_monotonic_ns();
	rt_audit_options opts = {30, {NULL, 0}};
	if (options != NULL)
	{
		opts = *options;
	}
	if (opts.commits == 0)
	{
		opts.commits = 30;
	}
	(void)rt_git_locate();
	const dd_string git = rt_git_executable();
	if (git.len == 0)
	{
		return DD_NOT_FOUND;
	}

	dd_arena work;
	dd_arena_init_growable(&work, rt_alloc(), AUDIT_CHUNK);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), AUDIT_CHUNK);
	workspace_tests tests;
	memset(&tests, 0, sizeof tests);
	tests.git = git;
	dd_arena_init_growable(&tests.arena, rt_alloc(), AUDIT_CHUNK);

	const rt_workspace_state* ws = &rt_state()->workspace;
	const dd_block** blocks = dd_arena_array(&work, ws->repo_count + 1, sizeof *blocks, _Alignof(const dd_block*));
	size_t block_count = 0;
	size_t repositories = 0;
	rt_audit_reviews reviews = {NULL, 0, 0};
	rt_audit_limits lim = rt_audit_default_limits();
	lim.max_commits = opts.commits;
	dd_status status = blocks != NULL ? DD_OK : DD_NO_MEMORY;

	for (size_t i = 0; status == DD_OK && i < ws->repo_count; ++i)
	{
		rt_repo r;
		if (!rt_workspace_repo_at(i, &r) || !r.git)
		{
			continue;
		}
		++repositories;
		const dd_block* histories = NULL;
		if (read_history(git, &r, &opts, &work, &scratch, &histories) != DD_OK || histories == NULL)
		{
			continue;
		}
		blocks[block_count++] = histories;
		rt_trends_batch_reader batch;
		if (rt_trends_batch_open(git, r.path, &work, &batch) != DD_OK)
		{
			continue;
		}
		batch_read reader = {&batch};
		rt_audit_context actx;
		memset(&actx, 0, sizeof actx);
		actx.roots = root_commits(git, r.path, &work, &scratch);
		actx.tests_referencing = tests_naming;
		actx.tests_ctx = &tests;
		status = rt_audit_review_commits(histories, rt_git_repo_at(histories, 0), read_from_batch, &reader, &lim, &actx,
		                                 &work, &reviews);
		rt_trends_batch_close(&batch);
	}

	const double seconds = (double)(sys_monotonic_ns() - started) / 1e9;
	if (status == DD_OK)
	{
		status = json ? rt_audit_json_lines(reviews.p, reviews.len, arena, report)
		              : rt_audit_markdown(reviews.p, reviews.len, ws->root, repositories, seconds, arena, report);
	}
	for (size_t i = 0; i < block_count; ++i)
	{
		rt_block_free(blocks[i]);
	}
	dd_arena_free(&tests.arena);
	dd_arena_free(&scratch);
	dd_arena_free(&work);
	return status;
}

dd_status rt_audit_run(const bool json, dd_arena* arena, dd_string* report)
{
	const rt_audit_options options = {30, {NULL, 0}};
	return rt_audit_run_with(&options, json, arena, report);
}
