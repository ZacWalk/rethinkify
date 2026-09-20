// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_git.h"

#include "rt_app.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_seams.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/sys/program.h"
#include "libdesktop/sys/system.h"

#include <stdio.h>
#include <string.h>

// The bound of one history: git log --max-count, as the C++ program reads (default_history_limit).
#define RT_GIT_LOG_MAX RT_HISTORY_COMMITS_MAX
// The most commits one file change may touch to count in a temporal couple (git_history.cpp: 25) and the least to share.
#define RT_GIT_COUPLE_TOUCHES_MAX 25
#define RT_GIT_COUPLE_SHARED_MIN 3
#define RT_GIT_COUPLE_STRENGTH_MIN 0.40f
#define RT_GIT_COUPLE_KEEP RT_TEMPORAL_COUPLES_MAX
#define RT_GIT_CHUNK (64 * 1024)
#define RT_GIT_HASH_MAX 12
#define RT_GIT_SUBJECT_MAX 44
#define RT_GIT_SUBJECT_KEEP 41

// ---- Argument lists ---------------------------------------------------------------------------------------------------------

#define RT_GIT_ARGS_MAX 24

typedef struct arglist
{
	dd_arena* arena;
	dd_string* items;
	size_t count;
	size_t cap;
	dd_status status;
} arglist;

static void arg_add(arglist* a, dd_string s)
{
	if (a->status != DD_OK) return;
	if (a->count == a->cap)
	{
		const size_t cap = a->cap == 0 ? RT_GIT_ARGS_MAX : a->cap * 2;
		dd_string* grown = dd_arena_array(a->arena, cap, sizeof *grown, _Alignof(dd_string));
		if (grown == NULL)
		{
			a->status = DD_NO_MEMORY;
			return;
		}
		if (a->count != 0) memcpy(grown, a->items, a->count * sizeof *grown);
		a->items = grown;
		a->cap = cap;
	}
	a->items[a->count++] = s;
}

// An argument built from text the caller may free: it is copied into the arena.
static void arg_copy(arglist* a, dd_string s)
{
	if (a->status != DD_OK) return;
	const dd_string copy = dd_arena_string(a->arena, s);
	if (copy.p == NULL)
	{
		a->status = DD_NO_MEMORY;
		return;
	}
	arg_add(a, copy);
}

static void arg_lit(arglist* a, const char* text)
{
	arg_add(a, dd_string_cstr(text));
}

static dd_status finish_args(arglist* a, dd_slice_string* args)
{
	if (a->status != DD_OK) return a->status;
	*args = ld_slice_string_make(a->items, a->count);
	return DD_OK;
}

bool rt_git_on_windows_drive(const dd_string folder)
{
	static const char mnt[] = "/mnt/";
	if (folder.len < 6 || memcmp(folder.p, mnt, sizeof mnt - 1) != 0) return false;
	const uint8_t drive = folder.p[5];
	const bool letter = (drive >= 'a' && drive <= 'z') || (drive >= 'A' && drive <= 'Z');
	return letter && (folder.len == 6 || folder.p[6] == '/');
}

// What every read starts with: no lock taken, no monitor started, paths in UTF-8 rather than escaped, and under WSL on a
// Windows drive the line endings Git for Windows gave the files.
static void read_only_prefix(arglist* a, dd_string repo)
{
	arg_lit(a, "--no-optional-locks");
	arg_lit(a, "-c");
	arg_lit(a, "core.fsmonitor=false");
	arg_lit(a, "-c");
	arg_lit(a, "core.quotePath=false");
	if (rt_git_on_windows_drive(repo))
	{
		arg_lit(a, "-c");
		arg_lit(a, "core.autocrlf=true");
	}
}

dd_status rt_git_status_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	// A rename is a deletion and an addition, as numstat counts it (rt_git_numstat_arguments' --no-renames), so both runs agree
	arg_lit(&a, "-c");
	arg_lit(&a, "status.renames=false");
	arg_lit(&a, "status");
	arg_lit(&a, "--porcelain=v2");
	arg_lit(&a, "--branch");
	arg_lit(&a, "--untracked-files=all");
	return finish_args(&a, args);
}

dd_status rt_git_numstat_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "diff");
	arg_lit(&a, "HEAD");
	arg_lit(&a, "--numstat");
	arg_lit(&a, "--no-renames");
	arg_lit(&a, "--no-ext-diff");
	arg_lit(&a, "--no-textconv");
	arg_lit(&a, "--no-color");
	return finish_args(&a, args);
}

dd_status rt_git_show_arguments(const dd_string repo, const dd_string path, const dd_string rev, dd_arena* arena,
                                dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "cat-file");
	arg_lit(&a, "-p");
	// rev:path, as the blob of a commit is named
	const dd_slice_u8 spec = dd_arena_bytes(arena, rev.len + 1 + path.len);
	if (spec.p == NULL) return DD_NO_MEMORY;
	memcpy(spec.p, rev.p, rev.len);
	spec.p[rev.len] = ':';
	memcpy(spec.p + rev.len + 1, path.p, path.len);
	arg_add(&a, ld_string_make(spec.p, spec.len));
	return finish_args(&a, args);
}

static dd_status log_arguments(const dd_string repo, const uint32_t max_commits, const dd_string since, dd_arena* arena,
                               dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	arg_lit(&a, "--no-optional-locks");
	arg_lit(&a, "-c");
	arg_lit(&a, "core.fsmonitor=false");
	arg_lit(&a, "-c");
	arg_lit(&a, "core.quotePath=false");
	arg_lit(&a, "-c");
	arg_lit(&a, "diff.renames=false");
	arg_lit(&a, "-C");
	arg_copy(&a, repo);
	arg_lit(&a, "log");
	arg_lit(&a, "--no-merges");
	char max[32];
	snprintf(max, sizeof max, "--max-count=%" PRIu32, max_commits);
	arg_copy(&a, dd_string_cstr(max));
	arg_lit(&a, "--numstat");
	arg_lit(&a, "--format=@%H%x09%ct%x09%an%x09%s");
	if (since.len != 0)
	{
		const dd_slice_u8 text = dd_arena_bytes(arena, 8 + since.len + 1);
		if (text.p == NULL) return DD_NO_MEMORY;
		memcpy(text.p, "--since=", 8);
		memcpy(text.p + 8, since.p, since.len);
		arg_add(&a, ld_string_make(text.p, text.len - 1));
	}
	return finish_args(&a, args);
}

dd_status rt_git_log_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	return log_arguments(repo, RT_GIT_LOG_MAX, ld_string_make(NULL, 0), arena, args);
}

dd_status rt_git_log_since_arguments(const dd_string repo, const uint32_t max_commits, const dd_string since,
                                     dd_arena* arena, dd_slice_string* args)
{
	return log_arguments(repo, max_commits, since, arena, args);
}

dd_status rt_git_batch_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "cat-file");
	arg_lit(&a, "--batch");
	return finish_args(&a, args);
}

dd_status rt_git_root_commits_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "rev-list");
	arg_lit(&a, "--max-parents=0");
	arg_lit(&a, "HEAD");
	return finish_args(&a, args);
}

dd_status rt_git_files_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "ls-files");
	return finish_args(&a, args);
}

static dd_status rt_git_timeline_arguments(const dd_string repo, const uint32_t limit, dd_arena* arena,
                                           dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "log");
	arg_lit(&a, "--no-show-signature");
	arg_lit(&a, "--no-notes");
	arg_lit(&a, "--no-color");
	arg_lit(&a, "--no-patch");
	arg_lit(&a, "--format=%H%x00%ct%x00%an%x00%s");
	char max[32];
	snprintf(max, sizeof max, "--max-count=%" PRIu32, limit + 1);
	arg_copy(&a, dd_string_cstr(max));
	arg_lit(&a, "--");
	return finish_args(&a, args);
}

static bool object_id(const dd_string hash)
{
	if (hash.len != 40 && hash.len != 64) return false;
	for (size_t i = 0; i < hash.len; ++i)
	{
		const uint8_t c = hash.p[i];
		if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return false;
	}
	return true;
}

