// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. deps.cpp: the dependencies a manifest declares, the ones a change adds, the registry answers through the fetch
// seam, and the verdict cache. Nothing here runs a program or writes a file, and nothing is requested while the online gate is
// off.

#include "rt_deps.h"

#include "rt_app.h"
#include "rt_cmake.h"
#include "rt_job.h"
#include "rt_seams.h"
#include "rt_settings.h"

#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/wildcard.h"

#include <string.h>

// C++'s npos: the position of a text that is not found.
#define DEPS_NPOS SIZE_MAX

// The magic of the packed blocks RT_JOB_DEPENDENCIES reads and delivers.
#define DEPS_REQUEST_MAGIC 0x51524452u // "RDRQ"
#define DEPS_RESULT_MAGIC 0x52445652u  // "RDVR"

// ---- Packed blocks ---------------------------------------------------------------------------------------------------------

// The checks a job reads: one record per dependency a registry is asked about, in request order.
typedef struct deps_request_block
{
	dd_block block;
	uint32_t count;
	uint32_t zero;
	dd_span records;
} deps_request_block;

typedef struct deps_request_record
{
	dd_ref name;
	uint32_t ecosystem;
	uint32_t zero;
} deps_request_record;

// The answers a job delivers: one record per request, in the same order.
typedef struct deps_result_block
{
	dd_block block;
	uint32_t count;
	uint32_t zero;
	dd_span records;
} deps_result_block;

typedef struct deps_result_record
{
	dd_ref error;
	int64_t downloads;
	uint32_t created_day;
	uint8_t checked;
	uint8_t exists;
} deps_result_record;

typedef struct deps_request_item
{
	rt_deps_ecosystem ecosystem;
	dd_string name;
} deps_request_item;

typedef struct deps_request_draft
{
	const deps_request_item* items;
	size_t count;
} deps_request_draft;

typedef struct deps_answer
{
	rt_deps_ecosystem ecosystem;
	dd_string name;
	rt_dep_verdict verdict;
} deps_answer;

typedef struct deps_result_draft
{
	const deps_answer* answers;
	size_t count;
} deps_result_draft;

// ---- Text ------------------------------------------------------------------------------------------------------------------

static dd_string none(void)
{
	return (dd_string){0};
}

// The bytes of s from `from`, at most len of them; empty past the end.
static dd_string slice(dd_string s, size_t from, size_t len)
{
	if (from >= s.len) return none();
	if (len > s.len - from) len = s.len - from;
	return ld_string_make(s.p + from, len);
}

