// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_code.h"

#include "libdesktop/text/date.h"

#include <stdio.h>
#include <string.h>

// ---- Names ------------------------------------------------------------------------------------------------------------

static uint8_t fold(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

// Equal under ASCII case folding.
static bool same_name(dd_string a, dd_string b)
{
	if (a.len != b.len) return false;
	for (size_t i = 0; i < a.len; ++i)
		if (fold(a.p[i]) != fold(b.p[i])) return false;
	return true;
}

static bool is_separator(uint8_t c)
{
	return c == '/' || c == '\\';
}

// The text after the last separator of path, or path itself when it has none.
static dd_string leaf_of(dd_string path)
{
	size_t start = path.len;
	while (start > 0 && !is_separator(path.p[start - 1])) --start;
	return ld_string_make(path.p + start, path.len - start);
}

// The extension of name's last part, from its last dot and including it. A name that starts with a dot has none.
static dd_string extension_of(dd_string name)
{
	const dd_string base = leaf_of(name);
	size_t dot = base.len;
	while (dot > 0 && base.p[dot - 1] != '.') --dot;
	if (dot == 0 || dot == base.len || dot == 1) return ld_string_make(base.p, 0);
	return ld_string_make(base.p + dot - 1, base.len - dot + 1);
}

static bool ext_is(dd_string ext, const char* const* exts, size_t count)
{
	for (size_t i = 0; i < count; ++i)
		if (same_name(ext, dd_string_cstr(exts[i]))) return true;
	return false;
}

// ---- Languages --------------------------------------------------------------------------------------------------------

static const char* const cpp_source_exts[] = {".cpp", ".cc", ".cxx", ".c", ".m", ".mm", ".ixx", ".cu"};
static const char* const cpp_header_exts[] = {".h", ".hpp", ".hh", ".hxx", ".inl", ".tpp", ".ipp", ".cuh"};
static const char* const typescript_exts[] = {".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".mjs", ".cjs"};

bool rt_code_is_header(dd_string path)
{
	return ext_is(extension_of(path), cpp_header_exts, sizeof cpp_header_exts / sizeof cpp_header_exts[0]);
}

rt_language rt_code_language_of(dd_string path)
{
	const dd_string ext = extension_of(path);
	if (ext.len == 0) return RT_LANG_NONE;

	static const char* const python_exts[] = {".py", ".pyw", ".pyi"};
	if (ext_is(ext, cpp_source_exts, sizeof cpp_source_exts / sizeof cpp_source_exts[0]) ||
	    ext_is(ext, cpp_header_exts, sizeof cpp_header_exts / sizeof cpp_header_exts[0]))
		return RT_LANG_CPP;
	if (same_name(ext, dd_string_cstr(".rs"))) return RT_LANG_RUST;
	if (same_name(ext, dd_string_cstr(".cs"))) return RT_LANG_CSHARP;
	if (ext_is(ext, typescript_exts, sizeof typescript_exts / sizeof typescript_exts[0])) return RT_LANG_TYPESCRIPT;
	if (ext_is(ext, python_exts, sizeof python_exts / sizeof python_exts[0])) return RT_LANG_PYTHON;
	return RT_LANG_NONE;
}

txt_language rt_code_syntax_of(dd_string path)
{
	const txt_language language = txt_language_from_path(path);
	if (rt_code_language_of(path) != RT_LANG_CPP) return language;
	return language == TXT_LANG_C ? TXT_LANG_C : TXT_LANG_CPP;
}

// ---- Days -------------------------------------------------------------------------------------------------------------

int32_t rt_code_unix_to_day(const int64_t unix_seconds)
{
	if (unix_seconds <= 0) return 0;
	const uint64_t ticks = TXT_DATE_OFFSET_1970 + (uint64_t)unix_seconds * TXT_DATE_INTERVALS_PER_SECOND;
	return (int32_t)txt_date_to_days((txt_date){ticks});
}

// The calendar fields of a day counted from 1601-01-01, read through core::date_t's rule.
static txt_day day_fields(const int32_t day)
{
	return txt_date_to_day(txt_date_from_days((uint32_t)day));
}

static const char* const month_names[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static dd_status store(dd_arena* arena, const char* text, dd_string* out)
{
	const dd_string made = dd_arena_string(arena, dd_string_cstr(text));
	if (made.p == NULL) return DD_NO_MEMORY;
	*out = made;
	return DD_OK;
}

dd_status rt_code_format_day(const int32_t day, dd_arena* arena, dd_string* text)
{
	if (day == 0)
	{
		*text = ld_string_make(NULL, 0);
		return DD_OK;
	}
	const txt_day d = day_fields(day);
	const int32_t m = d.month < 1 ? 0 : d.month > 12 ? 11 : d.month - 1;
	char buf[64];
	snprintf(buf, sizeof buf, "%" PRId32 " %s %" PRId32, (int32_t)d.day, month_names[m], (int32_t)d.year);
	return store(arena, buf, text);
}
