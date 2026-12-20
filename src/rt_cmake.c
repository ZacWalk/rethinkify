// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 5). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// cmake_project.cpp: the presets of a folder are read as data - CMakePresets.json and CMakeUserPresets.json with their includes,
// inheritance, conditions and macros - together with the File API replies a configure left in its build folder, the include
// folders of compile_commands.json, and the Visual Studio and tool lookups. Nothing here runs CMake or writes a file, except the
// empty File API query that a Run asks for (rt_cmake_ensure_file_api_query).

#include "rt_cmake.h"

#include "rt_path.h"
#include "rt_proc.h"
#include "rt_projects.h"
#include "rt_seams.h"
#include "rt_util.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/program.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/wildcard.h"

#include <string.h>

enum
{
	// Presets inherit and include this deep (cmake_project.cpp's depth limits).
	cm_include_depth_max = 8,
	cm_condition_depth_max = 16,
	// The largest file read: a presets file, a reply or compile_commands.json (read_whole_file).
	cm_file_max = 32 * 1024 * 1024,
};

// ---- Text --------------------------------------------------------------------------------------------------------------------

static dd_string none(void)
{
	return (dd_string){0};
}

static bool cm_eq(dd_string a, dd_string b)
{
	return dd_string_eq(a, b);
}

static bool cm_eq_ic(dd_string a, dd_string b)
{
	return txt_icmp(a, b) == 0;
}

static bool cm_starts(dd_string s, dd_string prefix)
{
	return s.len >= prefix.len && (prefix.len == 0 || memcmp(s.p, prefix.p, prefix.len) == 0);
}

static bool cm_ends(dd_string s, dd_string suffix)
{
	return s.len >= suffix.len && (suffix.len == 0 || memcmp(s.p + (s.len - suffix.len), suffix.p, suffix.len) == 0);
}

// The offset of sub in s from `from`, or SIZE_MAX.
static size_t cm_find(dd_string s, dd_string sub, size_t from)
{
	if (sub.len == 0) return from <= s.len ? from : SIZE_MAX;
	for (size_t i = from; i + sub.len <= s.len; ++i)
		if (s.p[i] == sub.p[0] && memcmp(s.p + i, sub.p, sub.len) == 0) return i;
	return SIZE_MAX;
}

static size_t cm_find_byte(dd_string s, uint8_t c, size_t from)
{
	for (size_t i = from; i < s.len; ++i)
		if (s.p[i] == c) return i;
	return SIZE_MAX;
}

// Whether sub occurs in s, folding case as core::ifind does.
static bool cm_has_ic(dd_string s, dd_string sub)
{
	size_t at = 0;
	return txt_ifind(s, sub, &at);
}

// Bytes in order, as std::string compares them.
static int32_t cm_compare(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int32_t c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	if (c != 0) return c;
	return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

// A copy in arena; empty for empty text.
static dd_string copy_text(dd_arena* arena, dd_string s)
{
	if (s.len == 0) return none();
	return dd_arena_string(arena, s);
}

static dd_string join(dd_arena* arena, dd_string folder, dd_string name)
{
	dd_string out = none();
	if (rt_path_join(arena, folder, name, &out) != DD_OK) return none();
	return out;
}

// A growable list in an arena: its items, their count and their room.
typedef struct cm_vec
{
	uint8_t* items;
	size_t count;
	size_t cap;
} cm_vec;

#define CM_AT(v, T, i) (((T*)(v)->items)[i])

static bool cm_push(dd_arena* arena, cm_vec* v, size_t size, size_t align, const void* item)
{
	if (v->count == v->cap)
	{
		const size_t cap = v->cap == 0 ? 8 : v->cap * 2;
		uint8_t* grown = dd_arena_grow(arena, v->items, v->cap * size, cap * size, align);
		if (grown == NULL) return false;
		v->items = grown;
		v->cap = cap;
	}
	memcpy(v->items + v->count * size, item, size);
	++v->count;
	return true;
}

#define CM_PUSH(arena, v, T, item) cm_push((arena), (v), sizeof(T), _Alignof(T), &(item))

// A text built in an arena, grown by doubling.
typedef struct cm_sb
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
} cm_sb;

static void sb_bytes(cm_sb* b, const uint8_t* bytes, size_t n)
{
	if (n == 0) return;
	if (b->len + n > b->cap)
	{
		size_t cap = b->cap == 0 ? 64 : b->cap;
		while (cap < b->len + n) cap *= 2;
		uint8_t* grown = dd_arena_grow(b->arena, b->p, b->cap, cap, 1);
		if (grown == NULL) return;
		b->p = grown;
		b->cap = cap;
	}
	memcpy(b->p + b->len, bytes, n);
	b->len += n;
}

static void sb_text(cm_sb* b, dd_string s)
{
	sb_bytes(b, s.p, s.len);
}

static void sb_char(cm_sb* b, uint8_t c)
{
	sb_bytes(b, &c, 1);
}

static dd_string sb_done(const cm_sb* b)
{
	return ld_string_make(b->p, b->len);
}

// ---- Host and environment ----------------------------------------------------------------------------------------------------

static dd_string host_arch(void)
{
#if defined(_M_ARM64) || defined(__aarch64__)
	return dd_string_cstr("arm64");
#elif defined(_M_IX86) || defined(__i386__)
	return dd_string_cstr("x86");
#else
	return dd_string_cstr("x64");
#endif
}

static bool host_is_windows(void)
{
	return rt_host_is_windows();
}

// The value of an environment variable, or empty. Names fold case on Windows, as the C++ program's lookup does.
static dd_string read_env(dd_string name, dd_arena* arena)
{
	if (name.len == 0) return none();
	dd_view_string overrides = {0};
	dd_view_string env = {0};
	if (sys_environment_with(overrides, arena, &env) != DD_OK) return none();
	for (size_t i = 0; i < env.len; ++i)
	{
		const dd_string entry = env.p[i];
		const size_t eq = cm_find_byte(entry, '=', 1);
		if (eq == SIZE_MAX) continue;
		const dd_string key = ld_string_sub(entry, 0, eq);
		const bool same = host_is_windows() ? cm_eq_ic(key, name) : cm_eq(key, name);
		if (same) return ld_string_sub(entry, eq + 1, entry.len - eq - 1);
	}
	return none();
}

// ---- Paths and files -----------------------------------------------------------------------------------------------------------

static bool state_of(dd_string path, sys_path_state* state)
{
	if (path.len == 0) return false;
	dd_error error = {0};
	memset(state, 0, sizeof *state);
	return sys_path_state_get(path, state, &error) == DD_OK && state->presence == SYS_PRESENCE_FOUND;
}

bool rt_cmake_path_exists(dd_string path)
{
	sys_path_state state;
	return state_of(path, &state);
}

bool rt_cmake_path_is_dir(dd_string path)
{
	sys_path_state state;
	return state_of(path, &state) && (state.flags & SYS_STATE_DIRECTORY) != 0;
}

dd_string rt_cmake_read_text(dd_string path, uint64_t max_bytes, dd_arena* arena)
{
	if (path.len == 0) return none();
	dd_error se;
	memset(&se, 0, sizeof se);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;
	sys_file file;
	memset(&file, 0, sizeof file);
	if (sys_file_open(path, mode, &file, &se) != DD_OK) return none();

	uint64_t size = 0;
	if (sys_file_size(&file, &size, &se) != DD_OK || size == 0 || size > max_bytes)
	{
		sys_file_close(&file);
		return none();
	}
	uint8_t* bytes = dd_arena_alloc_uninit(arena, (size_t)size, 1);
	if (bytes == NULL)
	{
		sys_file_close(&file);
		return none();
	}
	size_t got = 0;
	while (got < (size_t)size)
	{
		size_t done = 0;
		if (sys_file_read_at(&file, got, ld_slice_u8_make(bytes + got, (size_t)size - got), &done, &se) != DD_OK ||
		    done == 0)
			break;
		got += done;
	}
	sys_file_close(&file);
	return ld_string_make(bytes, got);
}

// The path with the host's separators, its trailing separators dropped (normalize_path).
static dd_string normalize_path(dd_string s, dd_arena* arena)
{
	uint8_t* copy = dd_arena_alloc_uninit(arena, s.len == 0 ? 1 : s.len, 1);
	if (copy == NULL) return none();
	const uint8_t from = host_is_windows() ? '/' : '\\';
	const uint8_t to = host_is_windows() ? '\\' : '/';
	for (size_t i = 0; i < s.len; ++i) copy[i] = s.p[i] == from ? to : s.p[i];
	size_t len = s.len;
	while (len > 3 && (copy[len - 1] == '\\' || copy[len - 1] == '/')) --len;
	return ld_string_make(copy, len);
}