static bool is_blank(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

static bool is_alnum(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool is_cmake_word(uint8_t c)
{
	return is_alnum(c) || c == '_';
}

static uint8_t ascii_lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

// C++'s trim: blanks and newlines off both ends.
static dd_string trim(dd_string s)
{
	size_t begin = 0;
	size_t end = s.len;
	while (begin < end && (is_blank(s.p[begin]) || s.p[begin] == '\n')) ++begin;
	while (end > begin && (is_blank(s.p[end - 1]) || s.p[end - 1] == '\n')) --end;
	return slice(s, begin, end - begin);
}

static bool starts_with(dd_string s, dd_string prefix)
{
	return s.len >= prefix.len && (prefix.len == 0 || memcmp(s.p, prefix.p, prefix.len) == 0);
}

// Case folded as core::icmp folds it.
static bool iequals(dd_string a, dd_string b)
{
	return txt_icmp(a, b) == 0;
}

static bool istarts_with(dd_string s, dd_string prefix)
{
	return s.len >= prefix.len && iequals(slice(s, 0, prefix.len), prefix);
}

static bool iends_with(dd_string s, dd_string suffix)
{
	return s.len >= suffix.len && iequals(slice(s, s.len - suffix.len, suffix.len), suffix);
}

// The offset of the first c at or after from, or DEPS_NPOS.
static size_t find_byte(dd_string s, uint8_t c, size_t from)
{
	for (size_t i = from; i < s.len; ++i)
		if (s.p[i] == c) return i;
	return DEPS_NPOS;
}

static size_t rfind_byte(dd_string s, uint8_t c)
{
	for (size_t i = s.len; i > 0; --i)
		if (s.p[i - 1] == c) return i - 1;
	return DEPS_NPOS;
}

// The offset of the first sub at or after from (C++'s find), or DEPS_NPOS.
static size_t find_text(dd_string s, dd_string sub, size_t from)
{
	if (from > s.len) return DEPS_NPOS;
	if (sub.len == 0) return from;
	for (size_t i = from; i + sub.len <= s.len; ++i)
		if (s.p[i] == sub.p[0] && memcmp(s.p + i, sub.p, sub.len) == 0) return i;
	return DEPS_NPOS;
}

// The offset of the first sub at or after from, folded as core::ifind folds (C++'s ifind), or DEPS_NPOS.
static size_t ifind_at(dd_string s, dd_string sub, size_t from)
{
	size_t at = 0;
	if (from >= s.len || sub.len == 0 || !txt_ifind(slice(s, from, DEPS_NPOS), sub, &at)) return DEPS_NPOS;
	return from + at;
}

// The newlines of s from `from` up to `to`.
static int32_t newlines_in(dd_string s, size_t from, size_t to)
{
	int32_t lines = 0;
	for (size_t i = from; i < to && i < s.len; ++i)
		if (s.p[i] == '\n') ++lines;
	return lines;
}

// The line of the byte at offset: the newlines before it.
static int32_t line_at(dd_string s, size_t offset)
{
	return newlines_in(s, 0, offset);
}

static dd_string strip_bom(dd_string s)
{
	static const uint8_t bom[3] = {0xEF, 0xBB, 0xBF};
	return starts_with(s, ld_string_make(bom, sizeof bom)) ? slice(s, sizeof bom, DEPS_NPOS) : s;
}

// A copy of s in arena; empty for empty text.
static dd_string copy_text(dd_arena* arena, dd_string s)
{
	if (s.len == 0) return none();
	return dd_arena_string(arena, s);
}

// The parts, one after another, in arena; empty where the arena refuses them.
static dd_string concat(dd_arena* arena, const dd_string* parts, size_t count)
{
	size_t total = 0;
	for (size_t i = 0; i < count; ++i) total += parts[i].len;
	uint8_t* out = dd_arena_alloc_uninit(arena, total == 0 ? 1 : total, 1);
	if (out == NULL) return none();
	size_t at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (parts[i].len != 0) memcpy(out + at, parts[i].p, parts[i].len);
		at += parts[i].len;
	}
	return ld_string_make(out, total);
}

// A decimal number, in arena.
static dd_string int_text(dd_arena* arena, int32_t value)
{
	uint8_t digits[16];
	size_t n = 0;
	uint32_t magnitude = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;
	do
	{
		digits[sizeof digits - 1 - n] = (uint8_t)('0' + magnitude % 10);
		magnitude /= 10;
		++n;
	} while (magnitude != 0);
	if (value < 0)
	{
		digits[sizeof digits - 1 - n] = '-';
		++n;
	}
	return copy_text(arena, ld_string_make(digits + sizeof digits - n, n));
}

// The text folded to ASCII lower case, in arena. Registry names are ASCII, so this is core::to_lower on them.
static dd_string ascii_lower_text(dd_arena* arena, dd_string s)
{
	uint8_t* out = dd_arena_alloc_uninit(arena, s.len == 0 ? 1 : s.len, 1);
	if (out == NULL) return none();
	for (size_t i = 0; i < s.len; ++i) out[i] = ascii_lower(s.p[i]);
	return ld_string_make(out, s.len);
}

// ---- Gathered dependencies -------------------------------------------------------------------------------------------------

// The dependencies a read gathers, in arena. Names and versions are copies, so the read's text need not outlive the list.
typedef struct dep_list
{
	dd_arena* arena;
	rt_dependency* items;
	size_t count;
	size_t cap;
	bool failed;
} dep_list;

static void dep_add(dep_list* out, rt_deps_ecosystem ecosystem, dd_string name, dd_string version, int32_t line)
{
	if (out->failed) return;
	if (out->count == out->cap)
	{
		const size_t cap = out->cap == 0 ? 16 : out->cap * 2;
		rt_dependency* grown = dd_arena_grow(out->arena, out->items, out->cap * sizeof *out->items,
		                                     cap * sizeof *out->items, _Alignof(rt_dependency));
		if (grown == NULL)
		{
			out->failed = true;
			return;
		}
		out->items = grown;
		out->cap = cap;
	}
	rt_dependency* d = &out->items[out->count++];
	d->ecosystem = ecosystem;
	d->name = copy_text(out->arena, name);
	d->version = copy_text(out->arena, version);
	d->line = line;
}

// A dependency a reader gathers over the lines that declare it: a table and dotted keys spread one over several.
typedef struct pending_dep
{
	dd_string key; // its name in this manifest
	dd_string name;
	dd_string version;
	int32_t line;
	bool local;
} pending_dep;

typedef struct pending_list
{
	dd_arena* arena;
	pending_dep* items;
	size_t count;
	size_t cap;
	bool failed;
} pending_list;

// The index of key's entry, made at line when it is new; DEPS_NPOS when the arena refuses it.
static size_t pending_for(pending_list* list, dd_string key, int32_t line)
{
	for (size_t i = 0; i < list->count; ++i)
		if (dd_string_eq(list->items[i].key, key)) return i;
	if (list->count == list->cap)
	{
		const size_t cap = list->cap == 0 ? 8 : list->cap * 2;
		pending_dep* grown = dd_arena_grow(list->arena, list->items, list->cap * sizeof *list->items,
		                                   cap * sizeof *list->items, _Alignof(pending_dep));
		if (grown == NULL)
		{
			list->failed = true;
			return DEPS_NPOS;
		}
		list->items = grown;
		list->cap = cap;
	}
	pending_dep* p = &list->items[list->count];
	memset(p, 0, sizeof *p);
	p->key = key;
	p->name = key;
	p->line = line;
	return list->count++;
}

static void flush_pending(pending_list* list, rt_deps_ecosystem ecosystem, dep_list* out)
{
	for (size_t i = 0; i < list->count; ++i)
		if (!list->items[i].local)
			dep_add(out, ecosystem, list->items[i].name, list->items[i].version, list->items[i].line);
	list->count = 0;
}

// ---- Manifests -------------------------------------------------------------------------------------------------------------

typedef enum manifest_kind
{
	MANIFEST_NONE,
	MANIFEST_CARGO,
	MANIFEST_PACKAGE_JSON,
	MANIFEST_MSBUILD,
	MANIFEST_PACKAGES_CONFIG,
	MANIFEST_REQUIREMENTS,
	MANIFEST_PYPROJECT,
	MANIFEST_VCPKG,
	MANIFEST_CMAKE,
	MANIFEST_DD,
} manifest_kind;

static manifest_kind manifest_of(dd_string path)
{
	size_t slash = DEPS_NPOS;
	for (size_t i = 0; i < path.len; ++i)
		if (path.p[i] == '/' || path.p[i] == '\\') slash = i;
	const dd_string name = slash == DEPS_NPOS ? path : slice(path, slash + 1, DEPS_NPOS);
	if (iequals(name, dd_string_cstr("Cargo.toml"))) return MANIFEST_CARGO;
	if (iequals(name, dd_string_cstr("package.json"))) return MANIFEST_PACKAGE_JSON;
	if (iends_with(name, dd_string_cstr(".csproj")) || iends_with(name, dd_string_cstr(".fsproj")) ||
	    iequals(name, dd_string_cstr("Directory.Packages.props")))
		return MANIFEST_MSBUILD;
	if (iequals(name, dd_string_cstr("packages.config"))) return MANIFEST_PACKAGES_CONFIG;
	if (istarts_with(name, dd_string_cstr("requirements")) && iends_with(name, dd_string_cstr(".txt")))
		return MANIFEST_REQUIREMENTS;
	if (iequals(name, dd_string_cstr("pyproject.toml"))) return MANIFEST_PYPROJECT;
	if (iequals(name, dd_string_cstr("vcpkg.json"))) return MANIFEST_VCPKG;
	if (iequals(name, dd_string_cstr("CMakeLists.txt")) || iends_with(name, dd_string_cstr(".cmake")))
		return MANIFEST_CMAKE;
	if (iequals(name, dd_string_cstr("dd-dependencies.json"))) return MANIFEST_DD;
	return MANIFEST_NONE;
}

// ---- TOML ------------------------------------------------------------------------------------------------------------------

static bool is_triple_quote(dd_string text, size_t pos)
{
	return pos + 2 < text.len && text.p[pos + 1] == text.p[pos] && text.p[pos + 2] == text.p[pos];
}

// One past the string that opens at pos; an unterminated one-line string ends with its line.
static size_t skip_string(dd_string text, size_t pos)
{
	const uint8_t quote = text.p[pos];
	if (is_triple_quote(text, pos))
	{
		const size_t close = find_text(text, slice(text, pos, 3), pos + 3);
		return close == DEPS_NPOS ? text.len : close + 3;
	}
	for (++pos; pos < text.len; ++pos)
	{
		const uint8_t c = text.p[pos];
		if (c == '\\' && quote == '"') ++pos;
		else if (c == quote) return pos + 1;
		else if (c == '\n') return pos;
	}
	return text.len;
}

// One past the bracket or brace that closes the one at pos, over strings, comments and lines.
static size_t skip_brackets(dd_string text, size_t pos)
{
	int32_t depth = 0;
	while (pos < text.len)
	{
		const uint8_t c = text.p[pos];
		if (c == '"' || c == '\'')
		{
			pos = skip_string(text, pos);
			continue;
		}
		if (c == '#')
		{
			pos = find_byte(text, '\n', pos);
			if (pos == DEPS_NPOS) return text.len;
			continue;
		}
		if (c == '[' || c == '{') ++depth;
		else if ((c == ']' || c == '}') && --depth == 0) return pos + 1;
		++pos;
	}
	return text.len;
}

static size_t find_outside_quotes(dd_string text, size_t pos, size_t end, uint8_t wanted)
{
	while (pos < end)
	{
		const uint8_t c = text.p[pos];
		if (c == wanted) return pos;
		pos = c == '"' || c == '\'' ? skip_string(text, pos) : pos + 1;
	}
	return DEPS_NPOS;
}

static dd_string unquote_key(dd_string key)
{
	key = trim(key);
	if (key.len >= 2 && (key.p[0] == '"' || key.p[0] == '\'') && key.p[key.len - 1] == key.p[0])
		key = slice(key, 1, key.len - 2);
	return key;
}

size_t rt_deps_toml_parts(dd_string dotted, dd_string* parts, size_t capacity)
{
	size_t count = 0;
	size_t pos = 0;
	for (;;)
	{
		const size_t dot = find_outside_quotes(dotted, pos, dotted.len, '.');
		const dd_string part = unquote_key(slice(dotted, pos, (dot == DEPS_NPOS ? dotted.len : dot) - pos));
		if (count < capacity) parts[count] = part;
		++count;
		if (dot == DEPS_NPOS) return count;
		pos = dot + 1;
	}
}

dd_string rt_deps_toml_string(dd_string value)
{
	if (value.len == 0 || (value.p[0] != '"' && value.p[0] != '\'')) return none();
	if (is_triple_quote(value, 0))
	{
		const size_t close = find_text(value, slice(value, 0, 3), 3);
		dd_string body = slice(value, 3, close == DEPS_NPOS ? DEPS_NPOS : close - 3);
		// A newline straight after the opening quotes is not part of the string
		if (starts_with(body, dd_string_cstr("\r\n"))) body = slice(body, 2, DEPS_NPOS);
		else if (body.len != 0 && body.p[0] == '\n') body = slice(body, 1, DEPS_NPOS);
		return body;
	}
	const size_t end = skip_string(value, 0);
	if (end < 2 || value.p[end - 1] != value.p[0]) return none();
	return slice(value, 1, end - 2);
}

dd_string rt_deps_toml_inline_value(dd_string table, dd_string key)
{
	if (table.len == 0 || table.p[0] != '{') return none();
	const size_t end = skip_brackets(table, 0) - 1;
	size_t pos = 1;
	while (pos < end)
	{
		while (pos < end && (is_blank(table.p[pos]) || table.p[pos] == '\n' || table.p[pos] == ',')) ++pos;
		const size_t equals = find_outside_quotes(table, pos, end, '=');
		if (equals == DEPS_NPOS) return none();
		const dd_string name = unquote_key(slice(table, pos, equals - pos));
		size_t value = equals + 1;
		while (value < end && is_blank(table.p[value])) ++value;
		size_t value_end = value;
		if (value < end && (table.p[value] == '"' || table.p[value] == '\'')) value_end = skip_string(table, value);
		else if (value < end && (table.p[value] == '[' || table.p[value] == '{'))
			value_end = skip_brackets(table, value);
		else
			while (value_end < end && table.p[value_end] != ',') ++value_end;
		if (dd_string_eq(name, key)) return trim(slice(table, value, value_end - value));
		pos = value_end;
	}
	return none();
}

void rt_deps_toml_strings(dd_string array, rt_toml_string_fn each, void* ctx)
{
	if (array.len == 0 || array.p[0] != '[') return;
	int32_t depth = 0;
	size_t pos = 0;
	while (pos < array.len)
	{
		const uint8_t c = array.p[pos];
		if (c == '"' || c == '\'')
		{
			const size_t end = skip_string(array, pos);
			if (depth == 1) each(ctx, rt_deps_toml_string(slice(array, pos, end - pos)), pos);
			pos = end;
			continue;
		}
		if (c == '#')
		{
			pos = find_byte(array, '\n', pos);
			if (pos == DEPS_NPOS) return;
			continue;
		}
		if (c == '[' || c == '{') ++depth;
		else if ((c == ']' || c == '}') && --depth == 0) return;
		++pos;
	}
}

// Moves the scan on to next, counting the lines it passes.
static void toml_move(dd_string text, size_t* pos, int32_t* line, size_t next)
{
	*line += newlines_in(text, *pos, next);
	*pos = next;
}

void rt_deps_read_toml(dd_string text, rt_toml_each_fn each, void* ctx)
{
	dd_string table = none();
	bool array_table = false;
	int32_t line = 0;
	size_t pos = 0;
	while (pos < text.len)
	{
		const size_t newline = find_byte(text, '\n', pos);
		const size_t eol = newline == DEPS_NPOS ? text.len : newline;
		const size_t next_line = newline == DEPS_NPOS ? text.len : newline + 1;
		size_t start = pos;
		while (start < eol && is_blank(text.p[start])) ++start;
		if (start == eol || text.p[start] == '#')
		{
			toml_move(text, &pos, &line, next_line);
			continue;
		}
		if (text.p[start] == '[')
		{
			array_table = start + 1 < eol && text.p[start + 1] == '[';
			const size_t open = start + (array_table ? 2 : 1);
			const size_t close = find_outside_quotes(text, open, eol, ']');
			table = trim(slice(text, open, (close == DEPS_NPOS ? eol : close) - open));
			const rt_toml_entry header = {table, none(), none(), line, array_table};
			each(ctx, &header);
			toml_move(text, &pos, &line, next_line);
			continue;
		}
		const size_t equals = find_outside_quotes(text, start, eol, '=');
		if (equals == DEPS_NPOS)
		{
			toml_move(text, &pos, &line, next_line);
			continue;
		}
		size_t value = equals + 1;
		while (value < eol && is_blank(text.p[value])) ++value;
		size_t end = eol;
		if (value < eol && (text.p[value] == '[' || text.p[value] == '{'))
		{
			end = skip_brackets(text, value);
		}
		else if (value < eol && (text.p[value] == '"' || text.p[value] == '\'') && is_triple_quote(text, value))
		{
			end = skip_string(text, value);
		}
		else
		{
			const size_t hash = find_outside_quotes(text, value, eol, '#');
			end = hash == DEPS_NPOS ? eol : hash;
			while (end > value && is_blank(text.p[end - 1])) --end;
		}
		const rt_toml_entry entry = {table, trim(slice(text, start, equals - start)), slice(text, value, end - value),
		                             line, array_table};
		each(ctx, &entry);
		if (end <= eol)
		{
			toml_move(text, &pos, &line, next_line);
		}
		else
		{
			const size_t after = find_byte(text, '\n', end);
			toml_move(text, &pos, &line, after == DEPS_NPOS ? text.len : after + 1);
		}
	}
}

// A path or a URL is not the registry's; a package key renames what the registry holds.
static void apply_detail(pending_dep* p, dd_string key, dd_string value)
{
	if (value.len == 0) return;
	if (dd_string_eq(key, dd_string_cstr("version")))
	{
		p->version = rt_deps_toml_string(value);
	}
	else if (dd_string_eq(key, dd_string_cstr("path")) || dd_string_eq(key, dd_string_cstr("url")))
	{
		p->local = true;
	}
	else if (dd_string_eq(key, dd_string_cstr("package")))
	{
		const dd_string renamed = rt_deps_toml_string(value);
		if (renamed.len != 0) p->name = renamed;
	}
}

static void apply_value(pending_dep* p, dd_string value)
{
	if (value.len != 0 && value.p[0] == '{')
	{
		static const char* const details[] = {"version", "path", "url", "package"};
		for (size_t d = 0; d < sizeof details / sizeof details[0]; ++d)
			apply_detail(p, dd_string_cstr(details[d]), rt_deps_toml_inline_value(value, dd_string_cstr(details[d])));
	}
	else
	{
		p->version = rt_deps_toml_string(value);
	}
}

// ---- Cargo -----------------------------------------------------------------------------------------------------------------

static bool is_cargo_dependency_table(dd_string name)
{
	return dd_string_eq(name, dd_string_cstr("dependencies")) ||
	       dd_string_eq(name, dd_string_cstr("dev-dependencies")) ||
	       dd_string_eq(name, dd_string_cstr("build-dependencies")) ||
	       dd_string_eq(name, dd_string_cstr("dev_dependencies")) ||
	       dd_string_eq(name, dd_string_cstr("build_dependencies"));
}

// Whether a table holds Cargo dependencies, under [workspace] or [target.'cfg(...)'] too, and the one dependency it is the
// table of, as in [dependencies.serde], or none for a table of many.
static bool cargo_table(dd_string table, dd_string* own)
{
	dd_string parts[8];
	const size_t count = rt_deps_toml_parts(table, parts, 8);
	size_t i = 0;
	if (count > 0 && dd_string_eq(parts[0], dd_string_cstr("workspace"))) i = 1;
	else if (count >= 2 && dd_string_eq(parts[0], dd_string_cstr("target"))) i = 2;
	if (i >= count || !is_cargo_dependency_table(parts[i])) return false;
	if (count > i + 2) return false;
	*own = count == i + 2 ? parts[i + 1] : none();
	return true;
}

typedef struct cargo_reader
{
	pending_list pending;
	dep_list* out;
	dd_string own; // the one dependency the table is of, or none
	bool in_table;
} cargo_reader;

static void cargo_entry(void* ctx, const rt_toml_entry* e)
{
	cargo_reader* r = ctx;
	if (e->key.len == 0)
	{
		flush_pending(&r->pending, RT_DEPS_CRATES, r->out);
		r->in_table = !e->array_table && cargo_table(e->table, &r->own);
		if (r->in_table && r->own.len != 0) (void)pending_for(&r->pending, r->own, e->line);
		return;
	}
	if (!r->in_table) return;
	dd_string parts[8];
	const size_t count = rt_deps_toml_parts(e->key, parts, 8);
	if (r->own.len != 0)
	{
		if (count == 1 && r->pending.count != 0) apply_detail(&r->pending.items[0], parts[0], e->value);
		return;
	}
	const size_t at = pending_for(&r->pending, parts[0], e->line);
	if (at == DEPS_NPOS) return;
	if (count == 1) apply_value(&r->pending.items[at], e->value);
	else if (count == 2) apply_detail(&r->pending.items[at], parts[1], e->value);
}

static void read_cargo(dd_string text, dep_list* out)
{
	cargo_reader r;
	memset(&r, 0, sizeof r);
	r.pending.arena = out->arena;
	r.out = out;
	rt_deps_read_toml(text, cargo_entry, &r);
	flush_pending(&r.pending, RT_DEPS_CRATES, out);
	out->failed = out->failed || r.pending.failed;
}

// ---- JSON ------------------------------------------------------------------------------------------------------------------

// The document of text, when its root is an object: to free with rt_json_free. Null otherwise.
static const txt_json* parse_object(dd_string text)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	const txt_json* doc = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = rt_json_parse(text, &scratch, &doc, &error);
	dd_arena_free(&scratch);
	if (status != DD_OK) return NULL;
	if (!rt_json_is(doc, txt_json_root(doc), TXT_JSON_OBJECT))
	{
		rt_json_free(doc);
		return NULL;
	}
	return doc;
}

