// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_code.h"

#include "libdesktop/sys/time.h"
#include "libdesktop/text/date.h"

#include <stdio.h>
#include <string.h>

// ---- Names ------------------------------------------------------------------------------------------------------------

static uint8_t fold(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

// Equal under ASCII case folding, which every name the classifier compares is in.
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

// The extension of name's last part, from its last dot and including it. A name that starts with a dot has none, as
// the C++ classifier has it.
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

// ---- Classification ---------------------------------------------------------------------------------------------------

static const char* const cpp_source_exts[] = {".cpp", ".cc", ".cxx", ".c", ".m", ".mm", ".ixx", ".cu"};
static const char* const cpp_header_exts[] = {".h", ".hpp", ".hh", ".hxx", ".inl", ".tpp", ".ipp"};
static const char* const typescript_exts[] = {".ts", ".tsx", ".js", ".jsx", ".mjs", ".cjs"};
static const char* const build_exts[] = {".cmake",  ".ninja",  ".gn",    ".gni",     ".vcxproj", ".sln",
                                         ".csproj", ".fsproj", ".props", ".targets", ".mk",      ".just"};
static const char* const doc_exts[] = {".md", ".markdown", ".txt", ".rst", ".adoc"};
static const char* const script_exts[] = {".py",  ".pyw", ".ps1", ".psm1", ".psd1", ".sh",
                                          ".bat", ".cmd", ".go",  ".asm",  ".s"};
static const char* const data_exts[] = {".json", ".xml",  ".yaml",  ".yml",  ".toml", ".csv",  ".ini",
                                        ".sql",  ".hlsl", ".hlsli", ".glsl", ".rc",   ".html", ".css"};
static const char* const build_names[] = {"CMakeLists.txt",
                                          "CMakePresets.json",
                                          "CMakeUserPresets.json",
                                          "Makefile",
                                          "meson.build",
                                          "dd.psd1",
                                          "dd",
                                          "Cargo.toml",
                                          "Cargo.lock",
                                          "package.json",
                                          "tsconfig.json",
                                          "pyproject.toml",
                                          "go.mod",
                                          "Justfile"};

static bool name_is_one_of(dd_string name, const char* const* names, size_t count)
{
	return ext_is(name, names, count);
}

rt_code_category rt_code_category_of(dd_string path)
{
	const dd_string name = leaf_of(path);
	if (name_is_one_of(name, build_names, sizeof build_names / sizeof build_names[0])) return RT_CODE_BUILD;

	const dd_string ext = extension_of(name);
	if (ext.len == 0) return RT_CODE_OTHER;
	if (ext_is(ext, cpp_source_exts, sizeof cpp_source_exts / sizeof cpp_source_exts[0])) return RT_CODE_CPP_SOURCE;
	if (ext_is(ext, cpp_header_exts, sizeof cpp_header_exts / sizeof cpp_header_exts[0])) return RT_CODE_CPP_HEADER;
	if (same_name(ext, dd_string_cstr(".rs"))) return RT_CODE_RUST;
	if (same_name(ext, dd_string_cstr(".cs"))) return RT_CODE_CSHARP;
	if (ext_is(ext, typescript_exts, sizeof typescript_exts / sizeof typescript_exts[0])) return RT_CODE_TYPESCRIPT;
	if (ext_is(ext, build_exts, sizeof build_exts / sizeof build_exts[0])) return RT_CODE_BUILD;
	if (ext_is(ext, doc_exts, sizeof doc_exts / sizeof doc_exts[0])) return RT_CODE_DOCS;
	if (ext_is(ext, script_exts, sizeof script_exts / sizeof script_exts[0])) return RT_CODE_SCRIPTS;
	if (ext_is(ext, data_exts, sizeof data_exts / sizeof data_exts[0])) return RT_CODE_DATA;
	return RT_CODE_OTHER;
}

rt_language rt_code_language_of(dd_string path)
{
	const dd_string ext = extension_of(path);
	if (ext.len == 0) return RT_LANG_NONE;

	static const char* const cpp_exts[] = {".cpp", ".cc",  ".cxx", ".c", ".h",  ".hpp", ".hh",
	                                       ".hxx", ".inl", ".ixx", ".m", ".mm", ".cu"};
	static const char* const python_exts[] = {".py", ".pyw"};
	if (ext_is(ext, cpp_exts, sizeof cpp_exts / sizeof cpp_exts[0])) return RT_LANG_CPP;
	if (same_name(ext, dd_string_cstr(".rs"))) return RT_LANG_RUST;
	if (same_name(ext, dd_string_cstr(".cs"))) return RT_LANG_CSHARP;
	if (ext_is(ext, typescript_exts, sizeof typescript_exts / sizeof typescript_exts[0])) return RT_LANG_TYPESCRIPT;
	if (ext_is(ext, python_exts, sizeof python_exts / sizeof python_exts[0])) return RT_LANG_PYTHON;
	return RT_LANG_NONE;
}

bool rt_code_is_code_category(const rt_code_category category)
{
	return category == RT_CODE_CPP_SOURCE || category == RT_CODE_CPP_HEADER || category == RT_CODE_RUST ||
	       category == RT_CODE_CSHARP || category == RT_CODE_TYPESCRIPT || category == RT_CODE_SCRIPTS;
}

dd_string rt_code_category_name(const rt_code_category category)
{
	switch (category)
	{
	case RT_CODE_CPP_SOURCE: return dd_string_cstr("C/C++ Sources");
	case RT_CODE_CPP_HEADER: return dd_string_cstr("C/C++ Headers");
	case RT_CODE_RUST: return dd_string_cstr("Rust");
	case RT_CODE_CSHARP: return dd_string_cstr("C#");
	case RT_CODE_TYPESCRIPT: return dd_string_cstr("TypeScript & JS");
	case RT_CODE_BUILD: return dd_string_cstr("Build & Project");
	case RT_CODE_DOCS: return dd_string_cstr("Docs & Markdown");
	case RT_CODE_SCRIPTS: return dd_string_cstr("Python & Scripts");
	case RT_CODE_DATA: return dd_string_cstr("Config & Web");
	case RT_CODE_OTHER:
	case RT_CODE_COUNT: return dd_string_cstr("Other Files");
	}
	return dd_string_cstr("Other Files");
}

dd_string rt_code_category_short_name(const rt_code_category category)
{
	switch (category)
	{
	case RT_CODE_CPP_SOURCE: return dd_string_cstr("C++");
	case RT_CODE_CPP_HEADER: return dd_string_cstr("Headers");
	case RT_CODE_RUST: return dd_string_cstr("Rust");
	case RT_CODE_CSHARP: return dd_string_cstr("C#");
	case RT_CODE_TYPESCRIPT: return dd_string_cstr("TS/JS");
	case RT_CODE_BUILD: return dd_string_cstr("Build");
	case RT_CODE_DOCS: return dd_string_cstr("Docs");
	case RT_CODE_SCRIPTS: return dd_string_cstr("Scripts");
	case RT_CODE_DATA: return dd_string_cstr("Data");
	case RT_CODE_OTHER:
	case RT_CODE_COUNT: return dd_string_cstr("Other");
	}
	return dd_string_cstr("Other");
}

dd_string rt_code_language_name(const rt_language language)
{
	switch (language)
	{
	case RT_LANG_CPP: return dd_string_cstr("C/C++");
	case RT_LANG_RUST: return dd_string_cstr("Rust");
	case RT_LANG_CSHARP: return dd_string_cstr("C#");
	case RT_LANG_TYPESCRIPT: return dd_string_cstr("TypeScript/JS");
	case RT_LANG_PYTHON: return dd_string_cstr("Python");
	case RT_LANG_NONE:
	case RT_LANG_COUNT: return dd_string_cstr("Other");
	}
	return dd_string_cstr("Other");
}

// ---- Folder rules -----------------------------------------------------------------------------------------------------

// Whether one of the folders above path's name (not the name itself) is named one of names.
static bool in_folder_named(dd_string path, const char* const* names, size_t count)
{
	size_t start = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		if (!is_separator(path.p[i])) continue;
		const dd_string folder = ld_string_make(path.p + start, i - start);
		for (size_t n = 0; n < count; ++n)
			if (same_name(folder, dd_string_cstr(names[n]))) return true;
		start = i + 1;
	}
	return false;
}