// A relative path resolved against base (resolve_relative_dir); an absolute one is only normalised.
static dd_string resolve_dir(dd_string base, dd_string rel, dd_arena* arena)
{
	if (rel.len == 0) return none();
	if (rt_path_is_absolute(rel) || (rel.len > 2 && rel.p[1] == ':') || rel.p[0] == '/' ||
	    cm_starts(rel, dd_string_cstr("\\\\")))
		return normalize_path(rel, arena);
	cm_sb b = {arena, NULL, 0, 0};
	sb_text(&b, base);
	if (b.len > 0 && !rt_path_is_separator(b.p[b.len - 1])) sb_char(&b, host_is_windows() ? '\\' : '/');
	sb_text(&b, rel);
	return normalize_path(sb_done(&b), arena);
}

// ---- JSON (txt_json, read as cmake_project.cpp's json::value is) ---------------------------------------------------------------

txt_json_node rt_json_member(const txt_json* doc, txt_json_node object, dd_string key)
{
	txt_json_node found = TXT_JSON_NONE;
	if (object == TXT_JSON_NONE || txt_json_kind_of(doc, object) != TXT_JSON_OBJECT) return found;
	const size_t count = txt_json_member_count(doc, object);
	for (size_t i = 0; i < count; ++i)
		if (dd_string_eq(txt_json_member_key(doc, object, i), key)) found = txt_json_member_value(doc, object, i);
	return found;
}

dd_string rt_json_text(const txt_json* doc, txt_json_node node)
{
	if (node == TXT_JSON_NONE || txt_json_kind_of(doc, node) != TXT_JSON_STRING) return none();
	return txt_json_string(doc, node);
}

bool rt_json_bool(const txt_json* doc, txt_json_node node, bool fallback)
{
	if (node == TXT_JSON_NONE) return fallback;
	switch (txt_json_kind_of(doc, node))
	{
	case TXT_JSON_TRUE: return true;
	case TXT_JSON_FALSE: return false;
	case TXT_JSON_NULL:
	case TXT_JSON_OBJECT:
	case TXT_JSON_ARRAY:
	case TXT_JSON_STRING:
	case TXT_JSON_NUMBER: return fallback;
	}
	return fallback;
}

int64_t rt_json_integer(const txt_json* doc, txt_json_node node, int64_t fallback)
{
	if (node == TXT_JSON_NONE || txt_json_kind_of(doc, node) != TXT_JSON_NUMBER) return fallback;
	if (txt_json_is_int64(doc, node)) return txt_json_get_int64(doc, node);
	if (txt_json_is_double(doc, node)) return (int64_t)txt_json_get_double(doc, node);
	return fallback;
}

bool rt_json_is(const txt_json* doc, txt_json_node node, txt_json_kind kind)
{
	return node != TXT_JSON_NONE && txt_json_kind_of(doc, node) == kind;
}

// Whether the member at index is the first of its key: C++'s object keeps a key once, where it first appears.
static bool json_first_of_key(const txt_json* doc, txt_json_node object, size_t index)
{
	const dd_string key = txt_json_member_key(doc, object, index);
	for (size_t j = 0; j < index; ++j)
		if (dd_string_eq(txt_json_member_key(doc, object, j), key)) return false;
	return true;
}

size_t rt_json_member_count(const txt_json* doc, txt_json_node object)
{
	if (object == TXT_JSON_NONE || txt_json_kind_of(doc, object) != TXT_JSON_OBJECT) return 0;
	size_t count = 0;
	const size_t members = txt_json_member_count(doc, object);
	for (size_t i = 0; i < members; ++i)
		if (json_first_of_key(doc, object, i)) ++count;
	return count;
}

txt_json_node rt_json_member_at(const txt_json* doc, txt_json_node object, size_t index, dd_string* key)
{
	*key = none();
	if (object == TXT_JSON_NONE || txt_json_kind_of(doc, object) != TXT_JSON_OBJECT) return TXT_JSON_NONE;
	size_t seen = 0;
	const size_t members = txt_json_member_count(doc, object);
	for (size_t i = 0; i < members; ++i)
	{
		if (!json_first_of_key(doc, object, i)) continue;
		if (seen++ != index) continue;
		*key = txt_json_member_key(doc, object, i);
		return rt_json_member(doc, object, *key);
	}
	return TXT_JSON_NONE;
}

static size_t json_count(const txt_json* doc, txt_json_node array)
{
	return rt_json_is(doc, array, TXT_JSON_ARRAY) ? txt_json_element_count(doc, array) : 0;
}

// ---- Macros and conditions (expand_macros, evaluate_condition, vendor_allows_host) --------------------------------------------

typedef struct macro_ctx
{
	dd_string source_dir;
	dd_string source_parent_dir;
	dd_string source_dir_name;
	dd_string file_dir;
	dd_string preset_name;
	dd_string host;
} macro_ctx;

// ${name} for the names above, $env{NAME} and $penv{NAME} from the environment; anything else stays as it is.
static dd_string expand(const macro_ctx* ctx, dd_string text, dd_arena* arena)
{
	cm_sb out = {arena, NULL, 0, 0};
	size_t i = 0;
	while (i < text.len)
	{
		if (text.p[i] == '$')
		{
			if (i + 1 < text.len && text.p[i + 1] == '{')
			{
				const size_t close = cm_find_byte(text, '}', i + 2);
				if (close != SIZE_MAX)
				{
					const dd_string var = ld_string_sub(text, i + 2, close - (i + 2));
					dd_string value = none();
					bool known = true;
					if (cm_eq(var, dd_string_cstr("sourceDir"))) value = ctx->source_dir;
					else if (cm_eq(var, dd_string_cstr("sourceParentDir"))) value = ctx->source_parent_dir;
					else if (cm_eq(var, dd_string_cstr("sourceDirName"))) value = ctx->source_dir_name;
					else if (cm_eq(var, dd_string_cstr("fileDir"))) value = ctx->file_dir;
					else if (cm_eq(var, dd_string_cstr("presetName"))) value = ctx->preset_name;
					else if (cm_eq(var, dd_string_cstr("hostSystemName"))) value = ctx->host;
					else if (cm_eq(var, dd_string_cstr("pathListSep")))
						value = host_is_windows() ? dd_string_cstr(";") : dd_string_cstr(":");
					else if (cm_eq(var, dd_string_cstr("dollar"))) value = dd_string_cstr("$");
					else known = false;
					if (known) sb_text(&out, value);
					else sb_bytes(&out, text.p + i, close - i + 1);
					i = close + 1;
					continue;
				}
			}
			else if (cm_starts(ld_string_sub(text, i, text.len - i), dd_string_cstr("$env{")) ||
			         cm_starts(ld_string_sub(text, i, text.len - i), dd_string_cstr("$penv{")))
			{
				const size_t open = cm_find_byte(text, '{', i);
				const size_t close = open == SIZE_MAX ? SIZE_MAX : cm_find_byte(text, '}', open + 1);
				if (close != SIZE_MAX)
				{
					const dd_string value = read_env(ld_string_sub(text, open + 1, close - (open + 1)), arena);
					sb_text(&out, value);
					i = close + 1;
					continue;
				}
			}
		}
		sb_char(&out, text.p[i]);
		++i;
	}
	return sb_done(&out);
}