// Where "text" is written as a JSON string at or after from, followed by ':' when it is a key; DEPS_NPOS where it is not
// written plainly. A dependency's line is found this way, as the JSON reader keeps no positions.
static size_t find_json_string(dd_string document, dd_string text, size_t from, bool key)
{
	if (text.len == 0) return DEPS_NPOS;
	while ((from = find_text(document, text, from)) != DEPS_NPOS)
	{
		const size_t after = from + text.len;
		if (from > 0 && document.p[from - 1] == '"' && after < document.len && document.p[after] == '"')
		{
			if (!key) return from - 1;
			size_t colon = after + 1;
			while (colon < document.len && (is_blank(document.p[colon]) || document.p[colon] == '\n')) ++colon;
			if (colon < document.len && document.p[colon] == ':') return from - 1;
		}
		from = after;
	}
	return DEPS_NPOS;
}

// Finds each member of a JSON object in turn, so a name another section also lists is found in its own.
typedef struct json_lines
{
	dd_string text;
	size_t cursor;
	int32_t fallback;
} json_lines;

static void json_lines_init(json_lines* lines, dd_string document, dd_string section)
{
	lines->text = document;
	lines->cursor = find_json_string(document, section, 0, true);
	lines->fallback = lines->cursor == DEPS_NPOS ? -1 : line_at(document, lines->cursor);
}

static int32_t json_lines_next(json_lines* lines, dd_string name, bool key)
{
	if (lines->cursor == DEPS_NPOS) return lines->fallback;
	const size_t at = find_json_string(lines->text, name, lines->cursor, key);
	if (at == DEPS_NPOS) return lines->fallback;
	lines->cursor = at + 1;
	return line_at(lines->text, at);
}