static bool git_relative_path(const dd_string path)
{
	if (!rt_path_is_usable(path) || memchr(path.p, '\\', path.len) != NULL) return false;
	if (path.len >= 2 && path.p[1] == ':') return false;
	size_t start = 0;
	for (size_t i = 0; i <= path.len; ++i)
	{
		if (i != path.len && path.p[i] != '/') continue;
		const size_t len = i - start;
		if (len == 0 || (path.p[start] == '.' && (len == 1 || (len == 2 && path.p[start + 1] == '.')))) return false;
		start = i + 1;
	}
	return true;
}

static dd_status rt_git_changes_arguments(const dd_string repo, const dd_string hash, const dd_string path,
                                          const dd_string old_path, dd_arena* arena, dd_slice_string* args)
{
	if (!object_id(hash)) return DD_INVALID_ARGUMENT;
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "--literal-pathspecs");
	arg_lit(&a, "show");
	arg_lit(&a, "--format=");
	arg_lit(&a, "--no-show-signature");
	arg_lit(&a, "--no-notes");
	arg_lit(&a, "--root");
	arg_lit(&a, "--diff-merges=first-parent");
	arg_lit(&a, "--no-ext-diff");
	arg_lit(&a, "--no-textconv");
	arg_lit(&a, "--no-color");
	arg_lit(&a, "--find-renames");
	arg_lit(&a, path.len == 0 ? "--name-status" : "--patch");
	arg_copy(&a, hash);
	arg_lit(&a, "--");
	if (old_path.len != 0) arg_copy(&a, old_path);
	if (path.len != 0) arg_copy(&a, path);
	return finish_args(&a, args);
}

// ---- The executable ---------------------------------------------------------------------------------------------------------

static void ensure_text(rt_git_state* g)
{
	if (g->text.chunk_size == 0) dd_arena_init_growable(&g->text, rt_alloc(), RT_GIT_CHUNK);
}

static dd_status store_executable(rt_git_state* g, dd_string path)
{
	ensure_text(g);
	const dd_string copy = dd_arena_string(&g->text, path);
	if (copy.p == NULL && path.len != 0) return DD_NO_MEMORY;
	g->git = copy;
	return DD_OK;
}

dd_status rt_git_set_executable(const dd_string path)
{
	rt_git_state* g = &rt_state()->history;
	g->located = true;
	return store_executable(g, path);
}

dd_status rt_git_locate(void)
{
	rt_git_state* g = &rt_state()->history;
	if (g->located) return DD_OK;
	uint8_t storage[4096];
	dd_string found = ld_string_make(NULL, 0);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	dd_status status = sys_find_executable(dd_string_cstr("git"), &scratch, ld_slice_u8_make(storage, sizeof storage),
	                                       &found);
	if (status == DD_OK) status = store_executable(g, found);
	if (status == DD_OK) g->located = true;
	dd_arena_free(&scratch);
	return status;
}

dd_string rt_git_executable(void)
{
	return rt_state()->history.git;
}

// ---- cat-file --batch headers -----------------------------------------------------------------------------------------------

static bool ends_with(const dd_string s, const char* suffix)
{
	const size_t n = strlen(suffix);
	return s.len >= n && memcmp(s.p + s.len - n, suffix, n) == 0;
}

static bool parse_size(const dd_string text, uint64_t* out)
{
	if (text.len == 0 || text.len > 20) return false;
	uint64_t value = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9') return false;
		const uint64_t digit = c - '0';
		if (value > (UINT64_MAX - digit) / 10) return false;
		value = value * 10 + digit;
	}
	*out = value;
	return true;
}

bool rt_git_parse_batch_header(const dd_string line, rt_git_batch_header* out)
{
	memset(out, 0, sizeof *out);
	static const char* const missing_suffixes[] = {" missing", " ambiguous"};
	for (size_t i = 0; i < 2; ++i)
	{
		if (!ends_with(line, missing_suffixes[i])) continue;
		const size_t n = strlen(missing_suffixes[i]);
		out->object = ld_string_make(line.p, line.len - n);
		out->missing = true;
		return true;
	}

	size_t first = 0;
	while (first < line.len && line.p[first] != ' ') ++first;
	if (first == line.len || first == 0) return false;
	size_t second = first + 1;
	while (second < line.len && line.p[second] != ' ') ++second;
	if (second == line.len) return false;
	for (size_t i = second + 1; i < line.len; ++i)
		if (line.p[i] == ' ') return false;

	const dd_string type = ld_string_make(line.p + first + 1, second - first - 1);
	if (!(dd_string_eq(type, dd_string_cstr("blob")) || dd_string_eq(type, dd_string_cstr("tree")) ||
	      dd_string_eq(type, dd_string_cstr("commit")) || dd_string_eq(type, dd_string_cstr("tag"))))
		return false;
	if (!parse_size(ld_string_make(line.p + second + 1, line.len - second - 1), &out->size)) return false;
	out->object = ld_string_make(line.p, first);
	out->type = type;
	return true;
}

// ---- Numbers the log carries ------------------------------------------------------------------------------------------------

// Reads an optional '-' and the digits that follow, as from_chars does: the digits end at the first other byte, and a value
// out of range, or none at all, reads as zero.
static int64_t parse_int(const dd_string s, const int64_t lo, const int64_t hi)
{
	size_t i = 0;
	bool negative = false;
	if (i < s.len && s.p[i] == '-')
	{
		negative = true;
		++i;
	}
	if (i >= s.len || s.p[i] < '0' || s.p[i] > '9') return 0;
	uint64_t magnitude = 0;
	bool over = false;
	for (; i < s.len && s.p[i] >= '0' && s.p[i] <= '9'; ++i)
	{
		const uint64_t digit = (uint64_t)(s.p[i] - '0');
		if (magnitude > (UINT64_MAX - digit) / 10) over = true;
		else magnitude = magnitude * 10 + digit;
	}
	if (over) return 0;
	if (negative)
	{
		const uint64_t least = (uint64_t)(-(lo + 1)) + 1;
		if (magnitude == 0) return 0;
		if (magnitude > least) return 0;
		return -(int64_t)(magnitude - 1) - 1;
	}
	return magnitude > (uint64_t)hi ? 0 : (int64_t)magnitude;
}

static int32_t parse_i32(const dd_string s)
{
	return (int32_t)parse_int(s, INT32_MIN, INT32_MAX);
}

static int64_t parse_i64(const dd_string s)
{
	return parse_int(s, INT64_MIN, INT64_MAX);
}

// ---- Sorting by a comparator with a context (bottom-up, stable) -----------------------------------------------------------

typedef int32_t (*record_cmp)(const void* a, const void* b, void* ctx);

// Sorts n records of size bytes in place. tmp holds n records. Merges runs of growing width until one run covers all.
static void sort_records(uint8_t* base, const size_t n, const size_t size, record_cmp cmp, void* ctx, uint8_t* tmp)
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
				if (cmp(base + j * size, base + i * size, ctx) < 0)
				{
					memcpy(tmp + k * size, base + j * size, size);
					++j;
				}
				else
				{
					memcpy(tmp + k * size, base + i * size, size);
					++i;
				}
				++k;
			}
			if (i < mid) memcpy(tmp + k * size, base + i * size, (mid - i) * size);
			k += mid - i;
			if (j < hi) memcpy(tmp + k * size, base + j * size, (hi - j) * size);
		}
		memcpy(base, tmp, n * size);
	}
}

// ---- The parser ---------------------------------------------------------------------------------------------------------------

typedef struct draft_commit
{
	dd_string hash;
	dd_string author;
	dd_string subject;
	int64_t timestamp;
	uint32_t day;
	uint32_t first_touch;
	uint32_t touch_count;
	int32_t total_added;
	int32_t total_removed;
} draft_commit;

typedef struct draft_burst
{
	dd_string label;
	dd_string oldest_hash;
	dd_string newest_hash;
	int64_t added;
	int64_t removed;
	uint32_t first_day;
	uint32_t last_day;
	uint32_t commits;
	uint32_t files_touched;
} draft_burst;

