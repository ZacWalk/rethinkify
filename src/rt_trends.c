// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. Code-quality trends over bounded git history (trends.cpp): each changed file's old and new text read through one
// read-only `git cat-file --batch` and measured with the declaration parser's Cognitive Complexity.
#include "rt_trends.h"

#include "rt_alloc.h"
#include "rt_app.h"
#include "rt_code.h"
#include "rt_cparse.h"
#include "rt_flow.h"
#include "rt_lang.h"
#include "rt_proc.h"
#include "rt_sort.h"

#include "libdesktop/sys/file.h"

#include <string.h>

static const uint32_t RT_TRENDS_MAGIC = UINT32_C(0x44525452);       // "RTRD"
static const uint32_t RT_TRENDS_INPUT_MAGIC = UINT32_C(0x49525452); // "RTRI"
static const uint32_t RT_TRENDS_LAYOUT = 1;
// A commit's text, read for its first parent's name; a larger one leaves the parent for git to find
static const uint64_t MAX_COMMIT_BYTES = UINT64_C(1024) * 1024;
static const uint64_t FNV_OFFSET = UINT64_C(14695981039346656037);
static const uint64_t FNV_PRIME = UINT64_C(1099511628211);

enum
{
	// Lines removed within this many days of being added are early churn
	EARLY_CHURN_DAYS = 21,
	// A Windows pipe's whole buffer, so one read takes all git has written so far
	BATCH_BUFFER_BYTES = 64 * 1024,
	// Aliases kept: a few commits and their parents, enough for one commit's files read old and new in turn
	MAX_ALIASES = 8,
	TRENDS_CHUNK = 64 * 1024,
};

_Static_assert(MAX_ALIASES == sizeof(((rt_trends_batch_reader*)0)->aliases) / sizeof(rt_trends_alias),
               "the reader keeps MAX_ALIASES aliases");

rt_trends_limits rt_trends_default_limits(void)
{
	const rt_trends_limits lim = {200, 40, UINT64_C(512) * 1024, 26, 15, 80};
	return lim;
}

// ---- Text ---------------------------------------------------------------------------------------------------------------

static dd_string sub(const dd_string s, const size_t at, const size_t len)
{
	return dd_string_make(s.p + at, len);
}