static void read_package_json(dd_string raw, dep_list* out)
{
	const dd_string text = strip_bom(raw);
	const txt_json* doc = parse_object(text);
	if (doc == NULL) return;
	static const char* const sections[] = {"dependencies", "devDependencies", "peerDependencies",
	                                       "optionalDependencies"};
	for (size_t s = 0; s < sizeof sections / sizeof sections[0]; ++s)
	{
		const dd_string section = dd_string_cstr(sections[s]);
		const txt_json_node table = rt_json_member(doc, txt_json_root(doc), section);
		if (!rt_json_is(doc, table, TXT_JSON_OBJECT)) continue;
		json_lines lines;
		json_lines_init(&lines, text, section);
		const size_t count = rt_json_member_count(doc, table);
		for (size_t i = 0; i < count; ++i)
		{
			dd_string key = none();
			const txt_json_node value = rt_json_member_at(doc, table, i, &key);
			const int32_t line = json_lines_next(&lines, key, true);
			const dd_string version = rt_json_text(doc, value);
			if (starts_with(version, dd_string_cstr("file:")) || starts_with(version, dd_string_cstr("link:")) ||
			    starts_with(version, dd_string_cstr("workspace:")) || starts_with(version, dd_string_cstr("portal:")))
				continue;
			// "alias": "npm:real-name@^1.0" installs real-name
			if (starts_with(version, dd_string_cstr("npm:")))
			{
				const dd_string spec = slice(version, 4, DEPS_NPOS);
				const size_t at = rfind_byte(spec, '@');
				const bool versioned = at != DEPS_NPOS && at > 0;
				dep_add(out, RT_DEPS_NPM, slice(spec, 0, versioned ? at : spec.len),
				        versioned ? slice(spec, at + 1, DEPS_NPOS) : none(), line);
			}
			else
			{
				dep_add(out, RT_DEPS_NPM, key, version, line);
			}
		}
	}
	rt_json_free(doc);
}

static void read_vcpkg(dd_string raw, dep_list* out)
{
	const dd_string text = strip_bom(raw);
	const txt_json* doc = parse_object(text);
	if (doc == NULL) return;
	json_lines lines;
	json_lines_init(&lines, text, dd_string_cstr("dependencies"));
	const txt_json_node list = rt_json_member(doc, txt_json_root(doc), dd_string_cstr("dependencies"));
	if (rt_json_is(doc, list, TXT_JSON_ARRAY))
	{
		const size_t count = txt_json_element_count(doc, list);
		for (size_t i = 0; i < count; ++i)
		{
			const txt_json_node item = txt_json_element(doc, list, i);
			const dd_string name = rt_json_is(doc, item, TXT_JSON_OBJECT)
			                           ? rt_json_text(doc, rt_json_member(doc, item, dd_string_cstr("name")))
			                           : rt_json_text(doc, item);
			if (name.len == 0) continue;
			const int32_t line = json_lines_next(&lines, name, false);
			dep_add(out, RT_DEPS_VCPKG, name, rt_json_text(doc, rt_json_member(doc, item, dd_string_cstr("version>="))),
			        line);
		}
	}
	rt_json_free(doc);
}

static void read_dd(dd_string raw, dep_list* out)
{
	const dd_string text = strip_bom(raw);
	const txt_json* doc = parse_object(text);
	if (doc == NULL) return;
	json_lines lines;
	json_lines_init(&lines, text, dd_string_cstr("dependencies"));
	const txt_json_node table = rt_json_member(doc, txt_json_root(doc), dd_string_cstr("dependencies"));
	const size_t count = rt_json_member_count(doc, table);
	for (size_t i = 0; i < count; ++i)
	{
		dd_string key = none();
		const txt_json_node value = rt_json_member_at(doc, table, i, &key);
		const int32_t line = json_lines_next(&lines, key, true);
		dd_string version = rt_json_text(doc, rt_json_member(doc, value, dd_string_cstr("commit")));
		if (version.len == 0) version = rt_json_text(doc, rt_json_member(doc, value, dd_string_cstr("version")));
		dep_add(out, RT_DEPS_DD, key, version, line);
	}
	rt_json_free(doc);
}

// ---- XML (MSBuild and packages.config) -------------------------------------------------------------------------------------

// An attribute's value in a start tag, name="value" or name='value', its name in any case.
static dd_string xml_attribute(dd_string tag, dd_string name)
{
	for (size_t at = ifind_at(tag, name, 0); at != DEPS_NPOS; at = ifind_at(tag, name, at + name.len))
	{
		if (at > 0 && !is_blank(tag.p[at - 1]) && tag.p[at - 1] != '\n') continue;
		size_t i = at + name.len;
		while (i < tag.len && is_blank(tag.p[i])) ++i;
		if (i >= tag.len || tag.p[i] != '=') continue;
		++i;
		while (i < tag.len && is_blank(tag.p[i])) ++i;
		if (i >= tag.len || (tag.p[i] != '"' && tag.p[i] != '\'')) continue;
		const size_t close = find_byte(tag, tag.p[i], i + 1);
		if (close == DEPS_NPOS) return none();
		return slice(tag, i + 1, close - i - 1);
	}
	return none();
}

// The offset of "</element" at or after from, folded as core::ifind folds it; DEPS_NPOS when it is not there.
static size_t close_tag_at(dd_string text, dd_string element, size_t from)
{
	uint8_t needle[64];
	if (element.len + 2 > sizeof needle) return DEPS_NPOS;
	needle[0] = '<';
	needle[1] = '/';
	memcpy(needle + 2, element.p, element.len);
	return ifind_at(text, ld_string_make(needle, element.len + 2), from);
}

typedef void (*element_fn)(void* ctx, dd_string name, dd_string tag, size_t end, int32_t line);

// Each start tag of the named elements outside comments: its name, its attributes' text, where it ends and the line it starts
// on.
static void for_each_element(dd_string text, const char* const* names, size_t name_count, element_fn each, void* ctx)
{
	int32_t line = 0;
	size_t counted = 0;
	size_t pos = find_byte(text, '<', 0);
	while (pos != DEPS_NPOS)
	{
		if (pos + 4 <= text.len && memcmp(text.p + pos, "<!--", 4) == 0)
		{
			const size_t close = find_text(text, dd_string_cstr("-->"), pos + 4);
			if (close == DEPS_NPOS) return;
			pos = close + 2;
		}
		else
		{
			size_t name_end = pos + 1;
			while (name_end < text.len && (is_alnum(text.p[name_end]) || text.p[name_end] == '.')) ++name_end;
			const dd_string name = slice(text, pos + 1, name_end - pos - 1);
			bool wanted = false;
			for (size_t k = 0; k < name_count && !wanted; ++k) wanted = iequals(dd_string_cstr(names[k]), name);
			if (wanted)
			{
				const size_t close = find_byte(text, '>', name_end);
				if (close == DEPS_NPOS) return;
				line += newlines_in(text, counted, pos);
				counted = pos;
				each(ctx, name, trim(slice(text, name_end, close - name_end)), close + 1, line);
				pos = close;
			}
		}
		pos = find_byte(text, '<', pos + 1);
	}
}

typedef struct msbuild_reader
{
	dd_string text;
	dep_list* out;
} msbuild_reader;

// A PackageReference, PackageVersion or GlobalPackageReference: its Include, and its version as an attribute or an element.
static void msbuild_element(void* ctx, dd_string element, dd_string tag, size_t end, int32_t line)
{
	const msbuild_reader* r = ctx;
	// Update= and Remove= change a reference made elsewhere
	const dd_string name = trim(xml_attribute(tag, dd_string_cstr("Include")));
	if (name.len == 0) return;
	dd_string version = xml_attribute(tag, dd_string_cstr("Version"));
	if (version.len == 0) version = xml_attribute(tag, dd_string_cstr("VersionOverride"));
	if (version.len == 0 && !(tag.len != 0 && tag.p[tag.len - 1] == '/'))
	{
		const size_t close = close_tag_at(r->text, element, end);
		const dd_string body = slice(r->text, end, (close == DEPS_NPOS ? r->text.len : close) - end);
		const size_t open = ifind_at(body, dd_string_cstr("<Version>"), 0);
		if (open != DEPS_NPOS)
		{
			const size_t from = open + 9;
			const size_t stop = find_byte(body, '<', from);
			version = slice(body, from, (stop == DEPS_NPOS ? body.len : stop) - from);
		}
	}
	dep_add(r->out, RT_DEPS_NUGET, name, trim(version), line);
}

static void read_msbuild(dd_string text, dep_list* out)
{
	static const char* const names[] = {"PackageReference", "PackageVersion", "GlobalPackageReference"};
	msbuild_reader r;
	r.text = text;
	r.out = out;
	for_each_element(text, names, sizeof names / sizeof names[0], msbuild_element, &r);
}

static void packages_element(void* ctx, dd_string element, dd_string tag, size_t end, int32_t line)
{
	(void)element;
	(void)end;
	dep_list* out = ctx;
	const dd_string id = trim(xml_attribute(tag, dd_string_cstr("id")));
	if (id.len != 0) dep_add(out, RT_DEPS_NUGET, id, xml_attribute(tag, dd_string_cstr("version")), line);
}

static void read_packages_config(dd_string text, dep_list* out)
{
	static const char* const names[] = {"package"};
	for_each_element(text, names, 1, packages_element, out);
}

// ---- Requirements and pyproject.toml ---------------------------------------------------------------------------------------