static bool ends_with_any(dd_string name, const char* const* endings, size_t count)
{
	for (size_t n = 0; n < count; ++n)
	{
		const dd_string ending = dd_string_cstr(endings[n]);
		if (name.len >= ending.len && same_name(ld_string_make(name.p + name.len - ending.len, ending.len), ending))
			return true;
	}
	return false;
}

bool rt_code_is_generated_or_vendored(dd_string rel_path)
{
	static const char* const folders[] = {"generated",   "vendor",     "vendors",      "third_party",
	                                      "third-party", "thirdparty", "3rdparty",     "external",
	                                      "externals",   "extern",     "node_modules", "wtl"};
	static const char* const endings[] = {".g.cs",  ".designer.cs", "_rtcd.h", ".pb.h",
	                                      ".pb.cc", "_pb2.py",      ".min.js", ".generated.h"};

	// A hidden folder holds a tool's own files, such as a vendored .dd, .yarn or .mvn, but .github is the project's
	size_t start = 0;
	for (size_t i = 0; i < rel_path.len; ++i)
	{
		if (!is_separator(rel_path.p[i])) continue;
		const dd_string folder = ld_string_make(rel_path.p + start, i - start);
		if (folder.len > 1 && folder.p[0] == '.' && !same_name(folder, dd_string_cstr("..")) &&
		    !same_name(folder, dd_string_cstr(".github")))
			return true;
		start = i + 1;
	}
	return in_folder_named(rel_path, folders, sizeof folders / sizeof folders[0]) ||
	       ends_with_any(leaf_of(rel_path), endings, sizeof endings / sizeof endings[0]);
}