static bool evaluate(const txt_json* doc, txt_json_node cond, const macro_ctx* ctx, dd_arena* arena, int32_t depth)
{
	if (depth > cm_condition_depth_max || cond == TXT_JSON_NONE || rt_json_is(doc, cond, TXT_JSON_NULL)) return true;
	if (!rt_json_is(doc, cond, TXT_JSON_OBJECT)) return true;
	const dd_string type = rt_json_text(doc, rt_json_member(doc, cond, dd_string_cstr("type")));
	if (cm_eq(type, dd_string_cstr("const")))
		return rt_json_bool(doc, rt_json_member(doc, cond, dd_string_cstr("value")), true);
	if (cm_eq(type, dd_string_cstr("equals")) || cm_eq(type, dd_string_cstr("notEquals")))
	{
		const dd_string lhs = expand(ctx, rt_json_text(doc, rt_json_member(doc, cond, dd_string_cstr("lhs"))), arena);
		const dd_string rhs = expand(ctx, rt_json_text(doc, rt_json_member(doc, cond, dd_string_cstr("rhs"))), arena);
		const bool eq = cm_eq(lhs, rhs);
		return cm_eq(type, dd_string_cstr("equals")) ? eq : !eq;
	}
	if (cm_eq(type, dd_string_cstr("inList")) || cm_eq(type, dd_string_cstr("notInList")))
	{
		const dd_string needle = expand(ctx, rt_json_text(doc, rt_json_member(doc, cond, dd_string_cstr("string"))),
		                                arena);
		const txt_json_node list = rt_json_member(doc, cond, dd_string_cstr("list"));
		bool found = false;
		for (size_t i = 0; i < json_count(doc, list); ++i)
			if (cm_eq(expand(ctx, rt_json_text(doc, txt_json_element(doc, list, i)), arena), needle)) found = true;
		return cm_eq(type, dd_string_cstr("inList")) ? found : !found;
	}
	if (cm_eq(type, dd_string_cstr("matches")) || cm_eq(type, dd_string_cstr("notMatches")))
	{
		const dd_string text = expand(ctx, rt_json_text(doc, rt_json_member(doc, cond, dd_string_cstr("string"))),
		                              arena);
		const dd_string pattern = expand(ctx, rt_json_text(doc, rt_json_member(doc, cond, dd_string_cstr("regex"))),
		                                 arena);
		const bool matched = pattern.len != 0 && cm_find(text, pattern, 0) != SIZE_MAX;
		return cm_eq(type, dd_string_cstr("matches")) ? matched : !matched;
	}
	const txt_json_node list = rt_json_member(doc, cond, dd_string_cstr("conditions"));
	if (cm_eq(type, dd_string_cstr("anyOf")))
	{
		for (size_t i = 0; i < json_count(doc, list); ++i)
			if (evaluate(doc, txt_json_element(doc, list, i), ctx, arena, depth + 1)) return true;
		return false;
	}
	if (cm_eq(type, dd_string_cstr("allOf")))
	{
		for (size_t i = 0; i < json_count(doc, list); ++i)
			if (!evaluate(doc, txt_json_element(doc, list, i), ctx, arena, depth + 1)) return false;
		return true;
	}
	if (cm_eq(type, dd_string_cstr("not")))
		return !evaluate(doc, rt_json_member(doc, cond, dd_string_cstr("condition")), ctx, arena, depth + 1);
	return true;
}

// Visual Studio's vendor metadata marks the presets that are for one host, when no explicit condition says so.
static bool vendor_allows(const txt_json* doc, txt_json_node preset, dd_string host)
{
	const txt_json_node vendor = rt_json_member(doc, preset, dd_string_cstr("vendor"));
	const txt_json_node vs = rt_json_member(doc, vendor,
	                                        dd_string_cstr("microsoft.com/VisualStudioSettings/CMake/1.0"));
	if (!rt_json_is(doc, vs, TXT_JSON_OBJECT)) return true;
	const txt_json_node hosts = rt_json_member(doc, vs, dd_string_cstr("hostOS"));
	if (json_count(doc, hosts) == 0) return true;
	for (size_t i = 0; i < json_count(doc, hosts); ++i)
	{
		const dd_string os = rt_json_text(doc, txt_json_element(doc, hosts, i));
		if (cm_eq_ic(os, host)) return true;
		if (cm_eq_ic(host, dd_string_cstr("Darwin")) &&
		    (cm_eq_ic(os, dd_string_cstr("macOS")) || cm_eq_ic(os, dd_string_cstr("OSX"))))
			return true;
	}
	return false;
}

// ---- Preset files --------------------------------------------------------------------------------------------------------------

// One preset as the files give it: its name, the folder of the file that gave it, and its object in that file's document.
typedef struct cm_raw
{
	dd_string name;
	dd_string file_dir;
	const txt_json* doc;
	txt_json_node node;
} cm_raw;

// Everything one read collects: the three kinds of raw preset in their order, the files visited, and the documents to free.
typedef struct cm_presets
{
	dd_arena* arena;
	cm_vec configure; // cm_raw
	cm_vec build;     // cm_raw
	cm_vec test;      // cm_raw
	cm_vec visited;   // dd_string, the files read, folded as core::iless compares them
	cm_vec docs;      // const txt_json*, freed when the read ends
} cm_presets;

static cm_raw* raw_find(const cm_vec* list, dd_string name)
{
	for (size_t i = 0; i < list->count; ++i)
		if (cm_eq(CM_AT(list, cm_raw, i).name, name)) return &CM_AT(list, cm_raw, i);
	return NULL;
}

// Adds a file's presets of one kind: a name keeps the place it first had, and takes the value of the file that gives it last.
static void collect(cm_presets* p, cm_vec* list, const txt_json* doc, txt_json_node root, const char* key,
                    dd_string file_dir)
{
	const txt_json_node arr = rt_json_member(doc, root, dd_string_cstr(key));
	for (size_t i = 0; i < json_count(doc, arr); ++i)
	{
		const txt_json_node item = txt_json_element(doc, arr, i);
		const dd_string name = rt_json_text(doc, rt_json_member(doc, item, dd_string_cstr("name")));
		if (name.len == 0) continue;
		const cm_raw entry = {name, file_dir, doc, item};
		cm_raw* found = raw_find(list, name);
		if (found != NULL) *found = entry;
		else CM_PUSH(p->arena, list, cm_raw, entry);
	}
}

static bool visited_has(const cm_vec* visited, dd_string file)
{
	for (size_t i = 0; i < visited->count; ++i)
		if (cm_eq_ic(CM_AT(visited, dd_string, i), file)) return true;
	return false;
}

// Reads a presets file (or its text, when given) and the files it includes first, so the local file can override them.
static void load_tree(cm_presets* p, dd_string file, dd_string inline_text, int32_t depth)
{
	if (depth > cm_include_depth_max) return;
	if (file.len > 0)
	{
		if (visited_has(&p->visited, file)) return;
		CM_PUSH(p->arena, &p->visited, dd_string, file);
	}
	const dd_string text = inline_text.len > 0 ? inline_text : rt_cmake_read_text(file, cm_file_max, p->arena);
	if (text.len == 0) return;

	const txt_json* doc = NULL;
	dd_error error = {0};
	if (rt_json_parse(text, p->arena, &doc, &error) != DD_OK) return;
	const txt_json_node root = txt_json_root(doc);
	if (!rt_json_is(doc, root, TXT_JSON_OBJECT) || !CM_PUSH(p->arena, &p->docs, const txt_json*, doc))
	{
		rt_json_free(doc);
		return;
	}

	const dd_string file_dir = file.len == 0 ? none() : copy_text(p->arena, rt_path_parent(file));
	const txt_json_node include = rt_json_member(doc, root, dd_string_cstr("include"));
	for (size_t i = 0; i < json_count(doc, include); ++i)
	{
		const dd_string rel = rt_json_text(doc, txt_json_element(doc, include, i));
		if (rel.len == 0) continue;
		load_tree(p, resolve_dir(file_dir, rel, p->arena), none(), depth + 1);
	}
	collect(p, &p->configure, doc, root, "configurePresets", file_dir);
	collect(p, &p->build, doc, root, "buildPresets", file_dir);
	collect(p, &p->test, doc, root, "testPresets", file_dir);
}

// The presets a chain of inheritance names, child first: the preset, then each of its parents in order, once each.
static bool gather_chain(dd_arena* arena, const cm_vec* raws, dd_string name, cm_vec* chain, cm_vec* seen)
{
	for (size_t i = 0; i < seen->count; ++i)
		if (cm_eq(CM_AT(seen, dd_string, i), name)) return true;
	const cm_raw* entry = raw_find(raws, name);
	if (entry == NULL) return true;
	if (!CM_PUSH(arena, seen, dd_string, name)) return false;
	const cm_raw* link = entry;
	if (!CM_PUSH(arena, chain, const cm_raw*, link)) return false;

	const txt_json_node inherits = rt_json_member(entry->doc, entry->node, dd_string_cstr("inherits"));
	if (rt_json_is(entry->doc, inherits, TXT_JSON_ARRAY))
	{
		for (size_t i = 0; i < json_count(entry->doc, inherits); ++i)
		{
			const dd_string parent = rt_json_text(entry->doc, txt_json_element(entry->doc, inherits, i));
			if (parent.len > 0 && !gather_chain(arena, raws, parent, chain, seen)) return false;
		}
	}
	else
	{
		const dd_string parent = rt_json_text(entry->doc, inherits);
		if (parent.len > 0 && !gather_chain(arena, raws, parent, chain, seen)) return false;
	}
	return true;
}

static const cm_raw* chain_at(const cm_vec* chain, size_t i)
{
	return CM_AT(chain, const cm_raw*, i);
}