// A PEP 508 requirement as requirements files and pyproject.toml write one: name[extras] specifiers ; markers. A direct
// reference (name @ url), a URL, an archive or a local path names nothing the registry holds.
static bool parse_requirement(dd_string s, dd_string* name, dd_string* version)
{
	s = trim(s);
	if (s.len != 0 && s.p[s.len - 1] == '\\') s = trim(slice(s, 0, s.len - 1));
	if (s.len == 0 || !is_alnum(s.p[0]) || find_text(s, dd_string_cstr("://"), 0) != DEPS_NPOS ||
	    find_byte(s, '\\', 0) != DEPS_NPOS || (s.len > 1 && s.p[1] == ':'))
		return false;
	size_t end = 0;
	while (end < s.len && (is_alnum(s.p[end]) || s.p[end] == '.' || s.p[end] == '_' || s.p[end] == '-')) ++end;
	const dd_string n = slice(s, 0, end);
	static const char* const archives[] = {".whl", ".zip", ".tar.gz", ".tgz", ".egg"};
	for (size_t a = 0; a < sizeof archives / sizeof archives[0]; ++a)
		if (iends_with(n, dd_string_cstr(archives[a]))) return false;

	dd_string rest = trim(slice(s, end, DEPS_NPOS));
	if (rest.len != 0 && rest.p[0] == '[')
	{
		const size_t close = find_byte(rest, ']', 0);
		rest = close == DEPS_NPOS ? none() : trim(slice(rest, close + 1, DEPS_NPOS));
	}
	const size_t semicolon = find_byte(rest, ';', 0);
	if (semicolon != DEPS_NPOS) rest = trim(slice(rest, 0, semicolon));
	const size_t option = find_text(rest, dd_string_cstr(" -"), 0);
	if (option != DEPS_NPOS) rest = trim(slice(rest, 0, option));
	if (rest.len >= 2 && rest.p[0] == '(' && rest.p[rest.len - 1] == ')') rest = trim(slice(rest, 1, rest.len - 2));
	if (rest.len != 0 && find_byte(dd_string_cstr("=<>!~"), rest.p[0], 0) == DEPS_NPOS) return false;
	*name = n;
	*version = rest;
	return true;
}

static void read_requirements(dd_string text, dep_list* out)
{
	int32_t line = 0;
	for (size_t pos = 0; pos < text.len; ++line)
	{
		const size_t newline = find_byte(text, '\n', pos);
		dd_string s = slice(text, pos, newline == DEPS_NPOS ? DEPS_NPOS : newline - pos);
		pos = newline == DEPS_NPOS ? text.len : newline + 1;
		const size_t hash = find_byte(s, '#', 0);
		if (hash != DEPS_NPOS && (hash == 0 || is_blank(s.p[hash - 1]))) s = slice(s, 0, hash);
		s = trim(s);
		dd_string name = none();
		dd_string version = none();
		if (!(s.len != 0 && s.p[0] == '-') && parse_requirement(s, &name, &version))
			dep_add(out, RT_DEPS_PYPI, name, version, line);
	}
}

typedef struct requirement_context
{
	dep_list* out;
	int32_t line;
	dd_string array;
} requirement_context;

static void requirement_string(void* ctx, dd_string text, size_t offset)
{
	requirement_context* r = ctx;
	dd_string name = none();
	dd_string version = none();
	if (parse_requirement(text, &name, &version))
		dep_add(r->out, RT_DEPS_PYPI, name, version, r->line + line_at(r->array, offset));
}

static void add_requirements(const rt_toml_entry* e, dep_list* out)
{
	requirement_context r = {out, e->line, e->value};
	rt_deps_toml_strings(e->value, requirement_string, &r);
}

typedef enum pyproject_place
{
	PLACE_NONE,
	PLACE_PROJECT,
	PLACE_ARRAYS, // [project.optional-dependencies] and [dependency-groups]: arrays of requirements
	PLACE_POETRY,
} pyproject_place;

typedef struct pyproject_reader
{
	pending_list pending;
	dep_list* out;
	pyproject_place where;
} pyproject_reader;

static void pyproject_entry(void* ctx, const rt_toml_entry* e)
{
	pyproject_reader* r = ctx;
	if (e->key.len == 0)
	{
		flush_pending(&r->pending, RT_DEPS_PYPI, r->out);
		dd_string t[8];
		const size_t count = rt_deps_toml_parts(e->table, t, 8);
		const bool poetry_group = count == 5 && dd_string_eq(t[2], dd_string_cstr("group")) &&
		                          dd_string_eq(t[4], dd_string_cstr("dependencies"));
		const bool poetry = count >= 3 && dd_string_eq(t[0], dd_string_cstr("tool")) &&
		                    dd_string_eq(t[1], dd_string_cstr("poetry")) &&
		                    (poetry_group || (count == 3 && (dd_string_eq(t[2], dd_string_cstr("dependencies")) ||
		                                                     dd_string_eq(t[2], dd_string_cstr("dev-dependencies")))));
		if (count == 1 && dd_string_eq(t[0], dd_string_cstr("project"))) r->where = PLACE_PROJECT;
		else if ((count == 2 && dd_string_eq(t[0], dd_string_cstr("project")) &&
		          dd_string_eq(t[1], dd_string_cstr("optional-dependencies"))) ||
		         (count == 1 && dd_string_eq(t[0], dd_string_cstr("dependency-groups"))))
			r->where = PLACE_ARRAYS;
		else r->where = poetry ? PLACE_POETRY : PLACE_NONE;
		return;
	}
	dd_string parts[8];
	const size_t count = rt_deps_toml_parts(e->key, parts, 8);
	if (r->where == PLACE_PROJECT && count == 1 && dd_string_eq(parts[0], dd_string_cstr("dependencies")))
	{
		add_requirements(e, r->out);
	}
	else if (r->where == PLACE_ARRAYS && count == 1)
	{
		add_requirements(e, r->out);
	}
	else if (r->where == PLACE_POETRY && !dd_string_eq(parts[0], dd_string_cstr("python")))
	{
		const size_t at = pending_for(&r->pending, parts[0], e->line);
		if (at == DEPS_NPOS) return;
		if (count == 1 && !(e->value.len != 0 && e->value.p[0] == '[')) apply_value(&r->pending.items[at], e->value);
		else if (count == 2) apply_detail(&r->pending.items[at], parts[1], e->value);
	}
}

static void read_pyproject(dd_string text, dep_list* out)
{
	pyproject_reader r;
	memset(&r, 0, sizeof r);
	r.pending.arena = out->arena;
	r.out = out;
	r.where = PLACE_NONE;
	rt_deps_read_toml(text, pyproject_entry, &r);
	flush_pending(&r.pending, RT_DEPS_PYPI, out);
	out->failed = out->failed || r.pending.failed;
}

// ---- CMake -----------------------------------------------------------------------------------------------------------------

typedef struct cmake_reader
{
	dd_string text;
	size_t pos;
	int32_t line;
} cmake_reader;

static void cm_step(cmake_reader* r)
{
	if (r->text.p[r->pos++] == '\n') ++r->line;
}

// The offset of "]" then eqs '=' then "]" at or after from, or DEPS_NPOS.
static size_t find_bracket_close(dd_string text, size_t from, size_t eqs)
{
	for (size_t p = from; p + eqs + 2 <= text.len; ++p)
	{
		if (text.p[p] != ']') continue;
		bool matched = true;
		for (size_t k = 1; k <= eqs && matched; ++k) matched = text.p[p + k] == '=';
		if (matched && text.p[p + eqs + 1] == ']') return p;
	}
	return DEPS_NPOS;
}

// A bracket comment, #[[ ... ]] or #[=[ ... ]=], can span lines; a line comment runs to the newline.
static void cm_skip_comment(cmake_reader* r)
{
	if (starts_with(slice(r->text, r->pos, 2), dd_string_cstr("#[")))
	{
		size_t i = r->pos + 2;
		while (i < r->text.len && r->text.p[i] == '=') ++i;
		if (i < r->text.len && r->text.p[i] == '[')
		{
			const size_t eqs = i - (r->pos + 2);
			const size_t close = find_bracket_close(r->text, i + 1, eqs);
			const size_t stop = close == DEPS_NPOS ? r->text.len : close + eqs + 2;
			while (r->pos < stop) cm_step(r);
			return;
		}
	}
	while (r->pos < r->text.len && r->text.p[r->pos] != '\n') ++r->pos;
}

// The next argument before the call's ')', unquoted; empty at the call's end. at_line receives its line.
static dd_string cmake_argument(cmake_reader* r, int32_t* at_line)
{
	const dd_string text = r->text;
	for (;;)
	{
		while (r->pos < text.len && (is_blank(text.p[r->pos]) || text.p[r->pos] == '\n')) cm_step(r);
		if (r->pos >= text.len || text.p[r->pos] == ')') return none();
		if (text.p[r->pos] != '#') break;
		cm_skip_comment(r);
	}
	*at_line = r->line;
	const size_t start = r->pos;
	if (text.p[r->pos] == '"')
	{
		for (cm_step(r); r->pos < text.len && text.p[r->pos] != '"'; cm_step(r))
			if (text.p[r->pos] == '\\' && r->pos + 1 < text.len) cm_step(r);
		const dd_string word = slice(text, start + 1, r->pos - start - 1);
		if (r->pos < text.len) cm_step(r);
		return word;
	}
	while (r->pos < text.len && !is_blank(text.p[r->pos]) && text.p[r->pos] != '\n' && text.p[r->pos] != ')' &&
	       text.p[r->pos] != '(')
		++r->pos;
	if (r->pos == start) ++r->pos;
	return slice(text, start, r->pos - start);
}