bool rt_code_is_implementation_part(dd_string rel_path)
{
	static const char* const folders[] = {"detail", "details", "impl", "internal", "inl"};
	static const char* const endings[] = {"-inl.h", "_inl.h", ".inl", ".ipp", ".tpp", "_impl.h", "-impl.h", ".impl.h"};
	return in_folder_named(rel_path, folders, sizeof folders / sizeof folders[0]) ||
	       ends_with_any(leaf_of(rel_path), endings, sizeof endings / sizeof endings[0]);
}

// ---- Days -------------------------------------------------------------------------------------------------------------

int32_t rt_code_unix_to_day(const int64_t unix_seconds)
{
	if (unix_seconds <= 0) return 0;
	const uint64_t ticks = TXT_DATE_OFFSET_1970 + (uint64_t)unix_seconds * TXT_DATE_INTERVALS_PER_SECOND;
	return (int32_t)txt_date_to_days((txt_date){ticks});
}

int32_t rt_code_ticks_to_day(const uint64_t ticks)
{
	return ticks == 0 ? 0 : (int32_t)txt_date_to_days((txt_date){ticks});
}

int32_t rt_code_today_day(void)
{
	return (int32_t)txt_date_to_days((txt_date){(uint64_t)sys_utc_now()});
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

dd_status rt_code_format_bytes(const uint64_t bytes, dd_arena* arena, dd_string* text)
{
	char buf[64];
	if (bytes < 1024) snprintf(buf, sizeof buf, "%" PRIu64 " B", bytes);
	else if (bytes < UINT64_C(1024) * 1024) snprintf(buf, sizeof buf, "%.1f KB", (double)bytes / 1024.0);
	else if (bytes < UINT64_C(1024) * 1024 * 1024)
		snprintf(buf, sizeof buf, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
	else snprintf(buf, sizeof buf, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
	return store(arena, buf, text);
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

dd_status rt_code_format_short_day(const int32_t day, dd_arena* arena, dd_string* text)
{
	if (day == 0)
	{
		*text = ld_string_make(NULL, 0);
		return DD_OK;
	}
	const txt_day d = day_fields(day);
	const int32_t m = d.month < 1 ? 0 : d.month > 12 ? 11 : d.month - 1;
	char buf[32];
	snprintf(buf, sizeof buf, "%s %" PRId32, month_names[m], (int32_t)d.day);
	return store(arena, buf, text);
}

// ---- Stats ------------------------------------------------------------------------------------------------------------

static const size_t day_block_min = 64;

dd_status rt_code_stats_init(rt_code_stats* stats)
{
	memset(stats, 0, sizeof *stats);
	dd_arena_init_growable(&stats->text, rt_alloc(), 0);
	dd_arena_init_growable(&stats->days_arena, rt_alloc(), 0);
	return DD_OK;
}

void rt_code_stats_free(rt_code_stats* stats)
{
	dd_arena_free(&stats->text);
	dd_arena_free(&stats->days_arena);
	memset(stats, 0, sizeof *stats);
}

// Keeps days newest first: the bucket of day, made where it belongs when there is none.
static dd_status add_to_day(rt_code_stats* stats, const int32_t day, const uint64_t bytes)
{
	size_t at = 0;
	while (at < stats->days_count && stats->days[at].day > day) ++at;
	if (at < stats->days_count && stats->days[at].day == day)
	{
		stats->days[at].files += 1;
		stats->days[at].bytes += bytes;
		return DD_OK;
	}
	if (stats->days_count == stats->days_cap)
	{
		const size_t cap = stats->days_cap == 0 ? day_block_min : stats->days_cap * 2;
		rt_code_day* grown = dd_arena_alloc(&stats->days_arena, cap * sizeof *grown, _Alignof(rt_code_day));
		if (grown == NULL) return DD_NO_MEMORY;
		if (stats->days_count != 0) memcpy(grown, stats->days, stats->days_count * sizeof *grown);
		stats->days = grown;
		stats->days_cap = cap;
	}
	memmove(stats->days + at + 1, stats->days + at, (stats->days_count - at) * sizeof *stats->days);
	stats->days[at] = (rt_code_day){day, 1, bytes};
	++stats->days_count;
	return DD_OK;
}

dd_status rt_code_stats_add_file(rt_code_stats* stats, dd_string name, const uint64_t bytes,
                                 const uint64_t modified_ticks)
{
	const rt_code_category category = rt_code_category_of(name);
	rt_code_category_stats* cs = &stats->categories[category];
	++cs->files;
	cs->bytes += bytes;
	// As the C++ program has it, a file as large as the largest so far takes its place
	if (bytes >= cs->largest_bytes)
	{
		const dd_string copy = dd_arena_string(&stats->text, name);
		if (copy.p == NULL) return DD_NO_MEMORY;
		cs->largest_bytes = bytes;
		cs->largest_name = copy;
	}
	++stats->total_files;
	stats->total_bytes += bytes;

	const int32_t day = rt_code_ticks_to_day(modified_ticks);
	return day > 0 ? add_to_day(stats, day, bytes) : DD_OK;
}

void rt_code_stats_add_folder(rt_code_stats* stats)
{
	++stats->total_folders;
}