// Whether a chain's conditions hold on this host: each explicit condition must, and without one the vendor metadata decides.
static bool chain_matches(const cm_vec* chain, const macro_ctx* ctx, dd_arena* arena, dd_string host)
{
	bool explicit_seen = false;
	for (size_t i = 0; i < chain->count; ++i)
	{
		const cm_raw* e = chain_at(chain, i);
		const txt_json_node cond = rt_json_member(e->doc, e->node, dd_string_cstr("condition"));
		if (cond == TXT_JSON_NONE || rt_json_is(e->doc, cond, TXT_JSON_NULL)) continue;
		explicit_seen = true;
		if (!evaluate(e->doc, cond, ctx, arena, 0)) return false;
	}
	if (explicit_seen) return true;
	for (size_t i = 0; i < chain->count; ++i)
	{
		const cm_raw* e = chain_at(chain, i);
		if (!vendor_allows(e->doc, e->node, host)) return false;
	}
	return true;
}

// The first text of key along the chain, unexpanded; empty for none.
static dd_string first_text(const cm_vec* chain, const char* key)
{
	for (size_t i = 0; i < chain->count; ++i)
	{
		const cm_raw* e = chain_at(chain, i);
		const dd_string text = rt_json_text(e->doc, rt_json_member(e->doc, e->node, dd_string_cstr(key)));
		if (text.len > 0) return text;
	}
	return none();
}

// A cacheVariables entry's text: a plain value, or the value of an object's "value" (cache_var_text).
static dd_string cache_var_text(const txt_json* doc, txt_json_node cache, dd_string key)
{
	if (!rt_json_is(doc, cache, TXT_JSON_OBJECT)) return none();
	const txt_json_node v = rt_json_member(doc, cache, key);
	if (v == TXT_JSON_NONE) return none();
	if (rt_json_is(doc, v, TXT_JSON_OBJECT)) return rt_json_text(doc, rt_json_member(doc, v, dd_string_cstr("value")));
	return rt_json_text(doc, v);
}

static dd_string first_cache_var(const cm_vec* chain, const char* key)
{
	for (size_t i = 0; i < chain->count; ++i)
	{
		const cm_raw* e = chain_at(chain, i);
		const dd_string text = cache_var_text(e->doc, rt_json_member(e->doc, e->node, dd_string_cstr("cacheVariables")),
		                                      dd_string_cstr(key));
		if (text.len > 0) return text;
	}
	return none();
}

static dd_string first_architecture(const cm_vec* chain)
{
	for (size_t i = 0; i < chain->count; ++i)
	{
		const cm_raw* e = chain_at(chain, i);
		const txt_json_node arch = rt_json_member(e->doc, e->node, dd_string_cstr("architecture"));
		if (rt_json_is(e->doc, arch, TXT_JSON_OBJECT))
		{
			const dd_string value = rt_json_text(e->doc, rt_json_member(e->doc, arch, dd_string_cstr("value")));
			if (value.len > 0) return value;
		}
		else
		{
			const dd_string text = rt_json_text(e->doc, arch);
			if (text.len > 0) return text;
		}
	}
	return none();
}

static bool is_multi_config(dd_string generator)
{
	return cm_has_ic(generator, dd_string_cstr("Visual Studio")) ||
	       cm_has_ic(generator, dd_string_cstr("Multi-Config")) || cm_has_ic(generator, dd_string_cstr("Xcode"));
}

static bool visible_has(const cm_vec* names, dd_string name)
{
	for (size_t i = 0; i < names->count; ++i)
		if (cm_eq(CM_AT(names, dd_string, i), name)) return true;
	return false;
}