struct rt_git_parser
{
	dd_arena* arena;
	dd_string name;
	dd_string path;
	draft_commit* commits;
	size_t commit_count;
	size_t commit_cap;
	rt_git_touch* touches;
	size_t touch_count;
	size_t touch_cap;
	dd_string* paths;
	size_t path_count;
	size_t path_cap;
	uint32_t* slots; // open addressing over path ids plus one; zero is empty
	size_t slot_count;
	// Finished by rt_git_parser_finish
	bool finished;
	bool truncated;
	rt_git_churn* churn;
	rt_git_day* days;
	size_t day_count;
	draft_burst* bursts;
	size_t burst_count;
	rt_git_couple* couples;
	size_t couple_count;
	uint32_t* sums;
	uint32_t* sorted;
};

// Grows an array of records in the arena: the records copy across, and the arena keeps the old one until it is restored.
static dd_status grow(dd_arena* arena, void** array, const size_t count, size_t* cap, const size_t size,
                      const size_t align)
{
	if (count < *cap) return DD_OK;
	const size_t next = *cap == 0 ? 64 : *cap * 2;
	void* grown = dd_arena_alloc(arena, next * size, align);
	if (grown == NULL) return DD_NO_MEMORY;
	if (count != 0) memcpy(grown, *array, count * size);
	*array = grown;
	*cap = next;
	return DD_OK;
}

dd_status rt_git_parser_init(rt_git_parser** out, dd_arena* arena, const dd_string name, const dd_string path)
{
	rt_git_parser* p = dd_arena_alloc(arena, sizeof *p, _Alignof(rt_git_parser));
	if (p == NULL) return DD_NO_MEMORY;
	p->arena = arena;
	p->name = dd_arena_string(arena, name);
	p->path = dd_arena_string(arena, path);
	if (p->name.p == NULL || p->path.p == NULL) return DD_NO_MEMORY;
	*out = p;
	return DD_OK;
}

static uint32_t hash_bytes(const dd_string s)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < s.len; ++i) h = (h ^ s.p[i]) * 16777619u;
	return h;
}

// Finds the id of path, or interns it: the slot table grows when half full, and rehashes the ids.
static uint32_t intern(rt_git_parser* p, const dd_string path, bool* failed)
{
	if ((p->path_count + 1) * 2 > p->slot_count)
	{
		const size_t slots = p->slot_count == 0 ? 256 : p->slot_count * 2;
		uint32_t* table = dd_arena_alloc(p->arena, slots * sizeof *table, _Alignof(uint32_t));
		if (table == NULL)
		{
			*failed = true;
			return 0;
		}
		for (size_t id = 0; id < p->path_count; ++id)
		{
			size_t at = hash_bytes(p->paths[id]) & (slots - 1);
			while (table[at] != 0) at = (at + 1) & (slots - 1);
			table[at] = (uint32_t)(id + 1);
		}
		p->slots = table;
		p->slot_count = slots;
	}
	size_t at = hash_bytes(path) & (p->slot_count - 1);
	while (p->slots[at] != 0)
	{
		const dd_string known = p->paths[p->slots[at] - 1];
		if (dd_string_eq(known, path)) return p->slots[at] - 1;
		at = (at + 1) & (p->slot_count - 1);
	}
	if (grow(p->arena, (void**)&p->paths, p->path_count, &p->path_cap, sizeof *p->paths, _Alignof(dd_string)) != DD_OK)
	{
		*failed = true;
		return 0;
	}
	const dd_string copy = dd_arena_string(p->arena, path);
	if (copy.p == NULL)
	{
		*failed = true;
		return 0;
	}
	const uint32_t id = (uint32_t)p->path_count;
	p->paths[p->path_count++] = copy;
	p->slots[at] = id + 1;
	return id;
}

static dd_string text_of(rt_git_parser* p, const dd_string s, bool* failed)
{
	const dd_string copy = dd_arena_string(p->arena, s);
	if (copy.p == NULL) *failed = true;
	return copy;
}

// Path text as git quotes it, unquoted into the arena.
static dd_string unquoted(rt_git_parser* p, const dd_string text, bool* failed)
{
	dd_string out = ld_string_make(NULL, 0);
	if (rt_status_unquote(text, p->arena, &out) != DD_OK) *failed = true;
	return out;
}

static bool is_tab(const uint8_t c)
{
	return c == '\t';
}

static size_t find_byte(const dd_string s, size_t from, bool (*match)(uint8_t))
{
	for (size_t i = from; i < s.len; ++i)
		if (match(s.p[i])) return i;
	return s.len;
}

bool rt_git_parse_line(rt_git_parser* p, dd_string line)
{
	while (line.len > 0 && (line.p[line.len - 1] == '\r' || line.p[line.len - 1] == '\n')) line.len--;
	if (line.len == 0 || p->finished) return false;

	bool failed = false;
	if (line.p[0] == '@')
	{
		const dd_string text = ld_string_make(line.p + 1, line.len - 1);
		const size_t t1 = find_byte(text, 0, is_tab);
		if (t1 == text.len) return false;
		const size_t t2 = find_byte(text, t1 + 1, is_tab);
		if (t2 == text.len) return false;
		const size_t t3 = find_byte(text, t2 + 1, is_tab);

		draft_commit c;
		memset(&c, 0, sizeof c);
		c.hash = text_of(p, ld_string_make(text.p, t1 < RT_GIT_HASH_MAX ? t1 : RT_GIT_HASH_MAX), &failed);
		c.timestamp = parse_i64(ld_string_make(text.p + t1 + 1, t2 - t1 - 1));
		c.day = (uint32_t)rt_code_unix_to_day(c.timestamp);
		if (t3 != text.len)
		{
			c.author = text_of(p, ld_string_make(text.p + t2 + 1, t3 - t2 - 1), &failed);
			c.subject = text_of(p, ld_string_make(text.p + t3 + 1, text.len - t3 - 1), &failed);
		}
		else c.author = text_of(p, ld_string_make(text.p + t2 + 1, text.len - t2 - 1), &failed);
		c.first_touch = (uint32_t)p->touch_count;
		if (failed || grow(p->arena, (void**)&p->commits, p->commit_count, &p->commit_cap, sizeof *p->commits,
		                   _Alignof(draft_commit)) != DD_OK)
			return false;
		p->commits[p->commit_count++] = c;
		return true;
	}

	if (p->commit_count == 0) return false;
	const size_t t1 = find_byte(line, 0, is_tab);
	if (t1 == line.len) return false;
	const size_t t2 = find_byte(line, t1 + 1, is_tab);
	if (t2 == line.len) return false;

	const dd_string raw = unquoted(p, ld_string_make(line.p + t2 + 1, line.len - t2 - 1), &failed);
	if (failed || raw.len == 0) return false;
	const dd_string add = ld_string_make(line.p, t1);
	const dd_string remove = ld_string_make(line.p + t1 + 1, t2 - t1 - 1);
	const int32_t added = dd_string_eq(add, dd_string_cstr("-")) ? 0 : parse_i32(add);
	const int32_t removed = dd_string_eq(remove, dd_string_cstr("-")) ? 0 : parse_i32(remove);

	const uint32_t id = intern(p, raw, &failed);
	if (failed || grow(p->arena, (void**)&p->touches, p->touch_count, &p->touch_cap, sizeof *p->touches,
	                   _Alignof(rt_git_touch)) != DD_OK)
		return false;
	p->touches[p->touch_count++] = (rt_git_touch){id, added, removed};
	draft_commit* current = &p->commits[p->commit_count - 1];
	++current->touch_count;
	current->total_added += added;
	current->total_removed += removed;
	return true;
}

// ---- Finishing: churn, days, bursts and couples -------------------------------------------------------------------------

static int32_t cmp_commit_newest(const void* a, const void* b, void* ctx)
{
	(void)ctx;
	const draft_commit* x = a;
	const draft_commit* y = b;
	return x->timestamp > y->timestamp ? -1 : x->timestamp < y->timestamp ? 1 : 0;
}