// FetchContent_Declare(name ...) and ExternalProject_Add(name ...); find_package finds what is installed and adds nothing.
static void read_cmake(dd_string text, dep_list* out)
{
	cmake_reader r = {text, 0, 0};
	while (r.pos < text.len)
	{
		const uint8_t c = text.p[r.pos];
		if (c == '#')
		{
			cm_skip_comment(&r);
			continue;
		}
		if (c == '"')
		{
			for (cm_step(&r); r.pos < text.len && text.p[r.pos] != '"'; cm_step(&r))
				if (text.p[r.pos] == '\\' && r.pos + 1 < text.len) cm_step(&r);
			if (r.pos < text.len) cm_step(&r);
			continue;
		}
		if (!is_cmake_word(c) || (r.pos > 0 && is_cmake_word(text.p[r.pos - 1])))
		{
			cm_step(&r);
			continue;
		}
		const size_t start = r.pos;
		while (r.pos < text.len && is_cmake_word(text.p[r.pos])) ++r.pos;
		const dd_string word = slice(text, start, r.pos - start);
		if (!iequals(word, dd_string_cstr("FetchContent_Declare")) &&
		    !iequals(word, dd_string_cstr("ExternalProject_Add")))
			continue;
		while (r.pos < text.len && is_blank(text.p[r.pos])) ++r.pos;
		if (r.pos >= text.len || text.p[r.pos] != '(') continue;
		++r.pos;

		int32_t line = r.line;
		const dd_string name = cmake_argument(&r, &line);
		if (name.len == 0) continue;
		dd_string tag = none();
		int32_t ignored = 0;
		for (dd_string arg = cmake_argument(&r, &ignored); arg.len != 0; arg = cmake_argument(&r, &ignored))
			if (dd_string_eq(arg, dd_string_cstr("GIT_TAG"))) tag = cmake_argument(&r, &ignored);
		dep_add(out, RT_DEPS_CMAKE, name, tag, line);
	}
}

// ---- Reading and comparing -------------------------------------------------------------------------------------------------

static void read_into(dd_string file_name, dd_string text, dep_list* out)
{
	switch (manifest_of(file_name))
	{
	case MANIFEST_CARGO: read_cargo(text, out); break;
	case MANIFEST_PACKAGE_JSON: read_package_json(text, out); break;
	case MANIFEST_MSBUILD: read_msbuild(text, out); break;
	case MANIFEST_PACKAGES_CONFIG: read_packages_config(text, out); break;
	case MANIFEST_REQUIREMENTS: read_requirements(text, out); break;
	case MANIFEST_PYPROJECT: read_pyproject(text, out); break;
	case MANIFEST_VCPKG: read_vcpkg(text, out); break;
	case MANIFEST_CMAKE: read_cmake(text, out); break;
	case MANIFEST_DD: read_dd(text, out); break;
	case MANIFEST_NONE: break;
	}
}

bool rt_deps_is_manifest(dd_string file_name)
{
	return manifest_of(file_name) != MANIFEST_NONE;
}

dd_status rt_deps_read(dd_string file_name, dd_string text, dd_arena* arena, const rt_dependency** out, size_t* count)
{
	dep_list list;
	memset(&list, 0, sizeof list);
	list.arena = arena;
	read_into(file_name, text, &list);
	if (list.failed || arena->failed) return DD_NO_MEMORY;
	*out = list.items;
	*count = list.count;
	return DD_OK;
}

// The PyPI spelling of a name, one byte at a time: case folded, and each run of - _ . one '-' (PEP 503).
static bool pypi_next(dd_string s, size_t* i, uint8_t* out)
{
	if (*i >= s.len) return false;
	const uint8_t c = s.p[*i];
	if (c == '-' || c == '_' || c == '.')
	{
		while (*i < s.len && (s.p[*i] == '-' || s.p[*i] == '_' || s.p[*i] == '.')) ++*i;
		*out = '-';
		return true;
	}
	*out = ascii_lower(c);
	++*i;
	return true;
}

static bool pypi_name_equal(dd_string a, dd_string b)
{
	size_t i = 0;
	size_t j = 0;
	for (;;)
	{
		uint8_t x = 0;
		uint8_t y = 0;
		const bool has_x = pypi_next(a, &i, &x);
		const bool has_y = pypi_next(b, &j, &y);
		if (has_x != has_y) return false;
		if (!has_x) return true;
		if (x != y) return false;
	}
}

// The same name in an ecosystem: PyPI folds case and runs of - _ . (PEP 503), NuGet and CMake fold case, the others do not.
static bool same_name(rt_deps_ecosystem ecosystem, dd_string a, dd_string b)
{
	if (ecosystem == RT_DEPS_PYPI) return pypi_name_equal(a, b);
	if (ecosystem == RT_DEPS_NUGET || ecosystem == RT_DEPS_CMAKE) return iequals(a, b);
	return dd_string_eq(a, b);
}

static bool same_dependency(const rt_dependency* a, const rt_dependency* b)
{
	return a->ecosystem == b->ecosystem && same_name(a->ecosystem, a->name, b->name);
}

dd_status rt_deps_added(dd_string file_name, dd_string baseline, dd_string current, dd_arena* arena,
                        const rt_dependency** out, size_t* count)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	dep_list before;
	memset(&before, 0, sizeof before);
	before.arena = &scratch;
	read_into(file_name, baseline, &before);
	dep_list after;
	memset(&after, 0, sizeof after);
	after.arena = &scratch;
	read_into(file_name, current, &after);

	const size_t seen_cap = before.count + after.count;
	const rt_dependency** seen = seen_cap == 0
	                                 ? NULL
	                                 : dd_arena_array(&scratch, seen_cap, sizeof *seen, _Alignof(const rt_dependency*));
	dep_list added;
	memset(&added, 0, sizeof added);
	added.arena = arena;
	bool failed = seen_cap != 0 && seen == NULL;
	if (!failed)
	{
		size_t seen_count = 0;
		for (size_t i = 0; i < before.count; ++i) seen[seen_count++] = &before.items[i];
		// In current but not baseline, and no earlier entry of current either: the first spelling of each is the one listed.
		for (size_t i = 0; i < after.count; ++i)
		{
			const rt_dependency* d = &after.items[i];
			bool known = false;
			for (size_t k = 0; k < seen_count && !known; ++k) known = same_dependency(seen[k], d);
			if (known) continue;
			seen[seen_count++] = d;
			dep_add(&added, d->ecosystem, d->name, d->version, d->line);
		}
	}
	failed = failed || before.failed || after.failed || added.failed || scratch.failed || arena->failed;
	dd_arena_free(&scratch);
	if (failed) return DD_NO_MEMORY;
	*out = added.items;
	*count = added.count;
	return DD_OK;
}

// ---- Registries ------------------------------------------------------------------------------------------------------------

dd_string rt_deps_ecosystem_name(rt_deps_ecosystem ecosystem)
{
	switch (ecosystem)
	{
	case RT_DEPS_CRATES: return dd_string_cstr("crates.io");
	case RT_DEPS_NPM: return dd_string_cstr("npm");
	case RT_DEPS_PYPI: return dd_string_cstr("PyPI");
	case RT_DEPS_NUGET: return dd_string_cstr("NuGet");
	case RT_DEPS_VCPKG: return dd_string_cstr("vcpkg");
	case RT_DEPS_CMAKE: return dd_string_cstr("CMake");
	case RT_DEPS_DD: return dd_string_cstr("dd");
	}
	return none();
}

bool rt_deps_can_check_online(rt_deps_ecosystem ecosystem)
{
	return ecosystem == RT_DEPS_CRATES || ecosystem == RT_DEPS_NPM || ecosystem == RT_DEPS_PYPI ||
	       ecosystem == RT_DEPS_NUGET;
}

// A registry's own spelling of names, so no name a manifest gives can reach another path on its host.
static bool plain_part(dd_string s, dd_string extra)
{
	if (s.len == 0 || s.len > 214 || s.p[0] == '.') return false;
	for (size_t i = 0; i < s.len; ++i)
		if (!is_alnum(s.p[i]) && find_byte(extra, s.p[i], 0) == DEPS_NPOS) return false;
	return true;
}

static bool is_registry_name(rt_deps_ecosystem ecosystem, dd_string name)
{
	switch (ecosystem)
	{
	case RT_DEPS_CRATES: return plain_part(name, dd_string_cstr("_-"));
	case RT_DEPS_PYPI:
	case RT_DEPS_NUGET: return plain_part(name, dd_string_cstr("._-"));
	case RT_DEPS_NPM:
		if (name.len != 0 && name.p[0] == '@')
		{
			const size_t slash = find_byte(name, '/', 0);
			return slash != DEPS_NPOS && plain_part(slice(name, 1, slash - 1), dd_string_cstr("._-~")) &&
			       plain_part(slice(name, slash + 1, DEPS_NPOS), dd_string_cstr("._-~"));
		}
		return plain_part(name, dd_string_cstr("._-~"));
	case RT_DEPS_VCPKG:
	case RT_DEPS_CMAKE:
	case RT_DEPS_DD: return false;
	}
	return false;
}