// Where part first is in text at or after from; SIZE_MAX for nowhere
static size_t find_from(const dd_string text, const size_t from, const dd_string part)
{
	if (part.len == 0 || part.len > text.len)
	{
		return SIZE_MAX;
	}
	for (size_t i = from; i + part.len <= text.len; ++i)
	{
		if (text.p[i] == part.p[0] && memcmp(text.p + i, part.p, part.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static size_t find_byte(const dd_string text, const size_t from, const uint8_t c)
{
	for (size_t i = from; i < text.len; ++i)
	{
		if (text.p[i] == c)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static bool starts(const dd_string text, const dd_string prefix)
{
	return text.len >= prefix.len && memcmp(text.p, prefix.p, prefix.len) == 0;
}

static bool ends(const dd_string text, const dd_string suffix)
{
	return text.len >= suffix.len && memcmp(text.p + text.len - suffix.len, suffix.p, suffix.len) == 0;
}

static uint8_t fold(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

// text holds part, ASCII letters in either case; part is lower case
static bool holds_folded(const dd_string text, const dd_string part)
{
	if (part.len > text.len)
	{
		return false;
	}
	for (size_t i = 0; i + part.len <= text.len; ++i)
	{
		size_t k = 0;
		while (k < part.len && fold(text.p[i + k]) == part.p[k])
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

// A test folder at the repository's top has no '/' before it
static bool top_folder(const dd_string path, const dd_string folder)
{
	if (path.len <= folder.len)
	{
		return false;
	}
	for (size_t i = 0; i < folder.len; ++i)
	{
		if (fold(path.p[i]) != folder.p[i])
		{
			return false;
		}
	}
	return true;
}

// Byte order, as std::string_view's compare
static int32_t compare_text(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int32_t c = n == 0 ? 0 : (int32_t)memcmp(a.p, b.p, n);
	if (c != 0)
	{
		return c < 0 ? -1 : 1;
	}
	return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

static uint32_t monday_of(const uint32_t day)
{
	return day - day % 7;
}

static bool is_test_path(const dd_string path)
{
	size_t slash = SIZE_MAX;
	for (size_t i = path.len; i-- > 0;)
	{
		if (path.p[i] == '/')
		{
			slash = i;
			break;
		}
	}
	const dd_string name = slash == SIZE_MAX ? path : sub(path, slash + 1, path.len - slash - 1);
	const dd_string test = DD_STR("test");
	const dd_string tests_folder = DD_STR("/tests/");
	const dd_string test_folder = DD_STR("/test/");
	const dd_string top_tests = DD_STR("tests/");
	const dd_string top_test = DD_STR("test/");
	const dd_string spec_under = DD_STR("_spec.");
	const dd_string spec_dot = DD_STR(".spec.");
	return holds_folded(name, test) || holds_folded(path, tests_folder) || holds_folded(path, test_folder) ||
	       top_folder(path, top_tests) || top_folder(path, top_test) || holds_folded(name, spec_under) ||
	       holds_folded(name, spec_dot);
}

// ---- Functions ----------------------------------------------------------------------------------------------------------

typedef struct function_info
{
	dd_string scope;
	dd_string name;
	uint32_t occurrence; // among the text's functions of this scope and name, in source order
	int32_t complexity;
	int32_t lines;
} function_info;

typedef struct function_list
{
	function_info* p;
	size_t len;
} function_list;

static int32_t same_function_compare(const void* a, const void* b)
{
	const function_info* l = a;
	const function_info* r = b;
	const int32_t c = compare_text(l->scope, r->scope);
	return c != 0 ? c : compare_text(l->name, r->name);
}

static int32_t function_compare(const function_info* l, const function_info* r)
{
	const int32_t c = same_function_compare(l, r);
	if (c != 0)
	{
		return c;
	}
	return l->occurrence < r->occurrence ? -1 : (l->occurrence > r->occurrence ? 1 : 0);
}

// The functions text defines, ordered by scope, name and occurrence, in arena; tmp is the parse's scratch, restored here
static dd_status parse_functions(const dd_string text, const rt_language lang, dd_arena* arena, dd_arena* tmp,
                                 function_list* out)
{
	out->p = NULL;
	out->len = 0;
	if (text.len == 0)
	{
		return DD_OK;
	}

	rt_names names;
	dd_status status = rt_names_init(&names, arena);
	if (status != DD_OK)
	{
		return status;
	}
	const dd_arena_mark mark = dd_arena_save(tmp);
	rt_parsed_file parsed;
	memset(&parsed, 0, sizeof parsed);
	status = lang == RT_LANG_CPP ? rt_cparse_file(text, 0, &names, NULL, NULL, tmp, arena, &parsed)
	                             : rt_lang_parse(lang, text, 0, &names, NULL, NULL, tmp, arena, &parsed);
	dd_arena_restore(tmp, mark);
	// A language the parser does not read has no functions to measure
	if (status == DD_INVALID_ARGUMENT)
	{
		return DD_OK;
	}
	if (status != DD_OK)
	{
		return status;
	}

	size_t count = 0;
	for (size_t i = 0; i < parsed.symbols.len; ++i)
	{
		const rt_symbol* s = &parsed.symbols.p[i];
		if (s->kind == RT_SYM_FUNCTION && (s->flags & RT_SYMBOL_DEFINITION) != 0)
		{
			++count;
		}
	}
	if (count == 0)
	{
		return DD_OK;
	}
	function_info* functions = dd_arena_array(arena, count, sizeof *functions, _Alignof(function_info));
	if (functions == NULL)
	{
		return DD_NO_MEMORY;
	}
	// The names table takes no more insertions, so the views of its texts last as long as the arena
	size_t n = 0;
	for (size_t i = 0; i < parsed.symbols.len; ++i)
	{
		const rt_symbol* s = &parsed.symbols.p[i];
		if (s->kind != RT_SYM_FUNCTION || (s->flags & RT_SYMBOL_DEFINITION) == 0)
		{
			continue;
		}
		function_info f;
		f.scope = rt_names_text(&names, s->scope);
		f.name = rt_names_text(&names, s->name);
		f.occurrence = 0;
		f.complexity = (int32_t)s->complexity;
		f.lines = (int32_t)(s->end_line - s->line) + 1;
		functions[n++] = f;
	}

	// Stable, so overloads are numbered in the order the text defines them
	rt_sort(functions, n, sizeof *functions, same_function_compare);
	for (size_t i = 1; i < n; ++i)
	{
		const function_info* before = &functions[i - 1];
		function_info* f = &functions[i];
		if (same_function_compare(f, before) == 0)
		{
			f->occurrence = before->occurrence + 1;
		}
	}
	out->p = functions;
	out->len = n;
	return DD_OK;
}

// ---- Duplicates and assertions ------------------------------------------------------------------------------------------

static bool is_line_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

// Inserts hash into the open-addressed set: false when it was there already
static bool set_insert(uint64_t* slots, uint8_t* used, const size_t mask, const uint64_t hash)
{
	size_t at = (size_t)(hash ^ (hash >> 32)) & mask;
	while (used[at] != 0)
	{
		if (slots[at] == hash)
		{
			return false;
		}
		at = (at + 1) & mask;
	}
	used[at] = 1;
	slots[at] = hash;
	return true;
}

// Repeated normalised 4-line windows, as Explore's find_duplicate_blocks_impl counts them in a file on disk: short, brace,
// comment, include and import lines are skipped and spaces do not count. The working memory is from scratch, restored here.
static uint32_t count_duplicate_blocks(const dd_string text, dd_arena* scratch)
{
	if (text.len < 256)
	{
		return 0;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	size_t line_cap = 1;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\n')
		{
			++line_cap;
		}
	}
	uint64_t* lines = dd_arena_array(scratch, line_cap, sizeof *lines, _Alignof(uint64_t));
	if (lines == NULL)
	{
		dd_arena_restore(scratch, mark);
		return 0;
	}

	const dd_string comment = DD_STR("//");
	const dd_string block = DD_STR("/*");
	const dd_string star = DD_STR("*");
	const dd_string include = DD_STR("#include");
	const dd_string using_ = DD_STR("using ");
	const dd_string import = DD_STR("import ");
	size_t count = 0;
	size_t pos = 0;
	while (pos < text.len)
	{
		size_t end = find_byte(text, pos, '\n');
		if (end == SIZE_MAX)
		{
			end = text.len;
		}
		dd_string line = sub(text, pos, end - pos);
		pos = end + 1;

		while (line.len > 0 && is_line_space(line.p[0]))
		{
			line = sub(line, 1, line.len - 1);
		}
		while (line.len > 0 && is_line_space(line.p[line.len - 1]))
		{
			line.len--;
		}
		if (line.len < 18 || starts(line, comment) || starts(line, block) || starts(line, star) ||
		    starts(line, include) || starts(line, using_) || starts(line, import))
		{
			continue;
		}

		uint64_t hash = FNV_OFFSET;
		for (size_t i = 0; i < line.len; ++i)
		{
			if (line.p[i] == ' ' || line.p[i] == '\t')
			{
				continue;
			}
			hash ^= line.p[i];
			hash *= FNV_PRIME;
		}
		lines[count++] = hash;
	}
	if (count < 8)
	{
		dd_arena_restore(scratch, mark);
		return 0;
	}

	size_t slot_count = 16;
	while (slot_count < count * 2)
	{
		slot_count *= 2;
	}
	uint64_t* slots = dd_arena_array(scratch, slot_count, sizeof *slots, _Alignof(uint64_t));
	uint8_t* used = dd_arena_array(scratch, slot_count, 1, 1);
	if (slots == NULL || used == NULL)
	{
		dd_arena_restore(scratch, mark);
		return 0;
	}

	uint32_t duplicates = 0;
	size_t i = 0;
	while (i + 4 <= count)
	{
		uint64_t hash = FNV_OFFSET;
		for (size_t k = 0; k < 4; ++k)
		{
			hash ^= lines[i + k];
			hash *= FNV_PRIME;
		}
		// Past the whole window after a repeat, so one longer copy is not counted at every line
		if (set_insert(slots, used, slot_count - 1, hash))
		{
			++i;
		}
		else
		{
			++duplicates;
			i += 4;
		}
	}
	dd_arena_restore(scratch, mark);
	return duplicates;
}

// What each language's tests assert with, found in the text as written
static const dd_string cpp_asserts[] = {DD_STR("ASSERT_"), DD_STR("EXPECT_"), DD_STR("REQUIRE("),
                                        DD_STR("CHECK("),  DD_STR("assert("), DD_STR("should::")};
static const dd_string rust_asserts[] = {DD_STR("assert!"), DD_STR("assert_eq!"), DD_STR("assert_ne!")};
static const dd_string csharp_asserts[] = {DD_STR("Assert.")};
static const dd_string script_asserts[] = {DD_STR("expect("), DD_STR("assert."), DD_STR("assert(")};
static const dd_string python_asserts[] = {DD_STR("assert "), DD_STR("self.assert")};

static const dd_string* assertion_tokens(const rt_language lang, size_t* count)
{
	switch (lang)
	{
	case RT_LANG_CPP: *count = sizeof cpp_asserts / sizeof cpp_asserts[0]; return cpp_asserts;
	case RT_LANG_RUST: *count = sizeof rust_asserts / sizeof rust_asserts[0]; return rust_asserts;
	case RT_LANG_CSHARP: *count = sizeof csharp_asserts / sizeof csharp_asserts[0]; return csharp_asserts;
	case RT_LANG_TYPESCRIPT: *count = sizeof script_asserts / sizeof script_asserts[0]; return script_asserts;
	case RT_LANG_PYTHON: *count = sizeof python_asserts / sizeof python_asserts[0]; return python_asserts;
	case RT_LANG_NONE:
	case RT_LANG_COUNT: *count = 0; return NULL;
	}
	*count = 0;
	return NULL;
}

static int32_t count_assertions(const dd_string text, const rt_language lang)
{
	size_t n = 0;
	const dd_string* tokens = assertion_tokens(lang, &n);
	int32_t count = 0;
	for (size_t t = 0; t < n; ++t)
	{
		for (size_t at = find_from(text, 0, tokens[t]); at != SIZE_MAX;
		     at = find_from(text, at + tokens[t].len, tokens[t]))
		{
			++count;
		}
	}
	return count;
}

// ---- The analyser -------------------------------------------------------------------------------------------------------

// A function settled this week: the first change seen of it, since commits come newest first
typedef struct settled_entry
{
	dd_string scope;
	dd_string name;
	uint32_t path_id;
	uint32_t occurrence;
} settled_entry;

// What a commit's changed files did to its week. The settled set lives in week, restored at each week's start.
typedef struct analyser
{
	const rt_trends_limits* lim;
	dd_arena* week;
	dd_arena_mark week_start;
	settled_entry* entries;
	uint32_t* slots; // open addressing: 0 is empty, else an entry's index plus one
	size_t count;
	size_t slot_count;
	bool failed;
} analyser;

static void start_week(analyser* a)
{
	dd_arena_restore(a->week, a->week_start);
	a->entries = NULL;
	a->slots = NULL;
	a->count = 0;
	a->slot_count = 0;
}

static uint64_t settled_hash(const uint32_t path_id, const function_info* f)
{
	uint64_t hash = FNV_OFFSET;
	const uint32_t numbers[2] = {path_id, f->occurrence};
	const uint8_t* bytes = (const uint8_t*)numbers;
	for (size_t i = 0; i < sizeof numbers; ++i)
	{
		hash = (hash ^ bytes[i]) * FNV_PRIME;
	}
	for (size_t i = 0; i < f->scope.len; ++i)
	{
		hash = (hash ^ f->scope.p[i]) * FNV_PRIME;
	}
	hash = (hash ^ '\n') * FNV_PRIME;
	for (size_t i = 0; i < f->name.len; ++i)
	{
		hash = (hash ^ f->name.p[i]) * FNV_PRIME;
	}
	return hash;
}

static bool settled_is(const settled_entry* e, const uint32_t path_id, const function_info* f)
{
	return e->path_id == path_id && e->occurrence == f->occurrence && dd_string_eq(e->scope, f->scope) &&
	       dd_string_eq(e->name, f->name);
}

static bool settled_grow(analyser* a)
{
	const size_t slot_count = a->slot_count == 0 ? 64 : a->slot_count * 2;
	uint32_t* slots = dd_arena_array(a->week, slot_count, sizeof *slots, _Alignof(uint32_t));
	settled_entry* entries = dd_arena_array(a->week, slot_count / 2, sizeof *entries, _Alignof(settled_entry));
	if (slots == NULL || entries == NULL)
	{
		return false;
	}
	if (a->count > 0)
	{
		memcpy(entries, a->entries, a->count * sizeof *entries);
	}
	for (size_t i = 0; i < a->count; ++i)
	{
		const function_info f = {entries[i].scope, entries[i].name, entries[i].occurrence, 0, 0};
		size_t at = (size_t)settled_hash(entries[i].path_id, &f) & (slot_count - 1);
		while (slots[at] != 0)
		{
			at = (at + 1) & (slot_count - 1);
		}
		slots[at] = (uint32_t)i + 1;
	}
	a->slots = slots;
	a->entries = entries;
	a->slot_count = slot_count;
	return true;
}

// Inserts the function: false when it was settled already this week
static bool settled_insert(analyser* a, const uint32_t path_id, const function_info* f)
{
	if ((a->count + 1) * 2 > a->slot_count && !settled_grow(a))
	{
		a->failed = true;
		return false;
	}
	const size_t mask = a->slot_count - 1;
	size_t at = (size_t)settled_hash(path_id, f) & mask;
	while (a->slots[at] != 0)
	{
		if (settled_is(&a->entries[a->slots[at] - 1], path_id, f))
		{
			return false;
		}
		at = (at + 1) & mask;
	}
	settled_entry e;
	e.scope = dd_arena_string(a->week, f->scope);
	e.name = dd_arena_string(a->week, f->name);
	e.path_id = path_id;
	e.occurrence = f->occurrence;
	if ((f->scope.len > 0 && e.scope.p == NULL) || (f->name.len > 0 && e.name.p == NULL))
	{
		a->failed = true;
		return false;
	}
	a->entries[a->count] = e;
	a->slots[at] = (uint32_t)++a->count;
	return true;
}

static void settle(analyser* a, rt_trend_week* w, const uint32_t path_id, const function_info* f, const bool exists)
{
	// A function removed later in the week is settled too, so an earlier change to it is not counted
	if (!settled_insert(a, path_id, f) || !exists)
	{
		return;
	}
	if (f->complexity > a->lim->complexity)
	{
		++w->complex_functions;
	}
	if (f->lines > a->lim->function_lines)
	{
		++w->long_functions;
	}
}

// One changed file's old and new text measured into its week. arena holds the parses; tmp is their scratch.
static dd_status analyse_file(analyser* a, rt_trend_week* w, const uint32_t path_id, const dd_string path,
                              const rt_language lang, const dd_string before, const dd_string after, dd_arena* arena,
                              dd_arena* tmp)
{
	function_list old_functions = {0};
	function_list new_functions = {0};
	dd_status status = parse_functions(before, lang, arena, tmp, &old_functions);
	if (status == DD_OK)
	{
		status = parse_functions(after, lang, arena, tmp, &new_functions);
	}
	if (status != DD_OK)
	{
		return status;
	}

	size_t i = 0;
	size_t j = 0;
	while (i < old_functions.len || j < new_functions.len)
	{
		if (j == new_functions.len ||
		    (i < old_functions.len && function_compare(&old_functions.p[i], &new_functions.p[j]) < 0))
		{
			const function_info* gone = &old_functions.p[i++];
			w->complexity_removed += gone->complexity;
			settle(a, w, path_id, gone, false);
		}
		else if (i == old_functions.len || function_compare(&new_functions.p[j], &old_functions.p[i]) < 0)
		{
			const function_info* added = &new_functions.p[j++];
			w->complexity_added += added->complexity;
			settle(a, w, path_id, added, true);
		}
		else
		{
			const function_info* was = &old_functions.p[i++];
			const function_info* now = &new_functions.p[j++];
			if (now->complexity > was->complexity)
			{
				w->complexity_added += now->complexity - was->complexity;
			}
			else
			{
				w->complexity_removed += was->complexity - now->complexity;
			}
			if (now->complexity != was->complexity || now->lines != was->lines)
			{
				settle(a, w, path_id, now, true);
			}
		}
	}

	const uint32_t duplicates_before = count_duplicate_blocks(before, tmp);
	const uint32_t duplicates_after = count_duplicate_blocks(after, tmp);
	if (duplicates_after > duplicates_before)
	{
		w->duplicate_blocks += duplicates_after - duplicates_before;
	}

	if (is_test_path(path))
	{
		const int32_t change = count_assertions(after, lang) - count_assertions(before, lang);
		if (change > 0)
		{
			w->assertions_added += change;
		}
		else
		{
			w->assertions_removed -= change;
		}
	}
	return a->failed ? DD_NO_MEMORY : DD_OK;
}

// ---- The model ----------------------------------------------------------------------------------------------------------

// What git log counted on one path, oldest first, so lines added can be matched with those removed in the weeks after
typedef struct added_lines
{
	uint32_t day;
	int64_t lines;
} added_lines;

typedef struct added_list
{
	added_lines* p;
	uint32_t len;
	uint32_t cap;
} added_list;

static bool added_push(added_list* list, dd_arena* arena, const added_lines item)
{
	if (list->len == list->cap)
	{
		const uint32_t cap = list->cap == 0 ? 4 : list->cap * 2;
		added_lines* grown = dd_arena_grow(arena, list->p, list->cap * sizeof *grown, cap * sizeof *grown,
		                                   _Alignof(added_lines));
		if (grown == NULL)
		{
			return false;
		}
		list->p = grown;
		list->cap = cap;
	}
	list->p[list->len++] = item;
	return true;
}

// Every week from first to last, both Mondays, with nothing counted yet
static rt_trend_week* weeks_between(const uint32_t first, const uint32_t last, dd_arena* arena, size_t* count)
{
	const size_t n = (size_t)(last - first) / 7 + 1;
	rt_trend_week* weeks = dd_arena_array(arena, n, sizeof *weeks, _Alignof(rt_trend_week));
	*count = weeks != NULL ? n : 0;
	for (size_t i = 0; weeks != NULL && i < n; ++i)
	{
		weeks[i].first_day = first + (uint32_t)(i * 7);
	}
	return weeks;
}

static void model_clear(rt_trends_model* out)
{
	memset(out, 0, sizeof *out);
}

// The early-churn and numstat counts of the window's commits, oldest first
static dd_status count_numstat(const dd_block* histories, const rt_git_repo_info* repo, const rt_git_commit* commits,
                               const size_t window, const rt_git_touch* touches, const size_t touch_count,
                               const uint32_t first_week, dd_arena* work, rt_trends_model* out)
{
	const size_t path_count = repo->paths.count;
	added_list* recent = dd_arena_array(work, path_count + 1, sizeof *recent, _Alignof(added_list));
	if (recent == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t ci = window; ci-- > 0;)
	{
		const rt_git_commit* c = &commits[ci];
		rt_trend_week* w = &out->weeks[(monday_of(c->day) - first_week) / 7];
		++w->commits;
		w->files += c->touch_count;
		w->added += c->total_added;
		w->removed += c->total_removed;

		for (uint32_t ti = 0; ti < c->touch_count && (size_t)c->first_touch + ti < touch_count; ++ti)
		{
			const rt_git_touch* t = &touches[c->first_touch + ti];
			if (t->path >= path_count)
			{
				continue;
			}
			const dd_string path = rt_git_path_at(histories, repo, t->path);
			if (rt_code_language_of(path) == RT_LANG_NONE)
			{
				continue;
			}
			if (is_test_path(path))
			{
				++w->test_files;
			}

			added_list* lines = &recent[t->path];
			uint32_t kept = 0;
			for (uint32_t k = 0; k < lines->len; ++k)
			{
				if (lines->p[k].day + EARLY_CHURN_DAYS >= c->day)
				{
					lines->p[kept++] = lines->p[k];
				}
			}
			lines->len = kept;
			// The newest lines first: what was written last is what is most often rewritten
			for (int64_t removed = t->removed; removed > 0 && lines->len > 0;)
			{
				added_lines* last = &lines->p[lines->len - 1];
				const int64_t taken = removed < last->lines ? removed : last->lines;
				w->early_churn += taken;
				removed -= taken;
				last->lines -= taken;
				if (last->lines == 0)
				{
					lines->len--;
				}
			}
			if (t->added > 0)
			{
				const added_lines a = {c->day, t->added};
				if (!added_push(lines, work, a))
				{
					return DD_NO_MEMORY;
				}
			}
		}
	}
	return DD_OK;
}

typedef struct measure_arenas
{
	dd_arena work;  // the early-churn lists
	dd_arena week;  // the settled functions of the week being analysed
	dd_arena file;  // one file's texts and parses
	dd_arena parse; // the parser's scratch
} measure_arenas;

static dd_status analyse_commits(const dd_block* histories, const rt_git_repo_info* repo, const rt_git_commit* commits,
                                 const size_t window, const rt_git_touch* touches, const size_t touch_count,
                                 const uint32_t first_week, rt_trends_read_fn* read, void* read_ctx,
                                 const rt_trends_limits* lim, rt_trends_cancel_fn* cancel, void* cancel_ctx,
                                 measure_arenas* arenas, dd_arena* arena, rt_trends_model* out)
{
	analyser a;
	memset(&a, 0, sizeof a);
	a.lim = lim;
	a.week = &arenas->week;
	a.week_start = dd_arena_save(&arenas->week);
	uint32_t analysed_week = UINT32_MAX;
	const dd_string caret = DD_STR("^");

	for (size_t ci = 0; ci < window; ++ci)
	{
		if (cancel != NULL && cancel(cancel_ctx))
		{
			out->weeks = NULL;
			out->week_count = 0;
			const dd_string cancelled = DD_STR("cancelled");
			out->error = dd_arena_string(arena, cancelled);
			return out->error.p != NULL ? DD_OK : DD_NO_MEMORY;
		}

		const rt_git_commit* c = &commits[ci];
		rt_trend_week* w = &out->weeks[(monday_of(c->day) - first_week) / 7];
		if (monday_of(c->day) != analysed_week)
		{
			analysed_week = monday_of(c->day);
			start_week(&a);
		}
		const dd_string hash = dd_block_string(histories, c->hash);

		const dd_arena_mark commit_mark = dd_arena_save(&arenas->file);
		dd_string parent = {NULL, 0};
		if (hash.len > 0)
		{
			uint8_t* bytes = dd_arena_alloc_uninit(&arenas->file, hash.len + caret.len, 1);
			if (bytes == NULL)
			{
				return DD_NO_MEMORY;
			}
			memcpy(bytes, hash.p, hash.len);
			memcpy(bytes + hash.len, caret.p, caret.len);
			parent = dd_string_make(bytes, hash.len + caret.len);
		}

		uint32_t files = 0;
		for (uint32_t ti = 0; ti < c->touch_count && read != NULL && hash.len > 0; ++ti)
		{
			if ((size_t)c->first_touch + ti >= touch_count)
			{
				break;
			}
			const rt_git_touch* t = &touches[c->first_touch + ti];
			if (t->path >= repo->paths.count)
			{
				continue;
			}
			const dd_string path = rt_git_path_at(histories, repo, t->path);
			const rt_language lang = rt_code_language_of(path);
			// A binary file's counts and a change of mode alone have no lines on either side
			if (lang == RT_LANG_NONE || (t->added == 0 && t->removed == 0))
			{
				continue;
			}
			if (lim->max_files_per_commit > 0 && files == lim->max_files_per_commit)
			{
				break;
			}
			++files;

			// A side git does not give is the file's absence only where numstat counts no lines on it; otherwise it is
			// too large to read, and the file is passed over rather than taken as added or deleted
			const dd_arena_mark file_mark = dd_arena_save(&arenas->file);
			dd_string after = {NULL, 0};
			const bool has_after = read(read_ctx, hash, path, &arenas->file, &after) &&
			                       (lim->max_file_bytes == 0 || after.len <= lim->max_file_bytes);
			if (has_after)
			{
				++out->files_read;
			}
			dd_string before = {NULL, 0};
			bool has_before = false;
			if (has_after || t->added <= 0)
			{
				has_before = read(read_ctx, parent, path, &arenas->file, &before) &&
				             (lim->max_file_bytes == 0 || before.len <= lim->max_file_bytes);
				if (has_before)
				{
					++out->files_read;
				}
			}
			dd_status status = DD_OK;
			if ((has_after || t->added <= 0) && (has_before || (t->removed <= 0 && has_after)))
			{
				status = analyse_file(&a, w, t->path, path, lang, has_before ? before : (dd_string){NULL, 0},
				                      has_after ? after : (dd_string){NULL, 0}, &arenas->file, &arenas->parse);
			}
			dd_arena_restore(&arenas->file, file_mark);
			if (status != DD_OK)
			{
				return status;
			}
		}
		dd_arena_restore(&arenas->file, commit_mark);
		++out->commits_analysed;
	}
	return DD_OK;
}

dd_status rt_trends_measure(const dd_block* histories, const rt_git_repo_info* repo, rt_trends_read_fn* read,
                            void* read_ctx, const rt_trends_limits* lim, rt_trends_cancel_fn* cancel, void* cancel_ctx,
                            dd_arena* arena, rt_trends_model* out)
{
	model_clear(out);
	const rt_trends_limits defaults = rt_trends_default_limits();
	if (lim == NULL)
	{
		lim = &defaults;
	}
	size_t commit_count = 0;
	size_t touch_count = 0;
	const rt_git_commit* commits = repo != NULL ? rt_git_commits(histories, repo, &commit_count) : NULL;
	const rt_git_touch* touches = repo != NULL ? rt_git_touches(histories, repo, &touch_count) : NULL;
	if (commits == NULL || commit_count == 0)
	{
		return DD_OK;
	}

	// The newest commits the limits allow, in the weeks up to the newest commit's
	const uint32_t newest_week = monday_of(commits[0].day);
	const uint64_t weeks_back = lim->max_weeks > 0 ? ((uint64_t)lim->max_weeks - 1) * 7 : newest_week;
	const uint32_t oldest_week = newest_week > weeks_back ? newest_week - (uint32_t)weeks_back : 0;
	size_t window = 0;
	while (window < commit_count && (lim->max_commits == 0 || window < lim->max_commits) &&
	       monday_of(commits[window].day) >= oldest_week)
	{
		++window;
	}
	out->truncated = window < commit_count;
	if (window == 0)
	{
		return DD_OK;
	}

	uint32_t first_week = newest_week;
	uint32_t last_week = newest_week;
	for (size_t ci = 0; ci < window; ++ci)
	{
		const uint32_t week = monday_of(commits[ci].day);
		first_week = week < first_week ? week : first_week;
		last_week = week > last_week ? week : last_week;
	}
	out->weeks = weeks_between(first_week, last_week, arena, &out->week_count);
	if (out->weeks == NULL)
	{
		return DD_NO_MEMORY;
	}

	measure_arenas arenas;
	dd_arena_init_growable(&arenas.work, rt_alloc(), TRENDS_CHUNK);
	dd_arena_init_growable(&arenas.week, rt_alloc(), TRENDS_CHUNK);
	dd_arena_init_growable(&arenas.file, rt_alloc(), TRENDS_CHUNK);
	dd_arena_init_growable(&arenas.parse, rt_alloc(), TRENDS_CHUNK);
	dd_status status = count_numstat(histories, repo, commits, window, touches, touch_count, first_week, &arenas.work,
	                                 out);
	if (status == DD_OK)
	{
		status = analyse_commits(histories, repo, commits, window, touches, touch_count, first_week, read, read_ctx,
		                         lim, cancel, cancel_ctx, &arenas, arena, out);
	}
	dd_arena_free(&arenas.parse);
	dd_arena_free(&arenas.file);
	dd_arena_free(&arenas.week);
	dd_arena_free(&arenas.work);
	return status;
}

typedef struct git_read
{
	rt_trends_batch_reader* batch;
	uint64_t max_bytes;
} git_read;

static bool read_from_git(void* ctx, const dd_string rev, const dd_string path, dd_arena* scratch, dd_string* text)
{
	git_read* g = ctx;
	g->batch->scratch = scratch;
	bool found = false;
	if (rt_trends_batch_read(g->batch, rev, path, g->max_bytes, text, &found) != DD_OK)
	{
		return false;
	}
	return found;
}

dd_status rt_trends_measure_git(const dd_block* histories, const rt_git_repo_info* repo, const dd_string git,
                                const rt_trends_limits* lim, dd_arena* arena, rt_trends_model* out)
{
	model_clear(out);
	size_t commit_count = 0;
	if (repo == NULL || rt_git_commits(histories, repo, &commit_count) == NULL || commit_count == 0)
	{
		return DD_OK;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), TRENDS_CHUNK);
	rt_trends_batch_reader batch;
	const dd_status opened = rt_trends_batch_open(git, dd_block_string(histories, repo->path), &scratch, &batch);
	if (opened != DD_OK)
	{
		dd_arena_free(&scratch);
		const dd_string failed = DD_STR("git did not start");
		out->error = dd_arena_string(arena, failed);
		return out->error.p != NULL ? DD_OK : DD_NO_MEMORY;
	}

	const rt_trends_limits defaults = rt_trends_default_limits();
	if (lim == NULL)
	{
		lim = &defaults;
	}
	git_read reader = {&batch, lim->max_file_bytes > 0 ? lim->max_file_bytes : UINT64_MAX};
	const dd_status status = rt_trends_measure(histories, repo, read_from_git, &reader, lim, NULL, NULL, arena, out);
	rt_trends_batch_close(&batch);
	dd_arena_free(&scratch);
	return status;
}

static void add_week(rt_trend_week* into, const rt_trend_week* w)
{
	into->commits += w->commits;
	into->files += w->files;
	into->added += w->added;
	into->removed += w->removed;
	into->complexity_added += w->complexity_added;
	into->complexity_removed += w->complexity_removed;
	into->complex_functions += w->complex_functions;
	into->long_functions += w->long_functions;
	into->duplicate_blocks += w->duplicate_blocks;
	into->assertions_added += w->assertions_added;
	into->assertions_removed += w->assertions_removed;
	into->test_files += w->test_files;
	into->early_churn += w->early_churn;
}

dd_status rt_trends_merge(const rt_trends_model* models, const size_t count, dd_arena* arena, rt_trends_model* out)
{
	model_clear(out);
	uint32_t first_week = UINT32_MAX;
	uint32_t last_week = 0;
	bool failed = count > 0;
	for (size_t i = 0; i < count; ++i)
	{
		const rt_trends_model* m = &models[i];
		out->commits_analysed += m->commits_analysed;
		out->files_read += m->files_read;
		out->truncated = out->truncated || m->truncated;
		if (m->error.len == 0)
		{
			failed = false;
		}
		for (size_t k = 0; k < m->week_count; ++k)
		{
			first_week = m->weeks[k].first_day < first_week ? m->weeks[k].first_day : first_week;
			last_week = m->weeks[k].first_day > last_week ? m->weeks[k].first_day : last_week;
		}
	}
	// One repository git could not read leaves the others' trends to show
	if (failed)
	{
		out->error = dd_arena_string(arena, models[0].error);
		if (out->error.p == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	if (first_week > last_week)
	{
		return DD_OK;
	}

	out->weeks = weeks_between(first_week, last_week, arena, &out->week_count);
	if (out->weeks == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < count; ++i)
	{
		for (size_t k = 0; k < models[i].week_count; ++k)
		{
			add_week(&out->weeks[(models[i].weeks[k].first_day - first_week) / 7], &models[i].weeks[k]);
		}
	}
	return DD_OK;
}

static void layout_trends(dd_packer* p, const void* draft)
{
	const rt_trends_model* m = draft;
	const dd_ref head = dd_pack_space(p, sizeof(rt_trends_block), _Alignof(rt_trends_block));
	const dd_span weeks = dd_pack_array(p, m->week_count, sizeof(rt_trend_week), _Alignof(rt_trend_week));
	const dd_ref error = dd_pack_string(p, m->error);
	rt_trends_block* hdr = dd_packer_at(p, head);
	rt_trend_week* slots = dd_packer_records(p, weeks);
	if (hdr != NULL)
	{
		hdr->week_count = (uint32_t)m->week_count;
		hdr->commits_analysed = m->commits_analysed;
		hdr->files_read = m->files_read;
		hdr->truncated = m->truncated ? 1u : 0u;
		hdr->error = error;
		hdr->weeks = weeks;
	}
	if (slots != NULL)
	{
		memcpy(slots, m->weeks, m->week_count * sizeof *slots);
	}
}

const dd_block* rt_trends_pack(const rt_trends_model* model)
{
	return rt_pack(layout_trends, model, RT_TRENDS_MAGIC, RT_TRENDS_LAYOUT);
}

const rt_trends_block* rt_trends_header(const dd_block* trends)
{
	if (trends == NULL || trends->magic != RT_TRENDS_MAGIC || trends->size < sizeof(rt_trends_block))
	{
		return NULL;
	}
	return (const rt_trends_block*)trends;
}

const rt_trend_week* rt_trends_weeks(const dd_block* trends, size_t* count)
{
	*count = 0;
	const rt_trends_block* h = rt_trends_header(trends);
	if (h == NULL)
	{
		return NULL;
	}
	return dd_block_array(trends, h->weeks, sizeof(rt_trend_week), _Alignof(rt_trend_week), count);
}

// ---- The batch reader ---------------------------------------------------------------------------------------------------

// Lower-case hex shorter than a full SHA-1 name, as the history keeps commit hashes
static bool is_abbreviation(const dd_string rev)
{
	if (rev.len < 4 || rev.len >= 40)
	{
		return false;
	}
	for (size_t i = 0; i < rev.len; ++i)
	{
		const uint8_t c = rev.p[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
		{
			return false;
		}
	}
	return true;
}

// The full name of a commit's first parent, from its text's header; empty for a root commit
static dd_string first_parent(const dd_string commit)
{
	const dd_string blank = DD_STR("\n\n");
	const dd_string marker = DD_STR("\nparent ");
	const size_t header_end = find_from(commit, 0, blank);
	const dd_string header = sub(commit, 0, header_end == SIZE_MAX ? commit.len : header_end);
	const size_t at = find_from(header, 0, marker);
	if (at == SIZE_MAX)
	{
		return (dd_string){NULL, 0};
	}
	const dd_string name = sub(header, at + marker.len, header.len - at - marker.len);
	const size_t newline = find_byte(name, 0, '\n');
	return newline == SIZE_MAX ? name : sub(name, 0, newline);
}

dd_status rt_trends_batch_open(const dd_string git, const dd_string repo, dd_arena* scratch,
                               rt_trends_batch_reader* reader)
{
	memset(reader, 0, sizeof *reader);
	reader->scratch = scratch;
	if (git.len == 0 || repo.len == 0)
	{
		return DD_NOT_FOUND;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_slice_string args;
	dd_status status = rt_git_batch_arguments(repo, scratch, &args);
	dd_string* argv = status == DD_OK ? dd_arena_array(scratch, args.len + 1, sizeof *argv, _Alignof(dd_string)) : NULL;
	dd_view_string environment = {NULL, 0};
	if (argv == NULL || rt_proc_environment(scratch, &environment) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}
	argv[0] = git;
	for (size_t i = 0; i < args.len; ++i)
	{
		argv[i + 1] = args.p[i];
	}

	sys_process_options options;
	memset(&options, 0, sizeof options);
	options.argv = dd_view_string_make(argv, args.len + 1);
	options.working_dir = repo;
	// GIT_NO_LAZY_FETCH=1: a partial clone would otherwise fetch an object it lacks from its remote and write it into the
	// repository
	options.environment = environment;
	options.in = SYS_STDIO_PIPE;
	options.out = SYS_STDIO_PIPE;
	options.err = SYS_STDIO_NULL;
	options.no_window = true;
	dd_error error;
	memset(&error, 0, sizeof error);
	status = sys_process_spawn(options, scratch, &reader->process, &error);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		memset(&reader->process, 0, sizeof reader->process);
		return DD_NOT_FOUND;
	}

	reader->buffer = dd_alloc(rt_alloc(), BATCH_BUFFER_BYTES);
	if (reader->buffer == NULL)
	{
		(void)sys_process_kill(&reader->process, &error);
		sys_process_close(&reader->process);
		return DD_NO_MEMORY;
	}
	dd_arena_init_growable(&reader->alias_text, rt_alloc(), 4096);
	reader->open = true;
	return DD_OK;
}

void rt_trends_batch_close(rt_trends_batch_reader* reader)
{
	if (!reader->open)
	{
		return;
	}
	// With its input closed git ends by itself; killing covers one still writing an answer nobody reads
	sys_file_close(&reader->process.in);
	dd_error error;
	memset(&error, 0, sizeof error);
	(void)sys_process_kill(&reader->process, &error);
	sys_process_close(&reader->process);
	dd_free(rt_alloc(), reader->buffer, BATCH_BUFFER_BYTES);
	dd_arena_free(&reader->alias_text);
	reader->buffer = NULL;
	reader->open = false;
}

static bool fail(rt_trends_batch_reader* reader)
{
	reader->failed = true;
	return false;
}

static bool write_all(rt_trends_batch_reader* reader, const dd_string text)
{
	size_t at = 0;
	while (at < text.len)
	{
		size_t done = 0;
		dd_error error;
		if (sys_pipe_write(&reader->process.in, dd_view_u8_make(text.p + at, text.len - at), &done, &error) != DD_OK ||
		    done == 0)
		{
			return false;
		}
		at += done;
	}
	return true;
}

static bool fill(rt_trends_batch_reader* reader)
{
	if (reader->begin > 0)
	{
		memmove(reader->buffer, reader->buffer + reader->begin, reader->end - reader->begin);
		reader->end -= reader->begin;
		reader->begin = 0;
	}
	if (reader->end == BATCH_BUFFER_BYTES)
	{
		return false;
	}
	size_t done = 0;
	dd_error error;
	if (sys_pipe_read(&reader->process.out,
	                  dd_slice_u8_make(reader->buffer + reader->end, BATCH_BUFFER_BYTES - reader->end), &done,
	                  &error) != DD_OK)
	{
		return false;
	}
	reader->end += done;
	return done > 0;
}

// The next line git wrote, without its break, copied into the scratch arena
static bool read_line(rt_trends_batch_reader* reader, dd_string* line)
{
	for (;;)
	{
		for (size_t i = reader->begin; i < reader->end; ++i)
		{
			if (reader->buffer[i] == '\n')
			{
				*line = dd_arena_string(reader->scratch,
				                        dd_string_make(reader->buffer + reader->begin, i - reader->begin));
				reader->begin = i + 1;
				return line->p != NULL;
			}
		}
		// A line longer than the buffer is no header git writes
		if (!fill(reader))
		{
			return false;
		}
	}
}

// bytes of the object, into text when it is not null
static bool receive(rt_trends_batch_reader* reader, uint64_t bytes, uint8_t* text)
{
	size_t at = 0;
	while (bytes > 0)
	{
		if (reader->begin == reader->end && !fill(reader))
		{
			return false;
		}
		const size_t ready = reader->end - reader->begin;
		const size_t taken = bytes < ready ? (size_t)bytes : ready;
		if (text != NULL)
		{
			memcpy(text + at, reader->buffer + reader->begin, taken);
		}
		at += taken;
		reader->begin += taken;
		bytes -= taken;
	}
	return true;
}

// One request and its answer. text is empty when the object is larger than max_bytes, and kept false then, or where scratch
// refused its bytes.
static bool ask(rt_trends_batch_reader* reader, const dd_string object, const uint64_t max_bytes,
                rt_git_batch_header* header, dd_string* text, bool* kept)
{
	*text = (dd_string){NULL, 0};
	*kept = false;
	const dd_string newline = DD_STR("\n");
	dd_string line = {NULL, 0};
	if (!write_all(reader, object) || !write_all(reader, newline) || !read_line(reader, &line))
	{
		return fail(reader);
	}
	if (!rt_git_parse_batch_header(line, header))
	{
		return fail(reader);
	}
	if (header->missing)
	{
		return true;
	}

	// Too large, the object is still read to its end, or its bytes would be taken for the next answer's
	uint8_t* bytes = NULL;
	if (header->size <= max_bytes && header->size < SIZE_MAX)
	{
		bytes = dd_arena_alloc_uninit(reader->scratch, (size_t)header->size + 1, 1);
	}
	if (!receive(reader, header->size, bytes))
	{
		return fail(reader);
	}
	if (reader->begin == reader->end && !fill(reader))
	{
		return fail(reader);
	}
	if (reader->buffer[reader->begin++] != '\n')
	{
		return fail(reader);
	}
	if (bytes != NULL)
	{
		bytes[header->size] = 0;
		*text = dd_string_make(bytes, (size_t)header->size);
		*kept = true;
	}
	return true;
}

static const rt_trends_alias* find_alias(const rt_trends_batch_reader* reader, const dd_string rev)
{
	for (uint32_t i = 0; i < reader->alias_count; ++i)
	{
		if (dd_string_eq(reader->aliases[i].rev, rev))
		{
			return &reader->aliases[i];
		}
	}
	return NULL;
}

// The full name of rev, or rev itself where it is no abbreviation
static dd_status name_of(rt_trends_batch_reader* reader, const dd_string rev, dd_string* name)
{
	const dd_string caret = DD_STR("^");
	const dd_string commit = ends(rev, caret) ? sub(rev, 0, rev.len - 1) : rev;
	if (!is_abbreviation(commit))
	{
		*name = rev;
		return DD_OK;
	}

	const rt_trends_alias* found = find_alias(reader, rev);
	if (found == NULL)
	{
		// The commit's text gives the full names of it and its first parent both, for one request
		const dd_arena_mark mark = dd_arena_save(reader->scratch);
		rt_git_batch_header header;
		memset(&header, 0, sizeof header);
		dd_string text;
		bool kept = false;
		if (!ask(reader, commit, MAX_COMMIT_BYTES, &header, &text, &kept))
		{
			dd_arena_restore(reader->scratch, mark);
			return DD_NOT_FOUND;
		}
		const dd_string commit_type = DD_STR("commit");
		const bool parse_parent = dd_string_eq(header.type, commit_type) && header.size <= MAX_COMMIT_BYTES;
		if (parse_parent && !kept)
		{
			dd_arena_restore(reader->scratch, mark);
			return DD_NO_MEMORY;
		}

		dd_arena* names = &reader->alias_text;
		uint8_t* parent_bytes = dd_arena_alloc_uninit(names, commit.len + 2, 1);
		const dd_string own = dd_arena_string(names, commit);
		if (parent_bytes == NULL || own.p == NULL)
		{
			dd_arena_restore(reader->scratch, mark);
			return DD_NOT_FOUND;
		}
		memcpy(parent_bytes, commit.p, commit.len);
		parent_bytes[commit.len] = '^';
		parent_bytes[commit.len + 1] = 0;
		const dd_string parent = dd_string_make(parent_bytes, commit.len + 1);
		dd_string parent_name = header.missing ? (dd_string){NULL, 0} : parent;
		if (parse_parent)
		{
			parent_name = dd_arena_string(names, first_parent(text));
		}
		const dd_string own_name = header.missing ? (dd_string){NULL, 0} : dd_arena_string(names, header.object);
		dd_arena_restore(reader->scratch, mark);

		if (reader->alias_count + 2 > MAX_ALIASES)
		{
			memmove(reader->aliases, reader->aliases + 2, (reader->alias_count - 2) * sizeof reader->aliases[0]);
			reader->alias_count -= 2;
		}
		reader->aliases[reader->alias_count].rev = own;
		reader->aliases[reader->alias_count].name = own_name;
		reader->aliases[reader->alias_count + 1].rev = parent;
		reader->aliases[reader->alias_count + 1].name = parent_name;
		reader->alias_count += 2;
		found = find_alias(reader, rev);
	}
	if (found == NULL || found->name.len == 0)
	{
		return DD_NOT_FOUND;
	}
	*name = found->name;
	return DD_OK;
}

dd_status rt_trends_batch_read(rt_trends_batch_reader* reader, const dd_string rev, const dd_string path,
                               const uint64_t max_bytes, dd_string* text, bool* found)
{
	uint64_t size = 0;
	const dd_status status = rt_trends_batch_read_sized(reader, rev, path, max_bytes, text, found, &size);
	if (status == DD_OK && *found && size > max_bytes)
	{
		*found = false;
	}
	return status;
}

dd_status rt_trends_batch_read_sized(rt_trends_batch_reader* reader, const dd_string rev, const dd_string path,
                                     const uint64_t max_bytes, dd_string* text, bool* found, uint64_t* size)
{
	*text = (dd_string){NULL, 0};
	*found = false;
	*size = 0;
	// A newline would make two requests of one, and every answer after it would be taken for the wrong one
	if (!reader->open || reader->failed || rev.len == 0 || find_byte(rev, 0, '\n') != SIZE_MAX ||
	    find_byte(path, 0, '\n') != SIZE_MAX)
	{
		return DD_OK;
	}

	dd_string name;
	const dd_status named = name_of(reader, rev, &name);
	if (named != DD_OK)
	{
		return named == DD_NOT_FOUND ? DD_OK : named;
	}

	const size_t len = name.len + 1 + path.len;
	uint8_t* request = dd_arena_alloc_uninit(reader->scratch, len, 1);
	if (request == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(request, name.p, name.len);
	request[name.len] = ':';
	if (path.len > 0)
	{
		memcpy(request + name.len + 1, path.p, path.len);
	}

	rt_git_batch_header header;
	memset(&header, 0, sizeof header);
	bool kept = false;
	const dd_string blob = DD_STR("blob");
	if (!ask(reader, dd_string_make(request, len), max_bytes, &header, text, &kept) || header.missing ||
	    !dd_string_eq(header.type, blob))
	{
		*text = (dd_string){NULL, 0};
		return DD_OK;
	}
	*size = header.size;
	if (header.size > max_bytes)
	{
		// The blob is there, too large to keep: found, with no text
		*text = (dd_string){NULL, 0};
		*found = true;
		return DD_OK;
	}
	if (!kept)
	{
		*text = (dd_string){NULL, 0};
		return DD_OK;
	}
	++reader->objects_read;
	*found = true;
	return DD_OK;
}

// ---- The job (RT_JOB_TRENDS) --------------------------------------------------------------------------------------------

// The job's input: the executable and a copy of the histories block, at an offset aligned for it
typedef struct trends_input
{
	dd_block block;
	dd_ref git;
	dd_ref histories;
} trends_input;

typedef struct trends_input_draft
{
	dd_string git;
	const dd_block* histories;
} trends_input_draft;

static void layout_input(dd_packer* p, const void* draft)
{
	const trends_input_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(trends_input), _Alignof(trends_input));
	const dd_ref git = dd_pack_string(p, d->git);
	const dd_ref histories = dd_pack_space(p, d->histories->size, 8);
	trends_input* hdr = dd_packer_at(p, head);
	uint8_t* copy = dd_packer_at(p, histories);
	if (hdr != NULL)
	{
		hdr->git = git;
		hdr->histories = histories;
	}
	if (copy != NULL)
	{
		memcpy(copy, d->histories, d->histories->size);
	}
}

static void trends_work(void* ctx, const rt_ticket ticket)
{
	const rt_input* input = ctx;
	const trends_input* in = (const trends_input*)input->block;
	const dd_string git = dd_block_string(input->block, in->git);
	const dd_block* histories = (const dd_block*)((const uint8_t*)input->block + in->histories.off);
	const size_t count = rt_git_repo_count(histories);

	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), TRENDS_CHUNK);
	rt_trends_model* models = dd_arena_array(&arena, count + 1, sizeof *models, _Alignof(rt_trends_model));
	const dd_block* result = NULL;
	if (models != NULL)
	{
		dd_status status = DD_OK;
		for (size_t i = 0; i < count && status == DD_OK; ++i)
		{
			status = rt_trends_measure_git(histories, rt_git_repo_at(histories, i), git, NULL, &arena, &models[i]);
		}
		rt_trends_model merged;
		if (status == DD_OK && rt_trends_merge(models, count, &arena, &merged) == DD_OK)
		{
			result = rt_trends_pack(&merged);
		}
	}
	rt_job_deliver(&rt_state()->jobs, ticket, result);
	dd_arena_free(&arena);
}

dd_status rt_trends_build(void)
{
	rt_app* app = rt_state();
	rt_trends_state* s = &app->trends;
	const dd_block* histories = app->history.histories;
	if (histories == NULL || rt_git_repo_count(histories) == 0)
	{
		return DD_OK;
	}

	const trends_input_draft draft = {rt_git_executable(), histories};
	const dd_block* block = rt_pack(layout_input, &draft, RT_TRENDS_INPUT_MAGIC, RT_TRENDS_LAYOUT);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	rt_input* input = &s->inputs[s->started % RT_JOB_QUEUE_MAX];
	// The job started RT_JOB_QUEUE_MAX jobs ago still holds the slot until its take: this one is refused
	if (!rt_input_is_free(input))
	{
		rt_block_free(block);
		return DD_LIMIT;
	}
	rt_input_init(input, block);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_TRENDS);
	const dd_status status = rt_job_run_input(&app->jobs, ticket, input, trends_work, input);
	if (status == DD_OK)
	{
		++s->started;
		s->generation = ticket.generation;
	}
	else
	{
		rt_input_release(input);
	}
	return status;
}

void rt_trends_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	if (ticket.generation != app->trends.generation || !rt_job_is_current(&app->jobs, ticket))
	{
		rt_block_free(result);
		return;
	}
	if (result == NULL)
	{
		return;
	}
	rt_block_free(app->trends.trends);
	app->trends.trends = result;
	rt_flow_invalidate(RT_INVALID_EXPLORE);
}