// The area a burst is labelled with: the top-level folder most of its changes are in, the earliest seen on a tie.
static dd_string area_label(rt_git_parser* p, const size_t first, const size_t last, bool* failed)
{
	typedef struct area
	{
		dd_string name;
		uint32_t count;
	} area;
	const size_t cap = 64;
	area* areas = dd_arena_alloc(p->arena, cap * sizeof *areas, _Alignof(area));
	size_t n = 0;
	if (areas == NULL)
	{
		*failed = true;
		return ld_string_make(NULL, 0);
	}
	for (size_t ci = first; ci < last && ci < p->commit_count; ++ci)
	{
		const draft_commit* c = &p->commits[ci];
		for (uint32_t t = 0; t < c->touch_count; ++t)
		{
			const dd_string path = p->paths[p->touches[c->first_touch + t].path];
			size_t end = 0;
			while (end < path.len && path.p[end] != '/') ++end;
			const dd_string name = ld_string_make(path.p, end);
			size_t k = 0;
			while (k < n && !dd_string_eq(areas[k].name, name)) ++k;
			if (k == n)
			{
				if (n == cap) continue;
				areas[n].name = name;
				areas[n].count = 0;
				++n;
			}
			++areas[k].count;
		}
	}
	dd_string best = ld_string_make(NULL, 0);
	uint32_t best_count = 0;
	for (size_t k = 0; k < n; ++k)
		if (areas[k].count > best_count)
		{
			best = areas[k].name;
			best_count = areas[k].count;
		}

	if (first < p->commit_count && p->commits[first].subject.len > 0 && last - first == 1)
	{
		const dd_string subject = p->commits[first].subject;
		if (subject.len <= RT_GIT_SUBJECT_MAX) return subject;
		uint8_t* cut = dd_arena_alloc_uninit(p->arena, RT_GIT_SUBJECT_KEEP + 3, 1);
		if (cut == NULL)
		{
			*failed = true;
			return ld_string_make(NULL, 0);
		}
		memcpy(cut, subject.p, RT_GIT_SUBJECT_KEEP);
		memcpy(cut + RT_GIT_SUBJECT_KEEP, "...", 3);
		return ld_string_make(cut, RT_GIT_SUBJECT_KEEP + 3);
	}
	if (best.len > 0) return best;
	return p->name;
}

// Distinct path ids touched by commits [first, last), counted once each by stamping them with a fresh stamp.
static size_t distinct_files(rt_git_parser* p, const size_t first, const size_t last, uint32_t* stamps, uint32_t stamp)
{
	size_t count = 0;
	for (size_t ci = first; ci < last && ci < p->commit_count; ++ci)
	{
		const draft_commit* c = &p->commits[ci];
		for (uint32_t t = 0; t < c->touch_count; ++t)
		{
			const uint32_t id = p->touches[c->first_touch + t].path;
			if (stamps[id] != stamp)
			{
				stamps[id] = stamp;
				++count;
			}
		}
	}
	return count;
}

static int32_t cmp_couple_key(const void* a, const void* b, void* ctx)
{
	(void)ctx;
	const uint64_t x = *(const uint64_t*)a;
	const uint64_t y = *(const uint64_t*)b;
	return x < y ? -1 : x > y ? 1 : 0;
}

static int32_t cmp_couple(const void* a, const void* b, void* ctx)
{
	(void)ctx;
	const rt_git_couple* x = a;
	const rt_git_couple* y = b;
	if (x->shared_commits != y->shared_commits) return x->shared_commits > y->shared_commits ? -1 : 1;
	if (x->strength != y->strength) return x->strength > y->strength ? -1 : 1;
	if (x->path_a != y->path_a) return x->path_a < y->path_a ? -1 : 1;
	return x->path_b < y->path_b ? -1 : x->path_b > y->path_b ? 1 : 0;
}

static int32_t cmp_path_id(const void* a, const void* b, void* ctx)
{
	const dd_string* paths = ctx;
	const uint32_t x = *(const uint32_t*)a;
	const uint32_t y = *(const uint32_t*)b;
	const dd_string s = paths[x];
	const dd_string t = paths[y];
	const size_t n = s.len < t.len ? s.len : t.len;
	const int32_t c = n == 0 ? 0 : memcmp(s.p, t.p, n);
	if (c != 0) return c;
	return s.len < t.len ? -1 : s.len > t.len ? 1 : 0;
}