// Turns the raw presets into the project (build_project_from_raw). Every string it keeps is copied into the scratch arena, so the
// documents can be freed when the read ends.
static dd_status build_project(cm_presets* p, dd_string root, dd_string host, bool has_presets, bool has_lists,
                               rt_cmake_project* out)
{
	dd_arena* arena = p->arena;
	out->valid = has_presets || has_lists;
	out->has_presets = has_presets;
	out->has_cmakelists = has_lists;
	out->name = copy_text(arena, rt_path_leaf(root));
	out->root = copy_text(arena, root);

	macro_ctx base = {0};
	base.source_dir = root;
	base.source_parent_dir = rt_path_parent(root);
	base.source_dir_name = rt_path_leaf(root);
	base.file_dir = root;
	base.host = host;

	cm_vec visible = {0};
	cm_vec configure = {0};
	cm_vec build = {0};
	cm_vec test = {0};

	for (size_t i = 0; i < p->configure.count; ++i)
	{
		const cm_raw* entry = &CM_AT(&p->configure, cm_raw, i);
		if (rt_json_bool(entry->doc, rt_json_member(entry->doc, entry->node, dd_string_cstr("hidden")), false))
			continue;
		cm_vec chain = {0};
		cm_vec seen = {0};
		if (!gather_chain(arena, &p->configure, entry->name, &chain, &seen)) return DD_NO_MEMORY;

		macro_ctx ctx = base;
		ctx.preset_name = entry->name;
		ctx.file_dir = entry->file_dir.len > 0 ? entry->file_dir : root;
		if (!chain_matches(&chain, &ctx, arena, host)) continue;

		rt_cmake_configure c = {0};
		c.name = copy_text(arena, entry->name);
		c.display_name = copy_text(arena, rt_json_text(entry->doc, rt_json_member(entry->doc, entry->node,
		                                                                          dd_string_cstr("displayName"))));
		c.description = copy_text(arena, rt_json_text(entry->doc, rt_json_member(entry->doc, entry->node,
		                                                                         dd_string_cstr("description"))));
		c.generator = expand(&ctx, first_text(&chain, "generator"), arena);
		dd_string raw_binary = first_text(&chain, "binaryDir");
		if (raw_binary.len == 0) raw_binary = dd_string_cstr("${sourceDir}/build/${presetName}");
		c.binary_dir = resolve_dir(root, expand(&ctx, raw_binary, arena), arena);
		c.architecture = expand(&ctx, first_architecture(&chain), arena);
		c.build_type = expand(&ctx, first_cache_var(&chain, "CMAKE_BUILD_TYPE"), arena);
		c.c_compiler = expand(&ctx, first_cache_var(&chain, "CMAKE_C_COMPILER"), arena);
		c.cxx_compiler = expand(&ctx, first_cache_var(&chain, "CMAKE_CXX_COMPILER"), arena);
		c.multi_config = is_multi_config(c.generator);
		if (!CM_PUSH(arena, &visible, dd_string, c.name)) return DD_NO_MEMORY;
		if (!CM_PUSH(arena, &configure, rt_cmake_configure, c)) return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < p->build.count; ++i)
	{
		const cm_raw* entry = &CM_AT(&p->build, cm_raw, i);
		if (rt_json_bool(entry->doc, rt_json_member(entry->doc, entry->node, dd_string_cstr("hidden")), false))
			continue;
		cm_vec chain = {0};
		cm_vec seen = {0};
		if (!gather_chain(arena, &p->build, entry->name, &chain, &seen)) return DD_NO_MEMORY;

		macro_ctx ctx = base;
		ctx.preset_name = entry->name;
		ctx.file_dir = entry->file_dir.len > 0 ? entry->file_dir : root;
		if (!chain_matches(&chain, &ctx, arena, host)) continue;

		rt_cmake_build b = {0};
		b.name = copy_text(arena, entry->name);
		b.display_name = copy_text(arena, rt_json_text(entry->doc, rt_json_member(entry->doc, entry->node,
		                                                                          dd_string_cstr("displayName"))));
		const dd_string configure_name = first_text(&chain, "configurePreset");
		b.configure_preset = copy_text(arena, configure_name);
		if (configure_name.len == 0 || !visible_has(&visible, configure_name)) continue;
		b.configuration = copy_text(arena, first_text(&chain, "configuration"));
		if (!CM_PUSH(arena, &build, rt_cmake_build, b)) return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < p->test.count; ++i)
	{
		const cm_raw* entry = &CM_AT(&p->test, cm_raw, i);
		if (rt_json_bool(entry->doc, rt_json_member(entry->doc, entry->node, dd_string_cstr("hidden")), false))
			continue;
		cm_vec chain = {0};
		cm_vec seen = {0};
		if (!gather_chain(arena, &p->test, entry->name, &chain, &seen)) return DD_NO_MEMORY;

		macro_ctx ctx = base;
		ctx.preset_name = entry->name;
		ctx.file_dir = entry->file_dir.len > 0 ? entry->file_dir : root;
		if (!chain_matches(&chain, &ctx, arena, host)) continue;

		rt_cmake_test t = {0};
		t.name = copy_text(arena, entry->name);
		t.display_name = copy_text(arena, rt_json_text(entry->doc, rt_json_member(entry->doc, entry->node,
		                                                                          dd_string_cstr("displayName"))));
		const dd_string configure_name = first_text(&chain, "configurePreset");
		t.configure_preset = copy_text(arena, configure_name);
		if (configure_name.len == 0 || !visible_has(&visible, configure_name)) continue;
		t.configuration = copy_text(arena, first_text(&chain, "configuration"));
		if (!CM_PUSH(arena, &test, rt_cmake_test, t)) return DD_NO_MEMORY;
	}

	// A bare CMakeLists.txt gets Debug and Release, built in build/debug and build/release.
	if (!has_presets && has_lists)
	{
		static const char* const names[] = {"debug", "release"};
		static const char* const labels[] = {"Debug", "Release"};
		for (size_t i = 0; i < 2; ++i)
		{
			const dd_string name = dd_string_cstr(names[i]);
			const dd_string label = dd_string_cstr(labels[i]);
			cm_sb folder = {arena, NULL, 0, 0};
			sb_text(&folder, dd_string_cstr("build/"));
			sb_text(&folder, name);

			rt_cmake_configure c = {0};
			c.name = name;
			c.display_name = label;
			c.build_type = label;
			c.binary_dir = resolve_dir(root, sb_done(&folder), arena);
			c.synthetic = true;
			if (!CM_PUSH(arena, &configure, rt_cmake_configure, c)) return DD_NO_MEMORY;

			rt_cmake_build b = {0};
			b.name = name;
			b.display_name = label;
			b.configure_preset = name;
			b.configuration = label;
			b.synthetic = true;
			if (!CM_PUSH(arena, &build, rt_cmake_build, b)) return DD_NO_MEMORY;

			rt_cmake_test t = {0};
			t.name = name;
			t.display_name = label;
			t.configure_preset = name;
			t.configuration = label;
			t.synthetic = true;
			if (!CM_PUSH(arena, &test, rt_cmake_test, t)) return DD_NO_MEMORY;
		}
	}

	out->configure = configure.count == 0 ? NULL : (const rt_cmake_configure*)configure.items;
	out->configure_count = configure.count;
	out->build = build.count == 0 ? NULL : (const rt_cmake_build*)build.items;
	out->build_count = build.count;
	out->test = test.count == 0 ? NULL : (const rt_cmake_test*)test.items;
	out->test_count = test.count;
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

static void free_docs(const cm_presets* p)
{
	for (size_t i = 0; i < p->docs.count; ++i) rt_json_free(CM_AT(&p->docs, const txt_json*, i));
}

static void presets_init(cm_presets* p, dd_arena* arena)
{
	memset(p, 0, sizeof *p);
	p->arena = arena;
}

dd_status rt_cmake_read(dd_string folder, dd_arena* scratch, rt_cmake_project* out)
{
	*out = (rt_cmake_project){0};
	if (folder.len == 0) return DD_OK;
	const dd_string presets_path = join(scratch, folder, dd_string_cstr("CMakePresets.json"));
	const dd_string user_path = join(scratch, folder, dd_string_cstr("CMakeUserPresets.json"));
	const dd_string lists_path = join(scratch, folder, dd_string_cstr("CMakeLists.txt"));
	const bool has_presets = rt_cmake_path_exists(presets_path) || rt_cmake_path_exists(user_path);
	const bool has_lists = rt_cmake_path_exists(lists_path);
	if (!has_presets && !has_lists) return DD_OK;

	cm_presets p;
	presets_init(&p, scratch);
	if (rt_cmake_path_exists(presets_path)) load_tree(&p, presets_path, none(), 0);
	if (rt_cmake_path_exists(user_path)) load_tree(&p, user_path, none(), 0);
	const dd_status status = build_project(&p, folder, rt_host_system_name(), has_presets, has_lists, out);
	free_docs(&p);
	return status;
}

dd_status rt_cmake_parse_presets(dd_string root, dd_string presets_json, dd_string user_presets_json, dd_string host,
                                 dd_arena* scratch, rt_cmake_project* out)
{
	*out = (rt_cmake_project){0};
	const bool has_presets = presets_json.len > 0 || user_presets_json.len > 0;
	cm_presets p;
	presets_init(&p, scratch);
	if (presets_json.len > 0) load_tree(&p, join(scratch, root, dd_string_cstr("CMakePresets.json")), presets_json, 0);
	if (user_presets_json.len > 0)
		load_tree(&p, join(scratch, root, dd_string_cstr("CMakeUserPresets.json")), user_presets_json, 0);
	const dd_status status = build_project(&p, root, host, has_presets, !has_presets, out);
	free_docs(&p);
	return status;
}

// ---- Choosing presets and targets ----------------------------------------------------------------------------------------------

static bool configure_is_debug(const rt_cmake_configure* c)
{
	if (cm_eq_ic(c->build_type, dd_string_cstr("Debug"))) return true;
	if (c->build_type.len > 0) return false;
	return cm_has_ic(c->name, dd_string_cstr("debug"));
}

// The architecture the preset builds for: its own, folded, or the host's when it names none.
static bool configure_on_host_arch(const rt_cmake_configure* c)
{
	return c->architecture.len == 0 || cm_eq_ic(c->architecture, host_arch());
}

const rt_cmake_configure* rt_cmake_default_configure(const rt_cmake_project* project)
{
	if (project->configure_count == 0) return NULL;
	for (size_t i = 0; i < project->configure_count; ++i)
	{
		const rt_cmake_configure* c = &project->configure[i];
		if (!c->multi_config && configure_is_debug(c) && configure_on_host_arch(c)) return c;
	}
	for (size_t i = 0; i < project->configure_count; ++i)
	{
		const rt_cmake_configure* c = &project->configure[i];
		if (!c->multi_config && configure_is_debug(c)) return c;
	}
	for (size_t i = 0; i < project->configure_count; ++i)
	{
		const rt_cmake_configure* c = &project->configure[i];
		if (configure_is_debug(c)) return c;
	}
	return &project->configure[0];
}

const rt_cmake_build* rt_cmake_build_for(const rt_cmake_project* project, dd_string configure_name)
{
	for (size_t i = 0; i < project->build_count; ++i)
		if (cm_eq(project->build[i].configure_preset, configure_name) && cm_eq(project->build[i].name, configure_name))
			return &project->build[i];
	for (size_t i = 0; i < project->build_count; ++i)
		if (cm_eq(project->build[i].configure_preset, configure_name)) return &project->build[i];
	return NULL;
}

const rt_cmake_test* rt_cmake_test_for(const rt_cmake_project* project, dd_string configure_name)
{
	for (size_t i = 0; i < project->test_count; ++i)
		if (cm_eq(project->test[i].configure_preset, configure_name)) return &project->test[i];
	return NULL;
}

// target_info::looks_like_test: a name that says test, smoke or bench.
bool rt_cmake_looks_like_test(dd_string name)
{
	return cm_has_ic(name, dd_string_cstr("test")) || cm_has_ic(name, dd_string_cstr("smoke")) ||
	       cm_has_ic(name, dd_string_cstr("bench"));
}

static bool target_is_runnable(const rt_cmake_target* t)
{
	return cm_eq(t->type, dd_string_cstr("EXECUTABLE")) && t->artifact_path.len > 0;
}

// The target a Run starts (default_run_target): a runnable one that is not a dependency's, else any runnable one. Among them, a
// non-test one named as the project, then the first non-test, then the first.
const rt_cmake_target* rt_cmake_default_run_target(const rt_cmake_target* targets, size_t count, dd_string project_name)
{
	bool any_own = false;
	for (size_t i = 0; i < count; ++i)
		if (target_is_runnable(&targets[i]) && !targets[i].from_dependency) any_own = true;
	const rt_cmake_target* first = NULL;
	for (size_t i = 0; i < count; ++i)
	{
		const rt_cmake_target* t = &targets[i];
		if (!target_is_runnable(t) || (any_own && t->from_dependency)) continue;
		if (first == NULL) first = t;
		if (!rt_cmake_looks_like_test(t->name) && cm_eq_ic(t->name, project_name)) return t;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const rt_cmake_target* t = &targets[i];
		if (!target_is_runnable(t) || (any_own && t->from_dependency)) continue;
		if (!rt_cmake_looks_like_test(t->name)) return t;
	}
	return first;
}

bool rt_cmake_is_project(dd_string folder)
{
	if (folder.len == 0) return false;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	const bool found = rt_cmake_path_exists(join(&scratch, folder, dd_string_cstr("CMakePresets.json"))) ||
	                   rt_cmake_path_exists(join(&scratch, folder, dd_string_cstr("CMakeUserPresets.json"))) ||
	                   rt_cmake_path_exists(join(&scratch, folder, dd_string_cstr("CMakeLists.txt")));
	dd_arena_free(&scratch);
	return found;
}

// ---- The File API, compile_commands.json and the include folders ----------------------------------------------------------------

// The targets CMake makes for itself, which the File API lists and no Run starts (is_cmake_internal_target).
static bool is_internal_target(dd_string name)
{
	static const char* const internal[] = {
		"ALL_BUILD",
		"ZERO_CHECK",
		"INSTALL",
		"PACKAGE",
		"RUN_TESTS",
		"Continuous",
		"ContinuousBuild",
		"ContinuousConfigure",
		"ContinuousCoverage",
		"ContinuousMemCheck",
		"ContinuousStart",
		"ContinuousSubmit",
		"ContinuousTest",
		"ContinuousUpdate",
		"Experimental",
		"ExperimentalBuild",
		"ExperimentalConfigure",
		"ExperimentalCoverage",
		"ExperimentalMemCheck",
		"ExperimentalStart",
		"ExperimentalSubmit",
		"ExperimentalTest",
		"ExperimentalUpdate",
		"Nightly",
		"NightlyBuild",
		"NightlyConfigure",
		"NightlyCoverage",
		"NightlyMemCheck",
		"NightlyMemoryCheck",
		"NightlyStart",
		"NightlySubmit",
		"NightlyTest",
		"NightlyUpdate",
	};
	for (size_t i = 0; i < sizeof internal / sizeof internal[0]; ++i)
		if (cm_eq(name, dd_string_cstr(internal[i]))) return true;
	return cm_ends(name, dd_string_cstr("-populate"));
}

// Stable by name, as the C++ read sorts its targets (case-insensitively).
static void sort_targets(rt_cmake_target* items, size_t count)
{
	for (size_t i = 1; i < count; ++i)
	{
		const rt_cmake_target t = items[i];
		size_t j = i;
		while (j > 0 && txt_icmp(items[j - 1].name, t.name) > 0)
		{
			items[j] = items[j - 1];
			--j;
		}
		items[j] = t;
	}
}

dd_status rt_cmake_read_targets(dd_string binary_dir, dd_string config, dd_arena* scratch, const rt_cmake_target** out,
                                size_t* count)
{
	*out = NULL;
	*count = 0;
	if (binary_dir.len == 0) return DD_OK;
	const dd_string reply = join(scratch,
	                             join(scratch,
	                                  join(scratch, join(scratch, binary_dir, dd_string_cstr(".cmake")),
	                                       dd_string_cstr("api")),
	                                  dd_string_cstr("v1")),
	                             dd_string_cstr("reply"));
	if (!rt_cmake_path_is_dir(reply)) return DD_OK;

	// The newest index-*.json names the codemodel: the greatest file name, as the File API spec has it.
	const dd_block* listing = NULL;
	dd_error error = {0};
	if (rt_listing(reply, NULL, &listing, &error) != DD_OK) return DD_OK;
	dd_string newest = none();
	size_t entries = 0;
	const sys_entry* records = sys_listing_entries(listing, &entries);
	for (size_t i = 0; i < entries; ++i)
	{
		if ((records[i].flags & SYS_STATE_DIRECTORY) != 0) continue;
		const dd_string name = sys_listing_name(listing, &records[i]);
		if (cm_starts(name, dd_string_cstr("index-")) && cm_ends(name, dd_string_cstr(".json")) &&
		    (newest.len == 0 || cm_compare(name, newest) > 0))
			newest = copy_text(scratch, name);
	}
	rt_block_free(listing);
	if (newest.len == 0) return DD_OK;

	dd_error parse_error = {0};
	const txt_json* index_doc = NULL;
	const dd_string index_text = rt_cmake_read_text(join(scratch, reply, newest), cm_file_max, scratch);
	if (index_text.len == 0 || rt_json_parse(index_text, scratch, &index_doc, &parse_error) != DD_OK) return DD_OK;
	const txt_json_node index_root = txt_json_root(index_doc);
	if (!rt_json_is(index_doc, index_root, TXT_JSON_OBJECT))
	{
		rt_json_free(index_doc);
		return DD_OK;
	}
	dd_string codemodel_file = none();
	const txt_json_node objects = rt_json_member(index_doc, index_root, dd_string_cstr("objects"));
	for (size_t i = 0; i < json_count(index_doc, objects); ++i)
	{
		const txt_json_node object = txt_json_element(index_doc, objects, i);
		if (cm_eq(rt_json_text(index_doc, rt_json_member(index_doc, object, dd_string_cstr("kind"))),
		          dd_string_cstr("codemodel")))
		{
			codemodel_file = copy_text(scratch, rt_json_text(index_doc, rt_json_member(index_doc, object,
			                                                                           dd_string_cstr("jsonFile"))));
			break;
		}
	}
	rt_json_free(index_doc);
	if (codemodel_file.len == 0) return DD_OK;

	const txt_json* cm_doc = NULL;
	const dd_string codemodel_text = rt_cmake_read_text(join(scratch, reply, codemodel_file), cm_file_max, scratch);
	if (codemodel_text.len == 0 || rt_json_parse(codemodel_text, scratch, &cm_doc, &parse_error) != DD_OK) return DD_OK;
	const txt_json_node cm_root = txt_json_root(cm_doc);
	if (!rt_json_is(cm_doc, cm_root, TXT_JSON_OBJECT))
	{
		rt_json_free(cm_doc);
		return DD_OK;
	}
	const txt_json_node configs = rt_json_member(cm_doc, cm_root, dd_string_cstr("configurations"));
	const size_t config_count = json_count(cm_doc, configs);
	if (config_count == 0)
	{
		rt_json_free(cm_doc);
		return DD_OK;
	}
	txt_json_node chosen = txt_json_element(cm_doc, configs, 0);
	if (config.len > 0)
	{
		for (size_t i = 0; i < config_count; ++i)
		{
			const txt_json_node candidate = txt_json_element(cm_doc, configs, i);
			if (cm_eq_ic(rt_json_text(cm_doc, rt_json_member(cm_doc, candidate, dd_string_cstr("name"))), config))
			{
				chosen = candidate;
				break;
			}
		}
	}
	const dd_string config_name = copy_text(scratch, rt_json_text(cm_doc, rt_json_member(cm_doc, chosen,
	                                                                                     dd_string_cstr("name"))));

	cm_vec targets = {0};
	const txt_json_node refs = rt_json_member(cm_doc, chosen, dd_string_cstr("targets"));
	for (size_t i = 0; i < json_count(cm_doc, refs); ++i)
	{
		const dd_string json_file = rt_json_text(cm_doc, rt_json_member(cm_doc, txt_json_element(cm_doc, refs, i),
		                                                                dd_string_cstr("jsonFile")));
		if (json_file.len == 0) continue;
		const txt_json* target_doc = NULL;
		const dd_string target_text = rt_cmake_read_text(join(scratch, reply, json_file), cm_file_max, scratch);
		if (target_text.len == 0 || rt_json_parse(target_text, scratch, &target_doc, &parse_error) != DD_OK) continue;
		const txt_json_node root = txt_json_root(target_doc);
		if (!rt_json_is(target_doc, root, TXT_JSON_OBJECT))
		{
			rt_json_free(target_doc);
			continue;
		}
		rt_cmake_target info = {0};
		info.name = copy_text(scratch,
		                      rt_json_text(target_doc, rt_json_member(target_doc, root, dd_string_cstr("name"))));
		info.type = copy_text(scratch,
		                      rt_json_text(target_doc, rt_json_member(target_doc, root, dd_string_cstr("type"))));
		info.config = config_name;
		if (info.name.len == 0 || is_internal_target(info.name))
		{
			rt_json_free(target_doc);
			continue;
		}
		const txt_json_node paths = rt_json_member(target_doc, root, dd_string_cstr("paths"));
		const dd_string build_path = rt_json_text(target_doc,
		                                          rt_json_member(target_doc, paths, dd_string_cstr("build")));
		const dd_string source_path = rt_json_text(target_doc,
		                                           rt_json_member(target_doc, paths, dd_string_cstr("source")));
		info.from_dependency = cm_starts(build_path, dd_string_cstr("_deps")) ||
		                       cm_find(build_path, dd_string_cstr("/_deps/"), 0) != SIZE_MAX ||
		                       cm_find(source_path, dd_string_cstr("_deps"), 0) != SIZE_MAX;
		const txt_json_node artifacts = rt_json_member(target_doc, root, dd_string_cstr("artifacts"));
		if (json_count(target_doc, artifacts) > 0)
		{
			const dd_string artifact = rt_json_text(target_doc,
			                                        rt_json_member(target_doc,
			                                                       txt_json_element(target_doc, artifacts, 0),
			                                                       dd_string_cstr("path")));
			if (artifact.len > 0) info.artifact_path = resolve_dir(binary_dir, artifact, scratch);
		}
		rt_json_free(target_doc);
		if (!CM_PUSH(scratch, &targets, rt_cmake_target, info))
		{
			rt_json_free(cm_doc);
			return DD_NO_MEMORY;
		}
	}
	rt_json_free(cm_doc);

	sort_targets((rt_cmake_target*)targets.items, targets.count);
	*out = targets.count == 0 ? NULL : (const rt_cmake_target*)targets.items;
	*count = targets.count;
	return scratch->failed ? DD_NO_MEMORY : DD_OK;
}

// One argument of a compile command, as a shell would split the command line: quotes group, and a backslash escapes a quote or
// a backslash inside double quotes.
static void split_arguments(dd_string text, dd_arena* arena, cm_vec* words)
{
	cm_sb word = {arena, NULL, 0, 0};
	bool in_word = false;
	uint8_t quote = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (quote != 0)
		{
			if (c == '\\' && quote == '"' && i + 1 < text.len && (text.p[i + 1] == '"' || text.p[i + 1] == '\\'))
				sb_char(&word, text.p[++i]);
			else if (c == quote) quote = 0;
			else sb_char(&word, c);
			continue;
		}
		if (c == '"' || c == '\'')
		{
			quote = c;
			in_word = true;
		}
		else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
		{
			if (in_word)
			{
				const dd_string done = copy_text(arena, sb_done(&word));
				CM_PUSH(arena, words, dd_string, done);
				word.len = 0;
				in_word = false;
			}
		}
		else
		{
			sb_char(&word, c);
			in_word = true;
		}
	}
	if (in_word)
	{
		const dd_string done = copy_text(arena, sb_done(&word));
		CM_PUSH(arena, words, dd_string, done);
	}
}

