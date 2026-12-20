// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_gitignore.h"

#include "rt_disk.h"
#include "rt_path.h"

#include <string.h>

// A .gitignore larger than this is not read: no project keeps one so large, and reading it whole is what bounds the walk.
#define RT_IGNORE_FILE_MAX (UINT64_C(8) * 1024 * 1024)
#define RT_IGNORE_CHUNK (64 * 1024)

static uint8_t fold(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

static dd_string advance(dd_string s, size_t n)
{
	return ld_string_make(s.p + n, s.len - n);
}

static dd_status ensure_arenas(rt_ignore_rules* rules)
{
	if (rules->records.chunk_size == 0) dd_arena_init_growable(&rules->records, rt_alloc(), RT_IGNORE_CHUNK);
	if (rules->text.chunk_size == 0) dd_arena_init_growable(&rules->text, rt_alloc(), RT_IGNORE_CHUNK);
	return DD_OK;
}

static dd_status push(rt_ignore_rules* rules, const rt_ignore_rule* rule)
{
	if (rules->count == rules->cap)
	{
		const size_t cap = rules->cap == 0 ? 32 : rules->cap * 2;
		rt_ignore_rule* grown = dd_arena_alloc(&rules->records, cap * sizeof *grown, _Alignof(rt_ignore_rule));
		if (grown == NULL) return DD_NO_MEMORY;
		if (rules->count != 0) memcpy(grown, rules->rules, rules->count * sizeof *grown);
		rules->rules = grown;
		rules->cap = cap;
	}
	rules->rules[rules->count++] = *rule;
	return DD_OK;
}

static size_t star_count(dd_string s)
{
	size_t stars = 0;
	for (size_t i = 0; i < s.len; ++i)
		if (s.p[i] == '*') ++stars;
	return stars;
}

// One line of a .gitignore: comments, blank lines, '!' negation, a trailing '/' for folders only, and a '/' anywhere else
// anchoring the pattern to its folder. A trailing space is not significant, as git does not keep it unless escaped.
static dd_status add_pattern(rt_ignore_rules* rules, dd_string line, dd_string base)
{
	while (line.len > 0 && (line.p[0] == ' ' || line.p[0] == '\t')) line = advance(line, 1);
	while (line.len > 0 && line.p[line.len - 1] == ' ') line.len--;
	if (line.len == 0 || line.p[0] == '#') return DD_OK;

	rt_ignore_rule rule;
	memset(&rule, 0, sizeof rule);
	rule.base = base;
	if (line.p[0] == '!')
	{
		rule.negate = true;
		line = advance(line, 1);
	}
	if (line.len > 0 && line.p[line.len - 1] == '/')
	{
		rule.directory_only = true;
		line.len--;
	}
	if (line.len == 0) return DD_OK;
	if (line.p[0] == '/')
	{
		rule.anchored = true;
		line = advance(line, 1);
	}
	else
	{
		for (size_t i = 0; i < line.len; ++i)
			if (line.p[i] == '/') rule.anchored = true;
	}
	if (line.len == 0 || star_count(line) > RT_IGNORE_STARS_MAX) return DD_OK;

	const dd_string pattern = dd_arena_string(&rules->text, line);
	if (pattern.p == NULL) return DD_NO_MEMORY;
	rule.pattern = pattern;
	return push(rules, &rule);
}

dd_status rt_ignore_add_text(rt_ignore_rules* rules, const dd_string text, const dd_string base)
{
	dd_status status = ensure_arenas(rules);
	if (status != DD_OK) return status;

	dd_string stored_base = ld_string_make(NULL, 0);
	if (base.len != 0)
	{
		stored_base = dd_arena_string(&rules->text, base);
		if (stored_base.p == NULL) return DD_NO_MEMORY;
	}

	size_t pos = 0;
	while (pos < text.len)
	{
		size_t end = pos;
		while (end < text.len && text.p[end] != '\n') ++end;
		dd_string line = ld_string_make(text.p + pos, end - pos);
		if (line.len > 0 && line.p[line.len - 1] == '\r') line.len--;
		status = add_pattern(rules, line, stored_base);
		if (status != DD_OK) return status;
		pos = end + 1;
	}
	return DD_OK;
}

// Reads the .gitignore of folder, a path below the root, declared in base. A missing or unreadable file has no rules.
static dd_status add_folder_file(rt_ignore_rules* rules, dd_string folder, dd_string base, dd_arena* scratch)
{
	dd_string path;
	dd_status status = rt_path_join(scratch, folder, dd_string_cstr(".gitignore"), &path);
	if (status != DD_OK) return status;

	dd_view_u8 bytes;
	bool too_large = false;
	if (rt_disk_read_file(path, RT_IGNORE_FILE_MAX, scratch, &bytes, &too_large) != DD_OK || too_large) return DD_OK;
	return rt_ignore_add_text(rules, ld_string_make(bytes.p, bytes.len), base);
}

dd_status rt_ignore_load_for(const dd_string root, const dd_string relative_folder, rt_ignore_rules* out)
{
	memset(out, 0, sizeof *out);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_IGNORE_CHUNK);

	dd_status status = add_folder_file(out, root, ld_string_make(NULL, 0), &scratch);
	dd_string folder = root;
	dd_string base = ld_string_make(NULL, 0);
	size_t pos = 0;
	while (status == DD_OK && pos < relative_folder.len)
	{
		size_t end = pos;
		while (end < relative_folder.len && relative_folder.p[end] != '/') ++end;
		const dd_string name = ld_string_make(relative_folder.p + pos, end - pos);
		pos = end + 1;
		if (name.len == 0) continue;

		status = rt_path_join(&scratch, folder, name, &folder);
		if (status != DD_OK) break;
		if (base.len == 0) base = name;
		else
		{
			const dd_slice_u8 joined = dd_arena_bytes(&scratch, base.len + 1 + name.len);
			if (joined.p == NULL) status = DD_NO_MEMORY;
			else
			{
				memcpy(joined.p, base.p, base.len);
				joined.p[base.len] = '/';
				memcpy(joined.p + base.len + 1, name.p, name.len);
				base = ld_string_make(joined.p, joined.len);
			}
		}
		if (status == DD_OK) status = add_folder_file(out, folder, base, &scratch);
	}

	dd_arena_free(&scratch);
	if (status != DD_OK) rt_ignore_free(out);
	return status;
}