dd_status rt_git_parser_finish(rt_git_parser* p, const uint32_t max_commits, const int32_t today)
{
	if (p->finished) return DD_OK;
	p->truncated = max_commits > 0 && p->commit_count >= max_commits;
	p->finished = true;
	dd_arena* arena = p->arena;

	// The commits are newest first, stably: the order of git's log among equal times
	uint8_t* tmp = dd_arena_alloc_uninit(arena, (p->commit_count + 1) * sizeof(draft_commit), _Alignof(draft_commit));
	if (tmp == NULL) return DD_NO_MEMORY;
	sort_records((uint8_t*)p->commits, p->commit_count, sizeof *p->commits, cmp_commit_newest, NULL, tmp);

	p->churn = dd_arena_alloc(arena, (p->path_count + 1) * sizeof *p->churn, _Alignof(rt_git_churn));
	p->sums = dd_arena_alloc(arena, (p->path_count + 1) * sizeof *p->sums, _Alignof(uint32_t));
	uint32_t* stamps = dd_arena_alloc(arena, (p->path_count + 1) * sizeof *stamps, _Alignof(uint32_t));
	p->sorted = dd_arena_alloc(arena, (p->path_count + 1) * sizeof *p->sorted, _Alignof(uint32_t));
	if (p->churn == NULL || p->sums == NULL || stamps == NULL || p->sorted == NULL) return DD_NO_MEMORY;

	// Churn: each file's commits, its lines and its first and last day
	const uint32_t cutoff = (uint32_t)(today > 90 ? today - 90 : 0);
	for (size_t ci = 0; ci < p->commit_count; ++ci)
	{
		const draft_commit* c = &p->commits[ci];
		for (uint32_t t = 0; t < c->touch_count; ++t)
		{
			const rt_git_touch* touch = &p->touches[c->first_touch + t];
			rt_git_churn* fc = &p->churn[touch->path];
			++fc->commits;
			if (c->day >= cutoff) ++fc->recent_commits_90d;
			fc->added += touch->added > 0 ? touch->added : 0;
			fc->removed += touch->removed > 0 ? touch->removed : 0;
			if (fc->first_day == 0 || c->day < fc->first_day) fc->first_day = c->day;
			if (c->day > fc->last_day) fc->last_day = c->day;
		}
	}

	// Days: the commits of one day are consecutive, as the log orders them
	size_t groups = 0;
	for (size_t ci = 0; ci < p->commit_count;)
	{
		const uint32_t day = p->commits[ci].day;
		while (ci < p->commit_count && p->commits[ci].day == day) ++ci;
		++groups;
	}
	p->days = dd_arena_alloc(arena, (groups + 1) * sizeof *p->days, _Alignof(rt_git_day));
	if (p->days == NULL) return DD_NO_MEMORY;
	uint32_t stamp = 0;
	for (size_t ci = 0; ci < p->commit_count;)
	{
		const uint32_t day = p->commits[ci].day;
		rt_git_day* d = &p->days[p->day_count++];
		memset(d, 0, sizeof *d);
		d->day = day;
		d->first_commit = (uint32_t)ci;
		++stamp;
		while (ci < p->commit_count && p->commits[ci].day == day)
		{
			const draft_commit* c = &p->commits[ci];
			++d->commits;
			d->added += c->total_added;
			d->removed += c->total_removed;
			for (uint32_t t = 0; t < c->touch_count; ++t)
			{
				const uint32_t id = p->touches[c->first_touch + t].path;
				if (stamps[id] == stamp) continue;
				stamps[id] = stamp;
				++d->files_touched;
				const dd_string path = p->paths[id];
				size_t slash = path.len;
				while (slash > 0 && path.p[slash - 1] != '/') --slash;
				const rt_code_category category = rt_code_category_of(ld_string_make(path.p + slash, path.len - slash));
				++d->category_touches[category];
			}
			++ci;
		}
		d->commit_count = (uint32_t)ci - d->first_commit;
	}

	// Bursts: runs of active days with no gap over two quiet days, kept when they hold two commits or forty lines
	p->bursts = dd_arena_alloc(arena, (p->day_count + 1) * sizeof *p->bursts, _Alignof(rt_git_burst));
	if (p->bursts == NULL) return DD_NO_MEMORY;
	bool failed = false;
	for (size_t di = 0; di < p->day_count;)
	{
		size_t end = di + 1;
		while (end < p->day_count && p->days[end - 1].day >= p->days[end].day &&
		       p->days[end - 1].day - p->days[end].day <= 2)
			++end;

		uint32_t total_commits = 0;
		int64_t total_added = 0;
		int64_t total_removed = 0;
		for (size_t k = di; k < end; ++k)
		{
			total_commits += p->days[k].commits;
			total_added += p->days[k].added;
			total_removed += p->days[k].removed;
		}
		const size_t first = p->days[di].first_commit;
		const size_t last = (size_t)p->days[end - 1].first_commit + p->days[end - 1].commit_count;
		if (total_commits >= 2 || total_added + total_removed >= 40)
		{
			draft_burst* b = &p->bursts[p->burst_count++];
			memset(b, 0, sizeof *b);
			b->last_day = p->days[di].day;
			b->first_day = p->days[end - 1].day;
			b->commits = total_commits;
			++stamp;
			b->files_touched = (uint32_t)distinct_files(p, first, last, stamps, stamp);
			b->added = total_added;
			b->removed = total_removed;
			b->label = area_label(p, first, last, &failed);
			b->newest_hash = p->commits[first].hash;
			b->oldest_hash = p->commits[last - 1].hash;
		}
		di = end;
	}
	if (failed) return DD_NO_MEMORY;

	// Temporal couples: two files that changed in one commit of two to twenty-five files, counted over the history
	size_t pair_cap = 0;
	for (size_t ci = 0; ci < p->commit_count; ++ci)
	{
		const size_t n = p->commits[ci].touch_count;
		if (n >= 2 && n <= RT_GIT_COUPLE_TOUCHES_MAX) pair_cap += n * (n - 1) / 2;
	}
	uint64_t* keys = dd_arena_alloc(arena, (pair_cap + 1) * sizeof *keys, _Alignof(uint64_t));
	uint64_t* key_tmp = dd_arena_alloc(arena, (pair_cap + 1) * sizeof *keys, _Alignof(uint64_t));
	if (keys == NULL || key_tmp == NULL) return DD_NO_MEMORY;
	size_t key_count = 0;
	for (size_t ci = 0; ci < p->commit_count; ++ci)
	{
		const draft_commit* c = &p->commits[ci];
		if (c->touch_count < 2 || c->touch_count > RT_GIT_COUPLE_TOUCHES_MAX) continue;
		uint32_t ids[RT_GIT_COUPLE_TOUCHES_MAX];
		for (uint32_t t = 0; t < c->touch_count; ++t)
		{
			// insertion into the sorted list of this commit's paths
			const uint32_t id = p->touches[c->first_touch + t].path;
			uint32_t at = t;
			while (at > 0 && ids[at - 1] > id)
			{
				ids[at] = ids[at - 1];
				--at;
			}
			ids[at] = id;
		}
		size_t m = 0;
		for (uint32_t t = 0; t < c->touch_count; ++t)
			if (m == 0 || ids[m - 1] != ids[t]) ids[m++] = ids[t];
		for (size_t i = 0; i + 1 < m; ++i)
			for (size_t j = i + 1; j < m; ++j) keys[key_count++] = ((uint64_t)ids[i] << 32) | ids[j];
	}
	sort_records((uint8_t*)keys, key_count, sizeof *keys, cmp_couple_key, NULL, (uint8_t*)key_tmp);

	p->couples = dd_arena_alloc(arena, (key_count + 1) * sizeof *p->couples, _Alignof(rt_git_couple));
	if (p->couples == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < key_count;)
	{
		size_t j = i;
		while (j < key_count && keys[j] == keys[i]) ++j;
		const uint32_t shared = (uint32_t)(j - i);
		i = j;
		if (shared < RT_GIT_COUPLE_SHARED_MIN) continue;
		const uint32_t a = (uint32_t)(keys[j - 1] >> 32);
		const uint32_t b = (uint32_t)(keys[j - 1] & 0xFFFFFFFFu);
		if (a >= p->path_count || b >= p->path_count) continue;
		const uint32_t denom = p->churn[a].commits < p->churn[b].commits ? p->churn[a].commits : p->churn[b].commits;
		if (denom == 0) continue;
		const float strength = (float)shared / (float)denom;
		if (strength < RT_GIT_COUPLE_STRENGTH_MIN) continue;
		p->couples[p->couple_count++] = (rt_git_couple){a, b, (uint16_t)(shared < 65535u ? shared : 65535u), 0,
		                                                strength};
		// The sums count every qualifying couple, as the C++ program has it, before the list is kept to its length
		p->sums[a] += shared;
		p->sums[b] += shared;
	}
	sort_records((uint8_t*)p->couples, p->couple_count, sizeof *p->couples, cmp_couple, NULL,
	             (uint8_t*)dd_arena_alloc(arena, (p->couple_count + 1) * sizeof *p->couples, _Alignof(rt_git_couple)));
	if (p->couple_count > RT_GIT_COUPLE_KEEP) p->couple_count = RT_GIT_COUPLE_KEEP;

	for (size_t id = 0; id < p->path_count; ++id) p->sorted[id] = (uint32_t)id;
	sort_records((uint8_t*)p->sorted, p->path_count, sizeof *p->sorted, cmp_path_id, p->paths,
	             (uint8_t*)dd_arena_alloc(arena, (p->path_count + 1) * sizeof *p->sorted, _Alignof(uint32_t)));
	return DD_OK;
}

// ---- The histories block (RGIT) ---------------------------------------------------------------------------------------------

#define RT_GIT_MAGIC UINT32_C(0x54494752) /* RGIT */
#define RT_GIT_LAYOUT 1u
#define RT_GIT_SNAPSHOT_MAGIC UINT32_C(0x4E534752) /* RGSN */

typedef struct pack_draft
{
	rt_git_parser* const* parsers;
	size_t count;
} pack_draft;

// Packs count plain records and returns where they lie.
static dd_span pack_plain(dd_packer* p, const void* src, const size_t count, const size_t size, const size_t align)
{
	const dd_span ref = dd_pack_array(p, count, size, align);
	void* dst = dd_packer_records(p, ref);
	if (dst != NULL && count != 0) memcpy(dst, src, count * size);
	return ref;
}

static void layout_histories(dd_packer* p, const void* draft)
{
	const pack_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(rt_git_block), _Alignof(rt_git_block));
	const dd_span repos = dd_pack_array(p, d->count, sizeof(rt_git_repo_info), _Alignof(rt_git_repo_info));
	rt_git_block* hdr = dd_packer_at(p, head);
	rt_git_repo_info* slots = dd_packer_records(p, repos);
	if (hdr != NULL)
	{
		hdr->repo_count = (uint32_t)d->count;
		hdr->repos = repos;
	}

	for (size_t i = 0; i < d->count; ++i)
	{
		const rt_git_parser* r = d->parsers[i];
		rt_git_repo_info info;
		memset(&info, 0, sizeof info);
		info.name = dd_pack_string(p, r->name);
		info.path = dd_pack_string(p, r->path);
		info.truncated = r->truncated ? 1u : 0u;

		info.paths = dd_pack_array(p, r->path_count, sizeof(dd_ref), _Alignof(dd_ref));
		dd_ref* path_refs = dd_packer_records(p, info.paths);
		for (size_t id = 0; id < r->path_count; ++id)
		{
			const dd_ref s = dd_pack_string(p, r->paths[id]);
			if (path_refs != NULL) path_refs[id] = s;
		}
		info.sorted = pack_plain(p, r->sorted, r->path_count, sizeof(uint32_t), _Alignof(uint32_t));

		info.commits = dd_pack_array(p, r->commit_count, sizeof(rt_git_commit), _Alignof(rt_git_commit));
		rt_git_commit* commit_slots = dd_packer_records(p, info.commits);
		for (size_t c = 0; c < r->commit_count; ++c)
		{
			const draft_commit* dc = &r->commits[c];
			rt_git_commit out;
			memset(&out, 0, sizeof out);
			out.hash = dd_pack_string(p, dc->hash);
			out.author = dd_pack_string(p, dc->author);
			out.subject = dd_pack_string(p, dc->subject);
			out.timestamp = dc->timestamp;
			out.day = dc->day;
			out.first_touch = dc->first_touch;
			out.touch_count = dc->touch_count;
			out.total_added = dc->total_added;
			out.total_removed = dc->total_removed;
			if (commit_slots != NULL) commit_slots[c] = out;
		}

		info.touches = pack_plain(p, r->touches, r->touch_count, sizeof(rt_git_touch), _Alignof(rt_git_touch));
		info.churn = pack_plain(p, r->churn, r->path_count, sizeof(rt_git_churn), _Alignof(rt_git_churn));
		info.days = pack_plain(p, r->days, r->day_count, sizeof(rt_git_day), _Alignof(rt_git_day));

		info.bursts = dd_pack_array(p, r->burst_count, sizeof(rt_git_burst), _Alignof(rt_git_burst));
		rt_git_burst* burst_slots = dd_packer_records(p, info.bursts);
		for (size_t b = 0; b < r->burst_count; ++b)
		{
			const draft_burst* db = &r->bursts[b];
			rt_git_burst out;
			memset(&out, 0, sizeof out);
			out.label = dd_pack_string(p, db->label);
			out.oldest_hash = dd_pack_string(p, db->oldest_hash);
			out.newest_hash = dd_pack_string(p, db->newest_hash);
			out.added = db->added;
			out.removed = db->removed;
			out.first_day = db->first_day;
			out.last_day = db->last_day;
			out.commits = db->commits;
			out.files_touched = db->files_touched;
			if (burst_slots != NULL) burst_slots[b] = out;
		}

		info.couples = pack_plain(p, r->couples, r->couple_count, sizeof(rt_git_couple), _Alignof(rt_git_couple));
		info.sums = pack_plain(p, r->sums, r->path_count, sizeof(uint32_t), _Alignof(uint32_t));
		if (slots != NULL) slots[i] = info;
	}
}

