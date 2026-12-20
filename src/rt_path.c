// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_path.h"

#include "rt_util.h"

#include "libdesktop/text/case.h"
#include "libdesktop/text/utf.h"

#include <string.h>

#define RT_PATH_NONE SIZE_MAX

static bool is_sep(const uint8_t c)
{
	return c == '\\' || c == '/';
}

static bool is_letter(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// The one code point a path compares by: a separator as the host's, and a letter folded where names fold case.
static uint32_t canonical(const uint32_t cp, const bool fold)
{
	if (cp == '\\' || cp == '/') return rt_path_separator();
	return fold ? txt_to_lower(cp) : cp;
}

uint8_t rt_path_separator(void)
{
	return rt_host_is_windows() ? '\\' : '/';
}

bool rt_path_is_separator(const uint8_t c)
{
	return is_sep(c);
}

dd_status rt_path_normalize(const dd_string path, dd_arena* arena, dd_string* out)
{
	const bool windows = rt_host_is_windows();
	const size_t root = windows ? 3 : 1;
	size_t n = path.len;
	while (n > root && is_sep(path.p[n - 1])) --n;
	const bool drive_missing = windows && n == 2 && path.p[1] == ':';
	const size_t size = n + (drive_missing ? 1 : 0);
	if (size == 0)
	{
		*out = ld_string_make(NULL, 0);
		return DD_OK;
	}
	uint8_t* p = dd_arena_alloc_uninit(arena, size, 1);
	if (p == NULL) return DD_NO_MEMORY;
	const uint8_t preferred = rt_path_separator();
	for (size_t i = 0; i < n; ++i) p[i] = is_sep(path.p[i]) ? preferred : path.p[i];
	if (drive_missing) p[n] = preferred;
	*out = ld_string_make(p, size);
	return DD_OK;
}

bool rt_path_is_absolute(const dd_string path)
{
	if (rt_host_is_windows())
	{
		// core::is_path: a drive with its separator, or a network path; a path of fewer than three bytes is none.
		if (path.len < 3) return false;
		if (is_letter(path.p[0]) && path.p[1] == ':' && is_sep(path.p[2])) return true;
		return is_sep(path.p[0]) && is_sep(path.p[1]);
	}
	return path.len > 0 && path.p[0] == '/';
}

bool rt_path_is_root(const dd_string path)
{
	if (rt_host_is_windows())
	{
		if (path.len == 3) return path.p[1] == ':' && is_sep(path.p[2]) && is_letter(path.p[0]);
		return path.len == 2 && path.p[1] == ':' && is_letter(path.p[0]);
	}
	return path.len == 1 && is_sep(path.p[0]);
}

// The index of the last separator of path, or RT_PATH_NONE.
static size_t last_separator(const dd_string path)
{
	for (size_t i = path.len; i > 0; --i)
	{
		if (is_sep(path.p[i - 1])) return i - 1;
	}
	return RT_PATH_NONE;
}

dd_string rt_path_leaf(const dd_string path)
{
	if (rt_path_is_root(path)) return path;
	const size_t last = last_separator(path);
	if (last == RT_PATH_NONE) return path;
	return ld_string_sub(path, last + 1, path.len - last - 1);
}

dd_string rt_path_parent(const dd_string path)
{
	if (rt_path_is_root(path)) return path;
	const size_t last = last_separator(path);
	if (last == RT_PATH_NONE) return path;
	if (!rt_host_is_windows() && last == 0) return ld_string_sub(path, 0, 1);
	if (rt_host_is_windows() && last < 2) return path;
	return ld_string_sub(path, 0, last);
}

dd_string rt_path_extension(const dd_string path)
{
	const dd_string leaf = rt_path_leaf(path);
	for (size_t i = leaf.len; i > 0; --i)
	{
		if (leaf.p[i - 1] == '.') return ld_string_sub(leaf, i - 1, leaf.len - (i - 1));
	}
	return ld_string_sub(leaf, leaf.len, 0);
}

dd_status rt_path_join(dd_arena* arena, const dd_string folder, const dd_string name, dd_string* out)
{
	if (name.len == 0) return rt_path_normalize(folder, arena, out);
	const bool separator = folder.len > 0 && !is_sep(folder.p[folder.len - 1]) && !is_sep(name.p[0]);
	const size_t size = folder.len + (separator ? 1 : 0) + name.len;
	uint8_t* p = dd_arena_alloc_uninit(arena, size, 1);
	if (p == NULL) return DD_NO_MEMORY;
	if (folder.len != 0) memcpy(p, folder.p, folder.len);
	if (separator) p[folder.len] = rt_path_separator();
	memcpy(p + folder.len + (separator ? 1 : 0), name.p, name.len);
	return rt_path_normalize(ld_string_make(p, size), arena, out);
}

// The bytes of path that folder's spelling covers, when folder is a prefix of path, or RT_PATH_NONE.
static size_t prefix_length(const dd_string path, const dd_string folder, const bool fold)
{
	size_t at = 0;
	size_t want = 0;
	while (want < folder.len)
	{
		if (at >= path.len) return RT_PATH_NONE;
		const uint32_t a = canonical(txt_utf8_pop(path, &at), fold);
		const uint32_t b = canonical(txt_utf8_pop(folder, &want), fold);
		if (a != b) return RT_PATH_NONE;
	}
	return at;
}

bool rt_path_contains(const dd_string folder, const dd_string path)
{
	if (folder.len >= path.len) return rt_path_compare(folder, path) == 0;
	const size_t consumed = prefix_length(path, folder, rt_host_names_fold_case());
	if (consumed == RT_PATH_NONE) return false;
	const size_t boundary = folder.len == 0 ? 0 : consumed - (is_sep(folder.p[folder.len - 1]) ? 1 : 0);
	return path.len == boundary || is_sep(path.p[boundary]);
}

// The sign of the first code point at which a and b differ, comparing code points as canonical; 0 when they are equal.
static int32_t compare_code_points(const dd_string a, const dd_string b, const bool fold)
{
	size_t pa = 0;
	size_t pb = 0;
	for (;;)
	{
		const bool ea = pa >= a.len;
		const bool eb = pb >= b.len;
		if (ea || eb) return ea == eb ? 0 : ea ? -1 : 1;
		const uint32_t ca = canonical(txt_utf8_pop(a, &pa), fold);
		const uint32_t cb = canonical(txt_utf8_pop(b, &pb), fold);
		if (ca != cb) return ca < cb ? -1 : 1;
	}
}

int32_t rt_path_compare(const dd_string a, const dd_string b)
{
	const bool fold = rt_host_names_fold_case();
	const int32_t folded = compare_code_points(a, b, true);
	if (folded != 0 || fold) return folded;
	return compare_code_points(a, b, false);
}

uint64_t rt_path_key(const dd_string path)
{
	const bool fold = rt_host_names_fold_case();
	uint64_t hash = UINT64_C(0xCBF29CE484222325);
	size_t at = 0;
	while (at < path.len)
	{
		const uint32_t cp = canonical(txt_utf8_pop(path, &at), fold);
		for (uint32_t shift = 0; shift < 32; shift += 8)
		{
			hash ^= (cp >> shift) & 0xFFu;
			hash *= UINT64_C(0x100000001B3);
		}
	}
	return hash;
}

bool rt_path_is_usable(const dd_string text)
{
	return text.len != 0 && text.len <= RT_PATH_MAX && (text.len == 0 || memchr(text.p, 0, text.len) == NULL);
}