// Adds an include folder once, folding case as the C++ set does.
static void add_include(dd_string dir, dd_string raw, cm_vec* includes, dd_arena* arena)
{
	if (raw.len == 0) return;
	const dd_string resolved = resolve_dir(dir, raw, arena);
	if (resolved.len == 0) return;
	for (size_t i = 0; i < includes->count; ++i)
		if (cm_eq_ic(CM_AT(includes, dd_string, i), resolved)) return;
	CM_PUSH(arena, includes, dd_string, resolved);
}

dd_status rt_cmake_read_includes(dd_string binary_dir, dd_arena* scratch, const dd_string** out, size_t* count)
{
	*out = NULL;
	*count = 0;
	if (binary_dir.len == 0) return DD_OK;
	const dd_string path = join(scratch, binary_dir, dd_string_cstr("compile_commands.json"));
	if (!rt_cmake_path_exists(path)) return DD_OK;
	return rt_cmake_parse_includes(rt_cmake_read_text(path, cm_file_max, scratch), scratch, out, count);
}

dd_status rt_cmake_parse_includes(dd_string compile_commands_json, dd_arena* scratch, const dd_string** out,
                                  size_t* count)
{
	*out = NULL;
	*count = 0;
	dd_error error = {0};
	const txt_json* doc = NULL;
	if (rt_json_parse(compile_commands_json, scratch, &doc, &error) != DD_OK) return DD_OK;
	const txt_json_node root = txt_json_root(doc);
	if (!rt_json_is(doc, root, TXT_JSON_ARRAY))
	{
		rt_json_free(doc);
		return DD_OK;
	}
	cm_vec includes = {0};
	for (size_t i = 0; i < json_count(doc, root); ++i)
	{
		const txt_json_node entry = txt_json_element(doc, root, i);
		if (!rt_json_is(doc, entry, TXT_JSON_OBJECT)) continue;
		const dd_string dir = normalize_path(rt_json_text(doc, rt_json_member(doc, entry, dd_string_cstr("directory"))),
		                                     scratch);

		cm_vec tokens = {0};
		const txt_json_node arguments = rt_json_member(doc, entry, dd_string_cstr("arguments"));
		if (rt_json_is(doc, arguments, TXT_JSON_ARRAY))
		{
			for (size_t a = 0; a < json_count(doc, arguments); ++a)
			{
				const dd_string word = rt_json_text(doc, txt_json_element(doc, arguments, a));
				CM_PUSH(scratch, &tokens, dd_string, word);
			}
		}
		else
		{
			const dd_string command = rt_json_text(doc, rt_json_member(doc, entry, dd_string_cstr("command")));
			if (command.len > 0) split_arguments(command, scratch, &tokens);
		}

		for (size_t t = 0; t < tokens.count; ++t)
		{
			const dd_string tok = CM_AT(&tokens, dd_string, t);
			if ((cm_eq(tok, dd_string_cstr("-I")) || cm_eq(tok, dd_string_cstr("/I")) ||
			     cm_eq(tok, dd_string_cstr("-isystem")) || cm_eq(tok, dd_string_cstr("/external:I")) ||
			     cm_eq(tok, dd_string_cstr("-external:I"))) &&
			    t + 1 < tokens.count)
			{
				++t;
				add_include(dir, CM_AT(&tokens, dd_string, t), &includes, scratch);
			}
			else if ((cm_starts(tok, dd_string_cstr("-I")) || cm_starts(tok, dd_string_cstr("/I"))) && tok.len > 2)
				add_include(dir, ld_string_sub(tok, 2, tok.len - 2), &includes, scratch);
			else if (cm_starts(tok, dd_string_cstr("-isystem")) && tok.len > 8)
				add_include(dir, ld_string_sub(tok, 8, tok.len - 8), &includes, scratch);
			else if ((cm_starts(tok, dd_string_cstr("/external:I")) || cm_starts(tok, dd_string_cstr("-external:I"))) &&
			         tok.len > 11)
				add_include(dir, ld_string_sub(tok, 11, tok.len - 11), &includes, scratch);
		}
	}
	rt_json_free(doc);
	*out = includes.count == 0 ? NULL : (const dd_string*)includes.items;
	*count = includes.count;
	return scratch->failed ? DD_NO_MEMORY : DD_OK;
}