dd_status rt_git_pack(rt_git_parser* const* parsers, const size_t count, const dd_block** out)
{
	const pack_draft d = {parsers, count};
	*out = rt_pack(layout_histories, &d, RT_GIT_MAGIC, RT_GIT_LAYOUT);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

// ---- Reading the histories block ----------------------------------------------------------------------------------------

size_t rt_git_repo_count(const dd_block* histories)
{
	return histories != NULL ? ((const rt_git_block*)histories)->repo_count : 0;
}

const rt_git_repo_info* rt_git_repo_at(const dd_block* histories, const size_t index)
{
	if (histories == NULL) return NULL;
	const rt_git_block* hdr = (const rt_git_block*)histories;
	size_t count = 0;
	const rt_git_repo_info* repos = dd_block_array(histories, hdr->repos, sizeof *repos, _Alignof(rt_git_repo_info),
	                                               &count);
	return index < count ? &repos[index] : NULL;
}

static int32_t compare_bytes(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int32_t c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	if (c != 0) return c;
	return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

const rt_git_repo_info* rt_git_repo_named(const dd_block* histories, const dd_string path)
{
	const size_t count = rt_git_repo_count(histories);
	for (size_t i = 0; i < count; ++i)
	{
		const rt_git_repo_info* repo = rt_git_repo_at(histories, i);
		if (repo == NULL) return NULL;
		if (rt_path_compare(dd_block_string(histories, repo->path), path) == 0) return repo;
	}
	return NULL;
}

dd_string rt_git_path_at(const dd_block* histories, const rt_git_repo_info* repo, const uint32_t path)
{
	size_t count = 0;
	const dd_ref* refs = dd_block_array(histories, repo->paths, sizeof *refs, _Alignof(dd_ref), &count);
	if (refs == NULL || path >= count) return ld_string_make(NULL, 0);
	return dd_block_string(histories, refs[path]);
}

const rt_git_commit* rt_git_commits(const dd_block* histories, const rt_git_repo_info* repo, size_t* count)
{
	return dd_block_array(histories, repo->commits, sizeof(rt_git_commit), _Alignof(rt_git_commit), count);
}

const rt_git_touch* rt_git_touches(const dd_block* histories, const rt_git_repo_info* repo, size_t* count)
{
	return dd_block_array(histories, repo->touches, sizeof(rt_git_touch), _Alignof(rt_git_touch), count);
}

const rt_git_churn* rt_git_churn_of(const dd_block* histories, const rt_git_repo_info* repo, const dd_string path)
{
	size_t count = 0;
	const uint32_t* sorted = dd_block_array(histories, repo->sorted, sizeof *sorted, _Alignof(uint32_t), &count);
	const rt_git_churn* churn = dd_block_array(histories, repo->churn, sizeof *churn, _Alignof(rt_git_churn), &count);
	if (sorted == NULL || churn == NULL) return NULL;
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int32_t c = compare_bytes(rt_git_path_at(histories, repo, sorted[mid]), path);
		if (c == 0) return &churn[sorted[mid]];
		if (c < 0) lo = mid + 1;
		else hi = mid;
	}
	return NULL;
}

const rt_git_day* rt_git_days(const dd_block* histories, const rt_git_repo_info* repo, size_t* count)
{
	return dd_block_array(histories, repo->days, sizeof(rt_git_day), _Alignof(rt_git_day), count);
}

const rt_git_day* rt_git_day_of(const dd_block* histories, const rt_git_repo_info* repo, const uint32_t day)
{
	size_t count = 0;
	const rt_git_day* days = rt_git_days(histories, repo, &count);
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (days[mid].day == day) return &days[mid];
		if (days[mid].day > day) lo = mid + 1; // newest first
		else hi = mid;
	}
	return NULL;
}

const rt_git_burst* rt_git_bursts(const dd_block* histories, const rt_git_repo_info* repo, size_t* count)
{
	return dd_block_array(histories, repo->bursts, sizeof(rt_git_burst), _Alignof(rt_git_burst), count);
}

const rt_git_couple* rt_git_couples(const dd_block* histories, const rt_git_repo_info* repo, size_t* count)
{
	return dd_block_array(histories, repo->couples, sizeof(rt_git_couple), _Alignof(rt_git_couple), count);
}

// ---- History browser ------------------------------------------------------------------------------------------------

enum
{
	RT_GIT_BROWSER_MAGIC = 0x42544752, // RGTB
	RT_GIT_READ_TIMEOUT = 30000,
	RT_GIT_PATCH_MAX = 8 * 1024 * 1024
};

typedef struct browser_block
{
	dd_block block;
	dd_span entries;
	dd_span files;
	dd_ref patch;
	uint32_t more;
} browser_block;

typedef struct browser_entry
{
	const rt_git_source* source;
	dd_string hash;
	dd_string author;
	dd_string subject;
	int64_t timestamp;
} browser_entry;

typedef struct browser_file
{
	dd_string path;
	dd_string old_path;
	char status;
} browser_file;

typedef struct browser_read
{
	const rt_git_reader* reader;
	dd_arena arena; // separate from the process scratch, which the runner restores
	dd_status status;
	const rt_git_source* source;
	browser_entry* entries;
	size_t entry_count;
	size_t entry_cap;
	bool more;
	browser_file* files;
	size_t file_count;
	size_t file_cap;
	dd_memory_file patch;
} browser_read;

static void layout_browser(dd_packer* p, const void* draft)
{
	const browser_read* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(browser_block), _Alignof(browser_block));
	const dd_span entries = dd_pack_array(p, d->entry_count, sizeof(rt_git_entry), _Alignof(rt_git_entry));
	const dd_span files = dd_pack_array(p, d->file_count, sizeof(rt_git_file), _Alignof(rt_git_file));
	const dd_ref patch = dd_pack_string(p, ld_string_make(d->patch.p, d->patch.len));
	browser_block* hdr = dd_packer_at(p, head);
	if (hdr != NULL)
	{
		hdr->entries = entries;
		hdr->files = files;
		hdr->patch = patch;
		hdr->more = d->more ? 1u : 0u;
	}
	rt_git_entry* rows = dd_packer_records(p, entries);
	for (size_t i = 0; i < d->entry_count; ++i)
	{
		const browser_entry* e = &d->entries[i];
		rt_git_entry row;
		row.name = dd_pack_string(p, e->source->name);
		row.repo = dd_pack_string(p, e->source->path);
		row.hash = dd_pack_string(p, e->hash);
		row.author = dd_pack_string(p, e->author);
		row.subject = dd_pack_string(p, e->subject);
		row.timestamp = e->timestamp;
		if (rows != NULL) rows[i] = row;
	}
	rt_git_file* items = dd_packer_records(p, files);
	for (size_t i = 0; i < d->file_count; ++i)
	{
		rt_git_file item = {0};
		item.path = dd_pack_string(p, d->files[i].path);
		item.old_path = dd_pack_string(p, d->files[i].old_path);
		item.status = d->files[i].status;
		if (items != NULL) items[i] = item;
	}
}