dd_status rt_ignore_load(const dd_string root, rt_ignore_rules* out)
{
	return rt_ignore_load_for(root, ld_string_make(NULL, 0), out);
}

dd_status rt_ignore_copy(rt_ignore_rules* out, const rt_ignore_rules* from)
{
	memset(out, 0, sizeof *out);
	dd_status status = ensure_arenas(out);
	for (size_t i = 0; status == DD_OK && i < from->count; ++i)
	{
		rt_ignore_rule rule = from->rules[i];
		if (rule.base.len != 0)
		{
			rule.base = dd_arena_string(&out->text, rule.base);
			if (rule.base.p == NULL) status = DD_NO_MEMORY;
		}
		if (status == DD_OK)
		{
			rule.pattern = dd_arena_string(&out->text, rule.pattern);
			if (rule.pattern.p == NULL) status = DD_NO_MEMORY;
		}
		if (status == DD_OK) status = push(out, &rule);
	}
	if (status != DD_OK) rt_ignore_free(out);
	return status;
}

// The part of path below base, when path is inside base; base empty is the root, which holds every path.
static bool relative_to_base(dd_string path, dd_string base, dd_string* relative)
{
	if (base.len == 0)
	{
		*relative = path;
		return true;
	}
	if (path.len <= base.len || memcmp(path.p, base.p, base.len) != 0 || path.p[base.len] != '/') return false;
	*relative = advance(path, base.len + 1);
	return true;
}

// Matches text against pattern. '*' takes any run of characters that holds no '/', '**' any run at all, and "**/" also
// none; '?' takes one character other than '/'. The search keeps one frame per star, so backtracking needs no recursion:
// a frame is one star, which tries one more character each time the match after it fails.
bool rt_ignore_glob(const dd_string pattern, const dd_string text)
{
	struct
	{
		size_t tail; // where the pattern goes on after the star
		size_t next; // the text position the star's tail is tried at
		bool any;    // '**': the star may take a '/'
	} frames[RT_IGNORE_STARS_MAX];
	size_t depth = 0;
	size_t p = 0;
	size_t t = 0;

	for (;;)
	{
		if (p == pattern.len)
		{
			if (t == text.len) return true;
		}
		else if (pattern.p[p] == '*')
		{
			const bool any = p + 1 < pattern.len && pattern.p[p + 1] == '*';
			size_t rest = p + (any ? 2 : 1);
			if (any && rest < pattern.len && pattern.p[rest] == '/') rest++;
			if (depth == RT_IGNORE_STARS_MAX) return false;
			frames[depth].tail = rest;
			frames[depth].next = t;
			frames[depth].any = any;
			++depth;
			p = rest;
			continue;
		}
		else if (t < text.len && (pattern.p[p] == '?' ? text.p[t] != '/' : fold(pattern.p[p]) == fold(text.p[t])))
		{
			++p;
			++t;
			continue;
		}

		// A failure: the newest star takes one more character, unless it may not take the one it would
		for (;;)
		{
			if (depth == 0) return false;
			if (frames[depth - 1].next >= text.len || (!frames[depth - 1].any && text.p[frames[depth - 1].next] == '/'))
			{
				--depth;
				continue;
			}
			frames[depth - 1].next++;
			p = frames[depth - 1].tail;
			t = frames[depth - 1].next;
			break;
		}
	}
}

static bool rule_matches(const rt_ignore_rule* rule, const dd_string relative)
{
	if (rule->anchored) return rt_ignore_glob(rule->pattern, relative);

	// An unanchored pattern matches the name at any depth
	size_t start = relative.len;
	while (start > 0 && relative.p[start - 1] != '/') --start;
	return rt_ignore_glob(rule->pattern, advance(relative, start));
}

bool rt_ignore_matches(const rt_ignore_rules* rules, const dd_string relative_path, const bool is_folder)
{
	bool ignored = false;
	for (size_t i = 0; i < rules->count; ++i)
	{
		const rt_ignore_rule* rule = &rules->rules[i];
		if (rule->directory_only && !is_folder) continue;

		dd_string relative;
		if (!relative_to_base(relative_path, rule->base, &relative)) continue;
		if (rule_matches(rule, relative)) ignored = !rule->negate;
	}
	return ignored;
}

void rt_ignore_free(rt_ignore_rules* rules)
{
	dd_arena_free(&rules->records);
	dd_arena_free(&rules->text);
	memset(rules, 0, sizeof *rules);
}