static bool is_blank(uint8_t c)
{
	return c == ' ' || c == '\t';
}

bool rt_cmake_include_directive(dd_string line, dd_string* name, bool* angled)
{
	*name = none();
	*angled = false;
	size_t i = 0;
	while (i < line.len && is_blank(line.p[i])) ++i;
	if (i >= line.len || line.p[i] != '#') return false;
	++i;
	while (i < line.len && is_blank(line.p[i])) ++i;
	if (!cm_starts(ld_string_sub(line, i, line.len - i), dd_string_cstr("include"))) return false;
	i += 7;
	while (i < line.len && is_blank(line.p[i])) ++i;
	if (line.len - i < 3) return false;
	const uint8_t open = line.p[i];
	if (open != '"' && open != '<') return false;
	const uint8_t close = open == '"' ? '"' : '>';
	const size_t end = cm_find_byte(line, close, i + 1);
	if (end == SIZE_MAX || end <= i + 1) return false;
	*name = ld_string_sub(line, i + 1, end - (i + 1));
	*angled = open == '<';
	return true;
}

// A folder's file named name, when it exists and is a file.
static dd_string try_under(dd_string dir, dd_string name, dd_arena* arena)
{
	if (dir.len == 0) return none();
	const dd_string candidate = resolve_dir(dir, name, arena);
	if (rt_cmake_path_exists(candidate) && !rt_cmake_path_is_dir(candidate)) return candidate;
	return none();
}