const rt_git_entry* rt_git_entries(const dd_block* result, size_t* count)
{
	const browser_block* b = (const browser_block*)result;
	*count = 0;
	if (b == NULL || result->magic != RT_GIT_BROWSER_MAGIC) return NULL;
	return dd_block_array(result, b->entries, sizeof(rt_git_entry), _Alignof(rt_git_entry), count);
}

bool rt_git_more(const dd_block* result)
{
	return result != NULL && result->magic == RT_GIT_BROWSER_MAGIC && ((const browser_block*)result)->more != 0;
}

const rt_git_file* rt_git_files(const dd_block* result, size_t* count)
{
	const browser_block* b = (const browser_block*)result;
	*count = 0;
	if (b == NULL || result->magic != RT_GIT_BROWSER_MAGIC) return NULL;
	return dd_block_array(result, b->files, sizeof(rt_git_file), _Alignof(rt_git_file), count);
}

dd_string rt_git_patch_text(const dd_block* result)
{
	if (result == NULL || result->magic != RT_GIT_BROWSER_MAGIC) return ld_string_make(NULL, 0);
	return dd_block_string(result, ((const browser_block*)result)->patch);
}

static bool browser_stopped(browser_read* d)
{
	if (d->status == DD_OK && d->reader->cancelled != NULL && d->reader->cancelled(d->reader->ctx))
		d->status = DD_CANCELLED;
	return d->status != DD_OK;
}

static dd_status browser_finish(browser_read* d, const dd_block** out)
{
	if (!browser_stopped(d))
	{
		*out = rt_pack(layout_browser, d, RT_GIT_BROWSER_MAGIC, RT_GIT_LAYOUT);
		if (*out == NULL) d->status = DD_NO_MEMORY;
	}
	dd_arena_free(&d->arena);
	return d->status;
}

static dd_status browser_run(browser_read* d, const dd_string repo, const dd_slice_string args,
                             void (*on_line)(void*, dd_string), dd_arena* scratch)
{
	if (browser_stopped(d)) return d->status;
	if (d->reader->git.len == 0) return DD_NOT_FOUND;
	if (!rt_path_is_usable(repo)) return DD_INVALID_ARGUMENT;
	const rt_proc_request request = {.program = d->reader->git,
	                                 .args = ld_view_string_make(args.p, args.len),
	                                 .folder = repo,
	                                 .on_line = on_line,
	                                 .ctx = d,
	                                 .timeout_ms = RT_GIT_READ_TIMEOUT};
	const rt_seams* seams = rt_seams_get();
	int32_t code = -1;
	dd_error error = {0};
	const dd_status status = seams->run_process(seams->ctx, &request, scratch, &code, &error);
	if (browser_stopped(d)) return d->status;
	if (status != DD_OK) return status;
	return code == 0 ? DD_OK : DD_IO;
}

static bool is_nul(const uint8_t c)
{
	return c == 0;
}

static void timeline_line(void* ctx, const dd_string line)
{
	browser_read* d = ctx;
	if (browser_stopped(d)) return;
	// NUL, not tab: both the author and subject can contain tabs.
	const size_t h = find_byte(line, 0, is_nul);
	const size_t t = find_byte(line, h + 1, is_nul);
	const size_t a = find_byte(line, t + 1, is_nul);
	if (a == line.len || !object_id(ld_string_make(line.p, h))) return;
	uint64_t stamp = 0;
	if (!parse_size(ld_string_make(line.p + h + 1, t - h - 1), &stamp) || stamp > INT64_MAX) return;
	void* array = d->entries;
	d->status = grow(&d->arena, &array, d->entry_count, &d->entry_cap, sizeof(browser_entry), _Alignof(browser_entry));
	if (d->status != DD_OK) return;
	d->entries = array;
	const dd_string copy = dd_arena_string(&d->arena, line);
	if (copy.p == NULL)
	{
		d->status = DD_NO_MEMORY;
		return;
	}
	browser_entry* e = &d->entries[d->entry_count++];
	e->source = d->source;
	e->hash = ld_string_make(copy.p, h);
	e->timestamp = (int64_t)stamp;
	e->author = ld_string_make(copy.p + t + 1, a - t - 1);
	e->subject = ld_string_make(copy.p + a + 1, copy.len - a - 1);
}

static int32_t cmp_browser_entry(const void* a, const void* b, void* ctx)
{
	(void)ctx;
	const browser_entry* x = a;
	const browser_entry* y = b;
	return x->timestamp > y->timestamp ? -1 : x->timestamp < y->timestamp ? 1 : 0;
}

dd_status rt_git_timeline(const rt_git_reader* reader, const rt_git_source* repos, const size_t count,
                          const uint32_t limit, const dd_block** out)
{
	*out = NULL;
	if (limit == 0 || limit >= INT32_MAX || (count != 0 && repos == NULL)) return DD_INVALID_ARGUMENT;
	browser_read d = {.reader = reader};
	dd_arena_init_growable(&d.arena, rt_alloc(), RT_GIT_CHUNK);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_GIT_CHUNK);
	size_t succeeded = 0;
	dd_status last_error = DD_OK;
	for (size_t i = 0; i < count && !browser_stopped(&d); ++i)
	{
		d.source = &repos[i];
		const size_t before = d.entry_count;
		dd_slice_string args;
		d.status = rt_git_timeline_arguments(repos[i].path, limit, &scratch, &args);
		if (d.status != DD_OK) break;
		const dd_status status = browser_run(&d, repos[i].path, args, timeline_line, &scratch);
		if (status == DD_OK) ++succeeded;
		else
		{
			// An unborn HEAD or unavailable checkout must not hide the other repositories.
			d.entry_count = before;
			last_error = status;
			if (status == DD_NO_MEMORY || status == DD_CANCELLED) d.status = status;
		}
	}
	if (succeeded == 0 && d.status == DD_OK) d.status = last_error;
	if (!browser_stopped(&d) && d.entry_count > 1)
	{
		// Stable for equal timestamps: workspace order, then Git's order within each repository.
		uint8_t* tmp = dd_arena_array(&scratch, d.entry_count, sizeof(browser_entry), _Alignof(browser_entry));
		if (tmp == NULL) d.status = DD_NO_MEMORY;
		else sort_records((uint8_t*)d.entries, d.entry_count, sizeof(browser_entry), cmp_browser_entry, NULL, tmp);
		d.more = d.entry_count > limit;
		if (d.more) d.entry_count = limit;
	}
	dd_arena_free(&scratch);
	return browser_finish(&d, out);
}

static void changed_file_line(void* ctx, const dd_string line)
{
	browser_read* d = ctx;
	if (browser_stopped(d) || line.len < 3) return;
	const size_t first = find_byte(line, 0, is_tab);
	if (first == line.len || first == 0) return;
	browser_file file = {.status = (char)line.p[0]};
	size_t start = first + 1;
	if (file.status == 'R' || file.status == 'C')
	{
		const size_t second = find_byte(line, start, is_tab);
		if (second == line.len) return;
		d->status = rt_status_unquote(ld_string_make(line.p + start, second - start), &d->arena, &file.old_path);
		if (d->status != DD_OK || !git_relative_path(file.old_path)) return;
		start = second + 1;
	}
	else if (first != 1 || strchr("ADMT", file.status) == NULL) return;
	d->status = rt_status_unquote(ld_string_make(line.p + start, line.len - start), &d->arena, &file.path);
	if (d->status != DD_OK || !git_relative_path(file.path)) return;
	void* array = d->files;
	d->status = grow(&d->arena, &array, d->file_count, &d->file_cap, sizeof(browser_file), _Alignof(browser_file));
	if (d->status != DD_OK) return;
	d->files = array;
	d->files[d->file_count++] = file;
}