dd_status rt_deps_registry_url(rt_deps_ecosystem ecosystem, dd_string name, dd_arena* arena, dd_string* url)
{
	*url = none();
	if (!is_registry_name(ecosystem, name)) return DD_OK;
	switch (ecosystem)
	{
	case RT_DEPS_CRATES:
	{
		const dd_string parts[] = {dd_string_cstr("https://crates.io/api/v1/crates/"), name};
		*url = concat(arena, parts, 2);
		break;
	}
	case RT_DEPS_NPM:
	{
		const size_t slash = find_byte(name, '/', 0);
		if (slash != DEPS_NPOS)
		{
			const dd_string parts[] = {dd_string_cstr("https://registry.npmjs.org/"), slice(name, 0, slash),
			                           dd_string_cstr("%2F"), slice(name, slash + 1, DEPS_NPOS)};
			*url = concat(arena, parts, 4);
		}
		else
		{
			const dd_string parts[] = {dd_string_cstr("https://registry.npmjs.org/"), name};
			*url = concat(arena, parts, 2);
		}
		break;
	}
	case RT_DEPS_PYPI:
	{
		const dd_string parts[] = {dd_string_cstr("https://pypi.org/pypi/"), name, dd_string_cstr("/json")};
		*url = concat(arena, parts, 3);
		break;
	}
	case RT_DEPS_NUGET:
	{
		const dd_string lower = ascii_lower_text(arena, name);
		const dd_string parts[] = {dd_string_cstr("https://api.nuget.org/v3-flatcontainer/"), lower,
		                           dd_string_cstr("/index.json")};
		*url = concat(arena, parts, 3);
		break;
	}
	case RT_DEPS_VCPKG:
	case RT_DEPS_CMAKE:
	case RT_DEPS_DD: break;
	}
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

static void verdict_reset(rt_dep_verdict* v)
{
	memset(v, 0, sizeof *v);
	v->downloads = -1;
}

// Bytes in order, as std::string_view compares them.
static int32_t bytes_compare(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int32_t c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	if (c != 0) return c;
	return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

// The number of digits at, or -1 where one is not a digit.
static int32_t digits_at(dd_string text, size_t at, size_t digits)
{
	int32_t n = 0;
	for (size_t i = at; i < at + digits; ++i)
	{
		if (text.p[i] < '0' || text.p[i] > '9') return -1;
		n = n * 10 + (text.p[i] - '0');
	}
	return n;
}

uint32_t rt_deps_iso_day(dd_string text)
{
	if (text.len < 10 || text.p[4] != '-' || text.p[7] != '-') return 0;
	const int32_t year = digits_at(text, 0, 4);
	const int32_t month = digits_at(text, 5, 2);
	const int32_t day = digits_at(text, 8, 2);
	if (year < 1601 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
	const txt_day when = {year, month, day, 0, 0, 0};
	return txt_date_to_days(txt_date_from_day(when));
}

// The fields of a registry's document that a verdict reads, for each registry.
static void read_registry_document(rt_deps_ecosystem ecosystem, const txt_json* doc, rt_dep_verdict* v)
{
	const txt_json_node root = txt_json_root(doc);
	switch (ecosystem)
	{
	case RT_DEPS_CRATES:
	{
		const txt_json_node crate = rt_json_member(doc, root, dd_string_cstr("crate"));
		v->created_day = rt_deps_iso_day(rt_json_text(doc, rt_json_member(doc, crate, dd_string_cstr("created_at"))));
		const txt_json_node downloads = rt_json_member(doc, crate, dd_string_cstr("downloads"));
		if (rt_json_is(doc, downloads, TXT_JSON_NUMBER)) v->downloads = rt_json_integer(doc, downloads, -1);
		break;
	}
	case RT_DEPS_NPM:
	{
		const txt_json_node time = rt_json_member(doc, root, dd_string_cstr("time"));
		// An unpublished package keeps a document that says so, with nothing left to install
		if (rt_json_member(doc, time, dd_string_cstr("unpublished")) != TXT_JSON_NONE &&
		    !rt_json_is(doc, rt_json_member(doc, root, dd_string_cstr("versions")), TXT_JSON_OBJECT))
			v->exists = false;
		v->created_day = rt_deps_iso_day(rt_json_text(doc, rt_json_member(doc, time, dd_string_cstr("created"))));
		break;
	}
	case RT_DEPS_PYPI:
	{
		// The first upload of any file, the earliest of the releases' upload times
		dd_string first = none();
		const txt_json_node releases = rt_json_member(doc, root, dd_string_cstr("releases"));
		const size_t count = rt_json_member_count(doc, releases);
		for (size_t i = 0; i < count; ++i)
		{
			dd_string release_name = none();
			const txt_json_node release = rt_json_member_at(doc, releases, i, &release_name);
			if (!rt_json_is(doc, release, TXT_JSON_ARRAY)) continue;
			const size_t files = txt_json_element_count(doc, release);
			for (size_t k = 0; k < files; ++k)
			{
				const txt_json_node file = txt_json_element(doc, release, k);
				const dd_string uploaded = rt_json_text(doc, rt_json_member(doc, file, dd_string_cstr("upload_time")));
				if (uploaded.len >= 10 && (first.len == 0 || bytes_compare(uploaded, first) < 0)) first = uploaded;
			}
		}
		v->created_day = rt_deps_iso_day(first);
		break;
	}
	case RT_DEPS_NUGET:
	case RT_DEPS_VCPKG:
	case RT_DEPS_CMAKE:
	case RT_DEPS_DD: break;
	}
}

dd_status rt_deps_parse_registry(rt_deps_ecosystem ecosystem, int32_t status, dd_string body, dd_arena* arena,
                                 rt_dep_verdict* out)
{
	rt_dep_verdict v;
	verdict_reset(&v);
	if (status == 404)
	{
		v.checked = true;
	}
	else if (status != 200)
	{
		if (status == 0)
		{
			v.error = copy_text(arena, dd_string_cstr("no answer"));
		}
		else
		{
			const dd_string parts[] = {dd_string_cstr("HTTP "), int_text(arena, status)};
			v.error = concat(arena, parts, 2);
		}
	}
	else
	{
		// A 200 that is not a JSON object, such as a captive portal's page, is no package record: it is not a verdict
		const txt_json* doc = parse_object(strip_bom(body));
		if (doc == NULL)
		{
			v.error = copy_text(arena, dd_string_cstr("the answer is not a package record"));
		}
		else
		{
			v.checked = true;
			v.exists = true;
			read_registry_document(ecosystem, doc, &v);
			rt_json_free(doc);
		}
	}
	*out = v;
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

// One registry check, on a worker: the answer through the fetch seam, read into a verdict. A transfer that gives no answer is
// a status of 0, which the verdict reports as unreachable.
static void check_one(rt_deps_ecosystem ecosystem, dd_string name, dd_arena* arena, rt_dep_verdict* out)
{
	verdict_reset(out);
	const dd_string registry = rt_deps_ecosystem_name(ecosystem);
	if (!rt_deps_can_check_online(ecosystem))
	{
		const dd_string parts[] = {registry, dd_string_cstr(" has no public registry to ask")};
		out->error = concat(arena, parts, 2);
		return;
	}
	dd_string url = none();
	if (rt_deps_registry_url(ecosystem, name, arena, &url) != DD_OK || url.len == 0)
	{
		const dd_string parts[] = {registry, dd_string_cstr(" holds no name spelled '"), name, dd_string_cstr("'")};
		out->error = concat(arena, parts, 4);
		return;
	}
	const rt_seams* seams = rt_seams_get();
	int32_t status = 0;
	dd_string body = none();
	dd_error error;
	memset(&error, 0, sizeof error);
	if (seams->fetch_text(seams->ctx, url, &rt_state()->jobs.stopping, arena, &status, &body, &error) != DD_OK)
		status = 0;
	(void)rt_deps_parse_registry(ecosystem, status, body, arena, out);
	if (status == 0)
	{
		const dd_string parts[] = {dd_string_cstr("could not reach "), registry};
		out->error = concat(arena, parts, 2);
	}
}

// ---- Jobs and the verdict cache --------------------------------------------------------------------------------------------

// The layout of a check's request block: one record per dependency, in order.
static void layout_request(dd_packer* p, const void* draft)
{
	const deps_request_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(deps_request_block), _Alignof(deps_request_block));
	const dd_span records = dd_pack_array(p, d->count, sizeof(deps_request_record), _Alignof(deps_request_record));
	deps_request_record* out = dd_packer_records(p, records);
	for (size_t i = 0; i < d->count; ++i)
	{
		deps_request_record r;
		memset(&r, 0, sizeof r);
		if (d->items[i].name.len != 0) r.name = dd_pack_string(p, d->items[i].name);
		r.ecosystem = (uint32_t)d->items[i].ecosystem;
		if (out != NULL) out[i] = r;
	}
	deps_request_block* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->count = (uint32_t)d->count;
	h->records = records;
}

static void layout_result(dd_packer* p, const void* draft)
{
	const deps_result_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(deps_result_block), _Alignof(deps_result_block));
	const dd_span records = dd_pack_array(p, d->count, sizeof(deps_result_record), _Alignof(deps_result_record));
	deps_result_record* out = dd_packer_records(p, records);
	for (size_t i = 0; i < d->count; ++i)
	{
		const rt_dep_verdict* v = &d->answers[i].verdict;
		deps_result_record r;
		memset(&r, 0, sizeof r);
		if (v->error.len != 0) r.error = dd_pack_string(p, v->error);
		r.downloads = v->downloads;
		r.created_day = v->created_day;
		r.checked = (uint8_t)(v->checked ? 1 : 0);
		r.exists = (uint8_t)(v->exists ? 1 : 0);
		if (out != NULL) out[i] = r;
	}
	deps_result_block* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->count = (uint32_t)d->count;
	h->records = records;
}

// RT_JOB_DEPENDENCIES's work: the answers to a request block, delivered as one result block.
static const dd_block* check_block(const dd_block* request)
{
	const deps_request_block* head = (const deps_request_block*)request;
	size_t count = 0;
	const deps_request_record* records = dd_block_array(request, head->records, sizeof *records,
	                                                    _Alignof(deps_request_record), &count);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	deps_answer* answers = dd_arena_array(&scratch, count, sizeof *answers, _Alignof(deps_answer));
	const dd_block* result = NULL;
	if (answers != NULL || count == 0)
	{
		for (size_t i = 0; i < count; ++i)
		{
			answers[i].ecosystem = (rt_deps_ecosystem)records[i].ecosystem;
			answers[i].name = dd_block_string(request, records[i].name);
			check_one(answers[i].ecosystem, answers[i].name, &scratch, &answers[i].verdict);
		}
		const deps_result_draft draft = {answers, count};
		if (!scratch.failed) result = rt_pack(layout_result, &draft, DEPS_RESULT_MAGIC, 1);
	}
	dd_arena_free(&scratch);
	return result;
}

static void check_work(void* ctx, rt_ticket ticket)
{
	const rt_input* input = ctx;
	rt_job_deliver(&rt_state()->jobs, ticket, check_block(input->block));
}

// A verdict's record: the check it belongs to while the check is in flight, and its answer once it is cached.
struct rt_dep_record
{
	rt_dep_record* next;
	rt_deps_ecosystem ecosystem;
	dd_string name;
	uint32_t generation; // the check holding a pending record; zero once cached
	uint32_t index;      // the record's place in that check's request
	rt_dep_verdict verdict;
};

// The verdicts live as long as the session, in one growable arena made on first use.
static dd_arena* verdict_arena(rt_deps_state* state)
{
	if (state->verdicts.chunk_size == 0) dd_arena_init_growable(&state->verdicts, rt_alloc(), 0);
	return &state->verdicts;
}

// A record for a new check: a spare one, or one from the verdict arena. Null when the arena refuses it.
static rt_dep_record* new_record(rt_deps_state* state)
{
	rt_dep_record* r = state->spare;
	if (r != NULL) state->spare = r->next;
	else r = dd_arena_alloc(verdict_arena(state), sizeof *r, _Alignof(rt_dep_record));
	if (r != NULL) memset(r, 0, sizeof *r);
	return r;
}

// The record of ecosystem's name in list, with the name folded as the verdict key folds it; null when none is there.
static rt_dep_record* find_in(rt_dep_record* list, rt_deps_ecosystem ecosystem, dd_string name)
{
	for (rt_dep_record* r = list; r != NULL; r = r->next)
		if (r->ecosystem == ecosystem && txt_icmp(r->name, name) == 0) return r;
	return NULL;
}

static void recycle(rt_deps_state* state, rt_dep_record* r)
{
	r->next = state->spare;
	state->spare = r;
}

// Gives back the first `count` records of the pending list: a check that did not start.
static void drop_heads(rt_deps_state* state, size_t count)
{
	while (count-- > 0 && state->pending != NULL)
	{
		rt_dep_record* r = state->pending;
		state->pending = r->next;
		recycle(state, r);
	}
}

// Moves a pending record to the cache with the answer it was checked for. The answer's error is copied into the verdict arena,
// since the result block is freed after this.
static void cache_record(rt_deps_state* state, rt_dep_record* r, const deps_result_record* answer,
                         const dd_block* result)
{
	rt_dep_verdict v;
	verdict_reset(&v);
	v.checked = answer->checked != 0;
	v.exists = answer->exists != 0;
	v.created_day = answer->created_day;
	v.downloads = answer->downloads;
	v.error = copy_text(verdict_arena(state), dd_block_string(result, answer->error));
	r->verdict = v;
	r->generation = 0;
	r->next = state->cached;
	state->cached = r;
	++state->verdict_count;
}

dd_status rt_deps_check(const rt_dependency* dependencies, size_t count)
{
	if (count == 0 || !rt_deps_online_enabled()) return DD_OK;
	rt_app* app = rt_state();
	rt_deps_state* state = &app->deps;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	deps_request_item* items = dd_arena_array(&scratch, count, sizeof *items, _Alignof(deps_request_item));
	if (items == NULL)
	{
		dd_arena_free(&scratch);
		return DD_NO_MEMORY;
	}
	// The checks this call starts: each dependency a registry holds that no verdict or check in flight covers yet. Their
	// records go on the head of the pending list, so drop_heads gives back exactly these.
	size_t needed = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const rt_dependency* d = &dependencies[i];
		if (!rt_deps_can_check_online(d->ecosystem) || find_in(state->cached, d->ecosystem, d->name) != NULL ||
		    find_in(state->pending, d->ecosystem, d->name) != NULL)
			continue;
		rt_dep_record* r = new_record(state);
		if (r == NULL)
		{
			drop_heads(state, needed);
			dd_arena_free(&scratch);
			return DD_NO_MEMORY;
		}
		r->ecosystem = d->ecosystem;
		r->name = copy_text(verdict_arena(state), d->name);
		r->index = (uint32_t)needed;
		r->next = state->pending;
		state->pending = r;
		items[needed].ecosystem = d->ecosystem;
		items[needed].name = r->name;
		++needed;
	}
	if (needed == 0)
	{
		dd_arena_free(&scratch);
		return DD_OK;
	}
	const deps_request_draft draft = {items, needed};
	const dd_block* request = rt_pack(layout_request, &draft, DEPS_REQUEST_MAGIC, 1);
	dd_arena_free(&scratch);
	rt_input* slot = &state->inputs[state->started % RT_JOB_QUEUE_MAX];
	if (request == NULL || !rt_input_is_free(slot))
	{
		rt_block_free(request);
		drop_heads(state, needed);
		return request == NULL ? DD_NO_MEMORY : DD_LIMIT;
	}
	rt_input_init(slot, request);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_DEPENDENCIES);
	size_t marked = 0;
	for (rt_dep_record* r = state->pending; r != NULL && marked < needed; r = r->next, ++marked)
		r->generation = ticket.generation;
	const dd_status status = rt_job_run_input(&app->jobs, ticket, slot, check_work, slot);
	if (status != DD_OK)
	{
		// Refused: the input is the caller's again, and releasing it frees the request.
		rt_input_release(slot);
		drop_heads(state, needed);
		return status;
	}
	state->generation = ticket.generation;
	++state->started;
	return DD_OK;
}