dd_status rt_cmake_resolve_include(dd_string from_file, dd_string name, bool angled, const dd_string* include_dirs,
                                   size_t include_count, dd_arena* arena, dd_string* path)
{
	*path = none();
	if (name.len == 0) return DD_OK;
	const dd_string local = from_file.len > 0 ? rt_path_parent(from_file) : none();
	if (!angled && from_file.len > 0)
	{
		*path = try_under(local, name, arena);
		if (path->len > 0) return arena->failed ? DD_NO_MEMORY : DD_OK;
	}
	for (size_t i = 0; i < include_count; ++i)
	{
		*path = try_under(include_dirs[i], name, arena);
		if (path->len > 0) return arena->failed ? DD_NO_MEMORY : DD_OK;
	}
	if (angled && from_file.len > 0)
	{
		*path = try_under(local, name, arena);
		if (path->len > 0) return arena->failed ? DD_NO_MEMORY : DD_OK;
	}
	*path = none();
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

// ---- Visual Studio and the tools ----------------------------------------------------------------------------------------------

dd_status rt_cmake_vswhere(dd_arena* arena, dd_string* path)
{
	*path = none();
	if (!host_is_windows()) return DD_OK;
	dd_string installer = read_env(dd_string_cstr("ProgramFiles(x86)"), arena);
	if (installer.len == 0) installer = dd_string_cstr("C:\\Program Files (x86)");
	cm_sb b = {arena, NULL, 0, 0};
	sb_text(&b, installer);
	sb_text(&b, dd_string_cstr("\\Microsoft Visual Studio\\Installer\\vswhere.exe"));
	const dd_string candidate = sb_done(&b);
	if (rt_cmake_path_exists(candidate)) *path = candidate;
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

// What vswhere printed: whether it printed anything, and the first line of its output.
typedef struct vs_capture
{
	dd_arena* arena;
	bool any;
	dd_string first;
} vs_capture;

static void vs_line(void* ctx, dd_string line)
{
	vs_capture* capture = ctx;
	if (!capture->any) capture->first = copy_text(capture->arena, line);
	capture->any = true;
}

// Runs vswhere through the run_process seam. True when it answered with output; a run that cannot start answers none.
static bool run_vswhere(dd_string program, const dd_string* args, size_t count, dd_arena* arena, vs_capture* capture)
{
	capture->arena = arena;
	capture->any = false;
	capture->first = none();
	rt_proc_request request;
	memset(&request, 0, sizeof request);
	request.program = program;
	request.args = ld_view_string_make(args, count);
	request.on_line = vs_line;
	request.ctx = capture;
	const rt_seams* seams = rt_seams_get();
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	int32_t code = -1;
	dd_error error = {0};
	const dd_status status = seams->run_process(seams->ctx, &request, &scratch, &code, &error);
	dd_arena_free(&scratch);
	return status == DD_OK && capture->any;
}

dd_status rt_cmake_find_vs(dd_arena* arena, dd_string* install)
{
	*install = none();
	if (!host_is_windows()) return DD_OK;
	dd_string vswhere = none();
	const dd_status status = rt_cmake_vswhere(arena, &vswhere);
	if (status != DD_OK || vswhere.len == 0) return status;

	const dd_string requirement = cm_eq(host_arch(), dd_string_cstr("arm64"))
	                                  ? dd_string_cstr("Microsoft.VisualStudio.Component.VC.Tools.ARM64")
	                                  : dd_string_cstr("Microsoft.VisualStudio.Component.VC.Tools.x86.x64");
	const dd_string first_args[] = {DD_STR("-latest"),         DD_STR("-products"), DD_STR("*"),
	                                DD_STR("-requires"),       requirement,         DD_STR("-property"),
	                                DD_STR("installationPath")};
	vs_capture capture;
	if (!run_vswhere(vswhere, first_args, 7, arena, &capture))
	{
		const dd_string second_args[] = {DD_STR("-latest"), DD_STR("-products"), DD_STR("*"), DD_STR("-property"),
		                                 DD_STR("installationPath")};
		(void)run_vswhere(vswhere, second_args, 5, arena, &capture);
	}

	// The first line, cut at a carriage return and trimmed of the blanks after the path.
	dd_string line = capture.first;
	size_t cut = 0;
	while (cut < line.len && line.p[cut] != '\r') ++cut;
	line = ld_string_sub(line, 0, cut);
	while (line.len > 0 && (line.p[line.len - 1] == ' ' || line.p[line.len - 1] == '\t')) --line.len;
	*install = line;
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

dd_status rt_cmake_find_tool(dd_string name, dd_arena* arena, dd_string* path)
{
	*path = none();
	if (name.len == 0) return DD_OK;
	uint8_t* storage = dd_arena_alloc_uninit(arena, RT_PATH_MAX, 1);
	if (storage == NULL) return DD_NO_MEMORY;
	dd_string found = none();
	if (sys_find_executable(name, arena, ld_slice_u8_make(storage, RT_PATH_MAX), &found) == DD_OK && found.len > 0)
	{
		*path = copy_text(arena, found);
		return DD_OK;
	}

	const bool windows = host_is_windows();
	dd_string file = name;
	if (windows && rt_path_extension(name).len == 0)
	{
		cm_sb b = {arena, NULL, 0, 0};
		sb_text(&b, name);
		sb_text(&b, dd_string_cstr(".exe"));
		file = sb_done(&b);
	}
	if (windows)
	{
		dd_string programs = read_env(dd_string_cstr("ProgramFiles"), arena);
		if (programs.len == 0) programs = dd_string_cstr("C:\\Program Files");
		static const char* const tools[] = {"CMake\\bin", "LLVM\\bin"};
		for (size_t i = 0; i < 2; ++i)
		{
			const dd_string candidate = join(arena, join(arena, programs, dd_string_cstr(tools[i])), file);
			if (rt_cmake_path_exists(candidate))
			{
				*path = candidate;
				return DD_OK;
			}
		}
		dd_string install = none();
		if (rt_cmake_find_vs(arena, &install) != DD_OK) return DD_NO_MEMORY;
		static const char* const bundled[] = {
			"Common7\\IDE\\CommonExtensions\\Microsoft\\CMake\\CMake\\bin",
			"Common7\\IDE\\CommonExtensions\\Microsoft\\CMake\\Ninja",
			"VC\\Tools\\Llvm\\x64\\bin",
			"Common7\\IDE",
		};
		for (size_t i = 0; install.len > 0 && i < sizeof bundled / sizeof bundled[0]; ++i)
		{
			const dd_string candidate = join(arena, join(arena, install, dd_string_cstr(bundled[i])), file);
			if (rt_cmake_path_exists(candidate))
			{
				*path = candidate;
				return arena->failed ? DD_NO_MEMORY : DD_OK;
			}
		}
		return arena->failed ? DD_NO_MEMORY : DD_OK;
	}

	static const char* const dirs[] = {"/opt/homebrew/bin", "/opt/homebrew/opt/llvm/bin", "/usr/local/bin",
	                                   "/Applications/CMake.app/Contents/bin", "/usr/bin"};
	for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; ++i)
	{
		const dd_string candidate = join(arena, dd_string_cstr(dirs[i]), file);
		if (rt_cmake_path_exists(candidate) && !rt_cmake_path_is_dir(candidate))
		{
			*path = candidate;
			return arena->failed ? DD_NO_MEMORY : DD_OK;
		}
	}
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

// Creates an empty file, or opens the one that is there (create_file's write).
static bool create_empty(dd_string path)
{
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_OPEN_OR_CREATE;
	mode.share = SYS_SHARE_ALL;
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_error se;
	memset(&se, 0, sizeof se);
	if (sys_file_open(path, mode, &file, &se) != DD_OK) return false;
	sys_file_close(&file);
	return true;
}

bool rt_cmake_ensure_file_api_query(dd_string binary_dir)
{
	if (binary_dir.len == 0) return false;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	static const char* const parts[] = {".cmake", "api", "v1", "query"};
	dd_string dir = binary_dir;
	bool ok = true;
	for (size_t i = 0; ok && i < sizeof parts / sizeof parts[0]; ++i)
	{
		dir = join(&scratch, dir, dd_string_cstr(parts[i]));
		if (rt_cmake_path_is_dir(dir)) continue;
		dd_error se;
		memset(&se, 0, sizeof se);
		ok = sys_dir_create(dir, &se) == DD_OK;
	}
	if (ok)
	{
		const dd_string query = join(&scratch, dir, dd_string_cstr("codemodel-v2"));
		if (!rt_cmake_path_exists(query)) ok = create_empty(query);
	}
	dd_arena_free(&scratch);
	return ok;
}

// ---- The packed CMake records of a projects block ---------------------------------------------------------------------------------

size_t rt_cmake_record_count(const dd_block* projects)
{
	size_t count = 0;
	if (projects == NULL) return 0;
	const rt_projects_block* header = (const rt_projects_block*)projects;
	(void)dd_block_array(projects, header->cmakes, sizeof(rt_cmake_record), _Alignof(rt_cmake_record), &count);
	return count;
}

const rt_cmake_record* rt_cmake_record_at(const dd_block* projects, size_t index)
{
	if (projects == NULL) return NULL;
	const rt_projects_block* header = (const rt_projects_block*)projects;
	size_t count = 0;
	const rt_cmake_record* records = dd_block_array(projects, header->cmakes, sizeof(rt_cmake_record),
	                                                _Alignof(rt_cmake_record), &count);
	return index < count ? &records[index] : NULL;
}

const rt_cmake_target_record* rt_cmake_record_targets(const dd_block* projects, const rt_cmake_record* record,
                                                      size_t* count)
{
	*count = 0;
	if (projects == NULL || record == NULL) return NULL;
	return dd_block_array(projects, record->targets, sizeof(rt_cmake_target_record), _Alignof(rt_cmake_target_record),
	                      count);
}

dd_ref rt_cmake_record_include(const dd_block* projects, const rt_cmake_record* record, size_t index)
{
	const dd_ref none_ref = {0, 0};
	if (projects == NULL || record == NULL) return none_ref;
	size_t count = 0;
	const dd_ref* refs = dd_block_array(projects, record->includes, sizeof(dd_ref), _Alignof(dd_ref), &count);
	return index < count ? refs[index] : none_ref;
}