static void patch_line(void* ctx, const dd_string line)
{
	browser_read* d = ctx;
	if (browser_stopped(d)) return;
	if (line.len >= RT_GIT_PATCH_MAX - d->patch.len)
	{
		d->status = DD_LIMIT;
		return;
	}
	d->status = dd_memory_file_reserve(&d->patch, d->patch.len + line.len + 1);
	if (d->status != DD_OK) return;
	if (line.len != 0) memcpy(d->patch.p + d->patch.len, line.p, line.len);
	d->patch.len += line.len;
	d->patch.p[d->patch.len++] = '\n';
}

static dd_status read_changes(const rt_git_reader* reader, const dd_string repo, const dd_string hash,
                              const dd_string path, const dd_string old_path, const dd_block** out)
{
	*out = NULL;
	browser_read d = {.reader = reader};
	dd_arena_init_growable(&d.arena, rt_alloc(), RT_GIT_CHUNK);
	dd_memory_file_growable(&d.patch, &d.arena);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_GIT_CHUNK);
	dd_slice_string args;
	d.status = rt_git_changes_arguments(repo, hash, path, old_path, &scratch, &args);
	if (d.status == DD_OK)
		d.status = browser_run(&d, repo, args, path.len == 0 ? changed_file_line : patch_line, &scratch);
	dd_arena_free(&scratch);
	return browser_finish(&d, out);
}

dd_status rt_git_changed_files(const rt_git_reader* reader, const dd_string repo, const dd_string hash,
                               const dd_block** out)
{
	return read_changes(reader, repo, hash, (dd_string){0}, (dd_string){0}, out);
}

dd_status rt_git_patch(const rt_git_reader* reader, const dd_string repo, const dd_string hash, const dd_string path,
                       const dd_string old_path, const dd_block** out)
{
	*out = NULL;
	if (!git_relative_path(path) || (old_path.len != 0 && !git_relative_path(old_path))) return DD_INVALID_ARGUMENT;
	return read_changes(reader, repo, hash, path, old_path, out);
}

// ---- The job: one git log run per repository, parsed into one histories block ----------------------------------------

typedef struct snapshot_repo
{
	dd_ref name;
	dd_ref path;
} snapshot_repo;

typedef struct snapshot
{
	dd_block block;
	uint32_t count;
	int32_t today;
	dd_ref git;
	dd_span repos;
} snapshot;

typedef struct snapshot_draft
{
	const rt_repo* repos;
	size_t count;
	dd_string git;
	int32_t today;
} snapshot_draft;

static void layout_snapshot(dd_packer* p, const void* draft)
{
	const snapshot_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(snapshot), _Alignof(snapshot));
	const dd_span repos = dd_pack_array(p, d->count, sizeof(snapshot_repo), _Alignof(snapshot_repo));
	const dd_ref git = dd_pack_string(p, d->git);
	snapshot* hdr = dd_packer_at(p, head);
	snapshot_repo* slots = dd_packer_records(p, repos);
	if (hdr != NULL)
	{
		hdr->count = (uint32_t)d->count;
		hdr->today = d->today;
		hdr->git = git;
		hdr->repos = repos;
	}
	for (size_t i = 0; i < d->count; ++i)
	{
		snapshot_repo out;
		out.name = dd_pack_string(p, d->repos[i].name);
		out.path = dd_pack_string(p, d->repos[i].path);
		if (slots != NULL) slots[i] = out;
	}
}

static dd_status build_snapshot(dd_arena* scratch, const dd_block** out)
{
	rt_app* app = rt_state();
	rt_repo* repos = dd_arena_array(scratch, app->workspace.repo_count + 1, sizeof *repos, _Alignof(rt_repo));
	if (repos == NULL) return DD_NO_MEMORY;
	size_t n = 0;
	for (size_t i = 0; i < app->workspace.repo_count; ++i)
	{
		rt_repo r;
		if (rt_workspace_repo_at(i, &r) && r.git) repos[n++] = r;
	}
	const snapshot_draft d = {repos, n, rt_git_executable(), rt_code_today_day()};
	*out = rt_pack(layout_snapshot, &d, RT_GIT_SNAPSHOT_MAGIC, RT_GIT_LAYOUT);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

static void feed_line(void* ctx, const dd_string line)
{
	(void)rt_git_parse_line(ctx, line);
}

// The worker: one git log per repository, each parsed in its own arena. The process runner restores the scratch arena it is
// given, so the parsers never live in it. The one delivery is the last use of the input.
static void history_work(void* ctx, const rt_ticket ticket)
{
	const rt_input* input = ctx;
	const snapshot* snap = (const snapshot*)input->block;
	const dd_string git = dd_block_string(input->block, snap->git);
	size_t n = 0;
	const snapshot_repo* repos = dd_block_array(input->block, snap->repos, sizeof *repos, _Alignof(snapshot_repo), &n);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_GIT_CHUNK);
	dd_arena* arenas = dd_arena_array(&scratch, n + 1, sizeof *arenas, _Alignof(dd_arena));
	rt_git_parser** parsers = dd_arena_array(&scratch, n + 1, sizeof *parsers, _Alignof(rt_git_parser*));
	rt_git_parser** present = dd_arena_array(&scratch, n + 1, sizeof *present, _Alignof(rt_git_parser*));
	size_t present_count = 0;
	const rt_seams* seams = rt_seams_get();

	for (size_t i = 0; arenas != NULL && parsers != NULL && present != NULL && i < n; ++i)
	{
		dd_arena_init_growable(&arenas[i], rt_alloc(), RT_GIT_CHUNK);
		const dd_string name = dd_block_string(input->block, repos[i].name);
		const dd_string path = dd_block_string(input->block, repos[i].path);
		rt_git_parser* parser = NULL;
		if (rt_git_parser_init(&parser, &arenas[i], name, path) != DD_OK) continue;

		dd_slice_string args;
		if (rt_git_log_arguments(path, &scratch, &args) != DD_OK) continue;
		rt_proc_request request;
		memset(&request, 0, sizeof request);
		request.program = git;
		request.args = ld_view_string_make(args.p, args.len);
		request.folder = path;
		request.on_line = feed_line;
		request.ctx = parser;
		int32_t code = -1;
		dd_error error;
		memset(&error, 0, sizeof error);
		const dd_status status = seams->run_process(seams->ctx, &request, &scratch, &code, &error);
		if (status == DD_OK && code == 0 && rt_git_parser_finish(parser, RT_GIT_LOG_MAX, snap->today) == DD_OK)
			present[present_count++] = parser;
	}

	const dd_block* result = NULL;
	if (present_count > 0 && rt_git_pack(present, present_count, &result) != DD_OK) result = NULL;
	rt_job_deliver(&rt_state()->jobs, ticket, result);

	for (size_t i = 0; arenas != NULL && i < n; ++i)
		if (arenas[i].chunk_size != 0) dd_arena_free(&arenas[i]);
	dd_arena_free(&scratch);
}

dd_status rt_git_history(void)
{
	rt_app* app = rt_state();
	rt_git_state* g = &app->history;
	rt_jobs* jobs = &app->jobs;
	(void)rt_git_locate();

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_GIT_CHUNK);
	const dd_block* snap = NULL;
	dd_status status = build_snapshot(&scratch, &snap);
	dd_arena_free(&scratch);
	if (status != DD_OK) return status;

	rt_input* input = &g->inputs[g->started % RT_JOB_QUEUE_MAX];
	// The run started RT_JOB_QUEUE_MAX runs ago still holds the slot until its take: this run is refused, nothing is overwritten
	if (!rt_input_is_free(input))
	{
		rt_block_free(snap);
		return DD_LIMIT;
	}
	rt_input_init(input, snap);
	const rt_ticket ticket = rt_job_begin(jobs, RT_JOB_HISTORY);
	status = rt_job_run_input(jobs, ticket, input, history_work, input);
	if (status == DD_OK)
	{
		++g->started;
		g->generation = ticket.generation;
	}
	else rt_input_release(input);
	return status;
}

void rt_git_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	if (ticket.generation != app->history.generation || !rt_job_is_current(&app->jobs, ticket))
	{
		rt_block_free(result);
		return;
	}
	// A run that found no repository, or where git did not start, says nothing: the histories it had stay
	if (result == NULL) return;
	rt_block_free(app->history.histories);
	app->history.histories = result;
	rt_explore_refresh();
}

void rt_git_reset(void)
{
	rt_git_state* g = &rt_state()->history;
	g->generation = 0;
	rt_block_free(g->histories);
	g->histories = NULL;
}