void rt_deps_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_deps_state* state = &rt_state()->deps;
	const deps_result_record* answers = NULL;
	size_t count = 0;
	if (result != NULL)
	{
		const deps_result_block* head = (const deps_result_block*)result;
		answers = dd_block_array(result, head->records, sizeof *answers, _Alignof(deps_result_record), &count);
	}
	// Every verdict is cached, whatever the ticket: the checks of this ticket leave the pending list, answered or not.
	rt_dep_record** link = &state->pending;
	while (*link != NULL)
	{
		rt_dep_record* r = *link;
		if (r->generation != ticket.generation)
		{
			link = &r->next;
			continue;
		}
		*link = r->next;
		if (answers != NULL && r->index < count) cache_record(state, r, &answers[r->index], result);
		else recycle(state, r);
	}
	rt_block_free(result);
}

bool rt_deps_verdict(rt_deps_ecosystem ecosystem, dd_string name, rt_dep_verdict* out)
{
	const rt_dep_record* r = find_in(rt_state()->deps.cached, ecosystem, name);
	if (r == NULL) return false;
	*out = r->verdict;
	return true;
}

bool rt_deps_very_new(const rt_dep_verdict* verdict, uint32_t today)
{
	return verdict->created_day != 0 && today >= verdict->created_day && today - verdict->created_day < 30;
}

bool rt_deps_little_used(const rt_dep_verdict* verdict)
{
	return verdict->downloads >= 0 && verdict->downloads < 1000;
}

// ---- The online gate -------------------------------------------------------------------------------------------------------

bool rt_deps_online_enabled(void)
{
	return rt_state()->settings.check_dependencies_online;
}

void rt_deps_set_online(bool on)
{
	rt_app* app = rt_state();
	app->settings.check_dependencies_online = on;
	if (app->ini != NULL) (void)rt_settings_save_check_dependencies_online(app->ini, on);
}
