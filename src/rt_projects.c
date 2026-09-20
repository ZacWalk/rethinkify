// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// projects.cpp and app_projects.cpp's detection: one project to a folder by precedence, its console command lines, the MSVC
// prefix, the run overrides, and the /projects report. The detection runs on RT_JOB_PROJECTS over a snapshot of the repositories
// and the folder listing; its result is one projects block.

#include "rt_projects.h"

#include "rt_app.h"
#include "rt_cmake.h"
#include "rt_deps.h"
#include "rt_flow.h"
#include "rt_path.h"
#include "rt_seams.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/wildcard.h"

#include <string.h>

enum
{
	// projects.cpp's limits: a manifest's text is read up to this size, and a repository's folders go this deep.
	pj_manifest_bytes = 256 * 1024,
	pj_index_depth = 5,
	// detect_input's default max_depth.
	pj_detect_depth = 4,
	// The shell's order of projects: each folder is found in the same order as the C++ detector.
	pj_attempts = 8,
};

// The repository number of a folder that is skipped: no repository holds it, or it is too deep or hidden.
#define PJ_SKIPPED UINT32_MAX

// ---- Text and builders ---------------------------------------------------------------------------------------------------------

static dd_string none(void)
{
	return (dd_string){0};
}

static bool eq(dd_string a, dd_string b)
{
	return dd_string_eq(a, b);
}

static bool eq_ic(dd_string a, dd_string b)
{
	return txt_icmp(a, b) == 0;
}

static bool starts(dd_string s, dd_string prefix)
{
	return s.len >= prefix.len && (prefix.len == 0 || memcmp(s.p, prefix.p, prefix.len) == 0);
}

static bool ends(dd_string s, dd_string suffix)
{
	return s.len >= suffix.len && (suffix.len == 0 || memcmp(s.p + (s.len - suffix.len), suffix.p, suffix.len) == 0);
}

// Whether suffix ends text and is shorter than it (iends_with: a name is not its own suffix).
static bool ends_ic_longer(dd_string text, dd_string suffix)
{
	if (text.len <= suffix.len) return false;
	return eq_ic(ld_string_sub(text, text.len - suffix.len, suffix.len), suffix);
}

static size_t find_byte(dd_string s, uint8_t c, size_t from)
{
	for (size_t i = from; i < s.len; ++i)
		if (s.p[i] == c) return i;
	return SIZE_MAX;
}

static size_t find_text(dd_string s, dd_string sub, size_t from)
{
	if (sub.len == 0) return from <= s.len ? from : SIZE_MAX;
	for (size_t i = from; i + sub.len <= s.len; ++i)
		if (s.p[i] == sub.p[0] && memcmp(s.p + i, sub.p, sub.len) == 0) return i;
	return SIZE_MAX;
}

static bool contains_ic(dd_string s, dd_string sub)
{
	size_t at = 0;
	return txt_ifind(s, sub, &at);
}

static bool is_blank(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

static dd_string trim(dd_string s)
{
	size_t start = 0;
	size_t end = s.len;
	while (start < end && (is_blank(s.p[start]) || s.p[start] == '\n')) ++start;
	while (end > start && (is_blank(s.p[end - 1]) || s.p[end - 1] == '\n')) --end;
	return ld_string_sub(s, start, end - start);
}

// The line at *pos, without its break or a carriage return before it; *pos moves past it.
static dd_string next_line(dd_string text, size_t* pos)
{
	const size_t newline = find_byte(text, '\n', *pos);
	const size_t end = newline == SIZE_MAX ? text.len : newline;
	dd_string line = ld_string_sub(text, *pos, end - *pos);
	*pos = newline == SIZE_MAX ? text.len : newline + 1;
	if (line.len > 0 && line.p[line.len - 1] == '\r') line.len -= 1;
	return line;
}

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

static dd_string lit(const char* text)
{
	return dd_string_cstr(text);
}

// A text built in an arena.
typedef struct pj_text
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
} pj_text;

static void text_add(pj_text* b, dd_string s)
{
	if (s.len == 0) return;
	if (b->len + s.len > b->cap)
	{
		size_t cap = b->cap == 0 ? 64 : b->cap;
		while (cap < b->len + s.len) cap *= 2;
		uint8_t* grown = dd_arena_grow(b->arena, b->p, b->cap, cap, 1);
		if (grown == NULL) return;
		b->p = grown;
		b->cap = cap;
	}
	memcpy(b->p + b->len, s.p, s.len);
	b->len += s.len;
}

static dd_string text_done(const pj_text* b)
{
	return ld_string_make(b->p, b->len);
}

// Lower-case ASCII of s, in arena.
static dd_string lower_ascii(dd_arena* arena, dd_string s)
{
	uint8_t* copy = dd_arena_alloc_uninit(arena, s.len == 0 ? 1 : s.len, 1);
	if (copy == NULL) return none();
	for (size_t i = 0; i < s.len; ++i)
		copy[i] = s.p[i] >= 'A' && s.p[i] <= 'Z' ? (uint8_t)(s.p[i] + ('a' - 'A')) : s.p[i];
	return ld_string_make(copy, s.len);
}

static dd_string host_arch(void)
{
#if defined(_M_ARM64) || defined(__aarch64__)
	return lit("arm64");
#elif defined(_M_IX86) || defined(__i386__)
	return lit("x86");
#else
	return lit("x64");
#endif
}

// ---- Quoting and command lines (projects.cpp) -----------------------------------------------------------------------------------

// PowerShell's single quotes: ' doubled, and the typographic single quotes doubled too, since PowerShell ends a string at them.
static dd_string powershell_quote(dd_arena* arena, dd_string text)
{
	pj_text out = {arena, NULL, 0, 0};
	text_add(&out, lit("'"));
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == 0xE2 && i + 2 < text.len && text.p[i + 1] == 0x80 && text.p[i + 2] >= 0x98 &&
		    text.p[i + 2] <= 0x9B)
		{
			text_add(&out, ld_string_sub(text, i, 3));
			text_add(&out, ld_string_sub(text, i, 3));
			i += 2;
			continue;
		}
		text_add(&out, ld_string_sub(text, i, 1));
		if (text.p[i] == '\'') text_add(&out, lit("'"));
	}
	text_add(&out, lit("'"));
	return text_done(&out);
}

// sh's single quotes, with each ' as '\''.
static dd_string sh_quote(dd_arena* arena, dd_string text)
{
	pj_text out = {arena, NULL, 0, 0};
	text_add(&out, lit("'"));
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\'') text_add(&out, lit("'\\''"));
		else text_add(&out, ld_string_sub(text, i, 1));
	}
	text_add(&out, lit("'"));
	return text_done(&out);
}

// The shell the commands are written for: PowerShell (true) or sh.
static dd_string quote(dd_arena* arena, bool powershell, dd_string text)
{
	return powershell ? powershell_quote(arena, text) : sh_quote(arena, text);
}

// A name a manifest gives goes into a command bare only when neither shell reads anything into it.
static dd_string word(dd_arena* arena, bool powershell, dd_string text)
{
	bool bare = text.len > 0;
	for (size_t i = 0; bare && i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
		bare = alnum || find_byte(lit("_-.:/=+"), c, 0) != SIZE_MAX || (c == '\\' && powershell);
	}
	return bare ? copy_text(arena, text) : quote(arena, powershell, text);
}

// Steps that each run only when the one before succeeded.
static dd_string chain(dd_arena* arena, bool powershell, const dd_string* steps, size_t count)
{
	size_t last = count;
	while (last > 0 && steps[last - 1].len == 0) --last;
	if (last == 0) return none();
	dd_string out = steps[last - 1];
	for (size_t i = last - 1; i-- > 0;)
	{
		if (steps[i].len == 0) continue;
		pj_text b = {arena, NULL, 0, 0};
		text_add(&b, steps[i]);
		text_add(&b, lit(powershell ? "; if ($LASTEXITCODE -eq 0) { " : " && "));
		text_add(&b, out);
		if (powershell) text_add(&b, lit(" }"));
		out = text_done(&b);
	}
	return out;
}

// ---- Manifests (projects.cpp's manifest_of) -----------------------------------------------------------------------------------

typedef enum pj_manifest
{
	pj_none,
	pj_dd_ps1,
	pj_dd_sh,
	pj_justfile,
	pj_makefile,
	pj_cmake_lists,
	pj_cmake_presets,
	pj_cargo_file,
	pj_dotnet,
	pj_solution,
	pj_package_json,
	pj_pyproject,
	pj_setup_py,
} pj_manifest;

static pj_manifest manifest_of(dd_string name)
{
	if (eq_ic(name, lit("dd.ps1"))) return pj_dd_ps1;
	if (eq(name, lit("dd"))) return pj_dd_sh;
	if (eq_ic(name, lit("justfile")) || eq_ic(name, lit(".justfile"))) return pj_justfile;
	if (eq_ic(name, lit("Makefile")) || eq_ic(name, lit("GNUmakefile"))) return pj_makefile;
	if (eq_ic(name, lit("CMakeLists.txt"))) return pj_cmake_lists;
	if (eq_ic(name, lit("CMakePresets.json"))) return pj_cmake_presets;
	if (eq_ic(name, lit("Cargo.toml"))) return pj_cargo_file;
	if (ends_ic_longer(name, lit(".csproj")) || ends_ic_longer(name, lit(".fsproj"))) return pj_dotnet;
	if (ends_ic_longer(name, lit(".sln"))) return pj_solution;
	if (eq_ic(name, lit("package.json"))) return pj_package_json;
	if (eq_ic(name, lit("pyproject.toml"))) return pj_pyproject;
	if (eq_ic(name, lit("setup.py"))) return pj_setup_py;
	return pj_none;
}

static dd_string leaf(dd_string path)
{
	return rt_path_leaf(path);
}

// ---- Detection state -----------------------------------------------------------------------------------------------------------

// A list of text in an arena, grown as it needs room.
typedef struct pj_list
{
	dd_string* items;
	size_t count;
	size_t cap;
} pj_list;

static void list_push(dd_arena* arena, pj_list* list, dd_string s)
{
	if (list->count == list->cap)
	{
		const size_t cap = list->cap == 0 ? 4 : list->cap * 2;
		dd_string* grown = dd_arena_grow(arena, list->items, list->cap * sizeof(dd_string), cap * sizeof(dd_string),
		                                 _Alignof(dd_string));
		if (grown == NULL) return;
		list->items = grown;
		list->cap = cap;
	}
	list->items[list->count++] = s;
}

// A Cargo manifest as projects.cpp reads it.
typedef struct pj_bin
{
	dd_string name;
	dd_string path;
} pj_bin;

typedef struct pj_cargo
{
	dd_string name;
	dd_string default_run;
	pj_bin* bins;
	size_t bin_count;
	size_t bin_cap;
	pj_list exclude;
	bool package;
	bool workspace;
} pj_cargo;

// A folder the manifests are listed in, and what they say about it: the manifest of each kind and the lazy reads.
typedef struct pj_folder
{
	dd_string path;
	dd_string rel;
	uint32_t repo;
	int32_t depth;
	int32_t manifests;
	bool skipped;
	bool dd_ps1;
	bool dd_sh;
	bool cmake_presets;
	dd_string justfile;
	dd_string makefile;
	dd_string cmake_lists;
	dd_string cargo;
	dd_string package_json;
	dd_string pyproject;
	dd_string setup_py;
	pj_list dotnet;
	pj_list solutions;
	int32_t cmake_root; // -1 unread, else 0 or 1
	dd_string cmake_name;
	bool cargo_loaded;
	pj_cargo cargo_info;
} pj_folder;

typedef struct pj_context
{
	dd_arena* arena;
	const dd_string* roots;
	const dd_string* names;
	const bool* roots_are_repos;
	size_t root_count;
	pj_folder* folders;
	size_t folder_count;
	bool powershell;
	dd_string host;
	dd_string vs_install;
	bool vs_searched;
} pj_context;

// Reads a small text file (read_small_text): empty for a missing one, an empty one or one over the limit.
static dd_string read_small(pj_context* ctx, dd_string path)
{
	if (path.len == 0) return none();
	return rt_cmake_read_text(path, pj_manifest_bytes, ctx->arena);
}

// The folder index entry of a folder, or null when no manifest of it was listed.
static pj_folder* find_folder(pj_context* ctx, dd_string path)
{
	for (size_t i = 0; i < ctx->folder_count; ++i)
		if (rt_path_compare(ctx->folders[i].path, path) == 0) return &ctx->folders[i];
	return NULL;
}

// Adds a folder's entry: its repository (the deepest that holds it), its place below that repository, and its depth. A folder
// that cannot be detected is kept as skipped, so its manifests are skipped without a second look.
static pj_folder* add_folder(pj_context* ctx, dd_string path)
{
	pj_folder* f = &ctx->folders[ctx->folder_count++];
	memset(f, 0, sizeof *f);
	f->path = path;
	f->cmake_root = -1;
	f->skipped = true;
	f->repo = PJ_SKIPPED;

	size_t best = SIZE_MAX;
	for (size_t i = 0; i < ctx->root_count; ++i)
	{
		if (!rt_path_contains(ctx->roots[i], path)) continue;
		if (best == SIZE_MAX || ctx->roots[i].len > ctx->roots[best].len) best = i;
	}
	if (best == SIZE_MAX) return f;

	dd_string rel = ld_string_sub(path, ctx->roots[best].len, path.len - ctx->roots[best].len);
	while (rel.len > 0 && rt_path_is_separator(rel.p[0])) rel = ld_string_sub(rel, 1, rel.len - 1);
	int32_t depth = 0;
	dd_string rest = rel;
	while (rest.len > 0)
	{
		const size_t sep = find_byte(rest, '/', 0) < find_byte(rest, '\\', 0) ? find_byte(rest, '/', 0)
		                                                                      : find_byte(rest, '\\', 0);
		const dd_string name = ld_string_sub(rest, 0, sep == SIZE_MAX ? rest.len : sep);
		if (name.len > 0 && (name.p[0] == '.' || eq_ic(name, lit("node_modules")))) return f;
		++depth;
		rest = sep == SIZE_MAX ? ld_string_sub(rest, rest.len, 0) : ld_string_sub(rest, sep + 1, rest.len - sep - 1);
	}
	if (depth > (int32_t)pj_detect_depth) return f;

	f->rel = rel;
	f->repo = (uint32_t)best;
	f->depth = depth;
	f->skipped = false;
	return f;
}

// The folder of path's manifests, if it is one the detection keeps.
static bool keep_folder(const pj_folder* f)
{
	return f != NULL && !f->skipped;
}

// Whether any folder above f, nearest first, satisfies match (any_ancestor).
typedef bool (*pj_match_fn)(pj_context* ctx, pj_folder* above);

static bool any_ancestor(pj_context* ctx, const pj_folder* f, pj_match_fn match)
{
	dd_string dir = f->path;
	for (int32_t d = f->depth; d > 0; --d)
	{
		dir = rt_path_parent(dir);
		pj_folder* above = find_folder(ctx, dir);
		if (keep_folder(above) && match(ctx, above)) return true;
	}
	return false;
}

// ---- Reading the manifests (gather) ---------------------------------------------------------------------------------------------

static void gather(pj_context* ctx, dd_string manifest)
{
	const pj_manifest type = manifest_of(leaf(manifest));
	if (type == pj_none) return;
	const dd_string folder_path = rt_path_parent(manifest);
	pj_folder* f = find_folder(ctx, folder_path);
	if (f == NULL) f = add_folder(ctx, copy_text(ctx->arena, folder_path));
	if (!keep_folder(f)) return;
	++f->manifests;
	switch (type)
	{
	case pj_dd_ps1: f->dd_ps1 = true; break;
	case pj_dd_sh: f->dd_sh = true; break;
	case pj_justfile:
		// just looks for justfile before .justfile
		if (f->justfile.len == 0 || (leaf(f->justfile).len > 0 && leaf(f->justfile).p[0] == '.'))
			f->justfile = manifest;
		break;
	case pj_makefile:
		// GNU make reads GNUmakefile before Makefile
		if (f->makefile.len == 0 || eq_ic(leaf(manifest), lit("GNUmakefile"))) f->makefile = manifest;
		break;
	case pj_cmake_lists: f->cmake_lists = manifest; break;
	case pj_cmake_presets: f->cmake_presets = true; break;
	case pj_cargo_file: f->cargo = manifest; break;
	case pj_dotnet: list_push(ctx->arena, &f->dotnet, manifest); break;
	case pj_solution: list_push(ctx->arena, &f->solutions, manifest); break;
	case pj_package_json: f->package_json = manifest; break;
	case pj_pyproject: f->pyproject = manifest; break;
	case pj_setup_py: f->setup_py = manifest; break;
	case pj_none: break;
	}
}

// Orders a list by the file name, case-insensitively (the detector's by_name).
static void sort_by_name(pj_list* list)
{
	for (size_t i = 1; i < list->count; ++i)
	{
		const dd_string item = list->items[i];
		size_t j = i;
		while (j > 0 && txt_icmp(leaf(list->items[j - 1]), leaf(item)) > 0)
		{
			list->items[j] = list->items[j - 1];
			--j;
		}
		list->items[j] = item;
	}
}

static void gather_all(pj_context* ctx, const dd_string* manifests, size_t count)
{
	for (size_t i = 0; i < count; ++i) gather(ctx, manifests[i]);
	for (size_t i = 0; i < ctx->folder_count; ++i)
	{
		sort_by_name(&ctx->folders[i].dotnet);
		sort_by_name(&ctx->folders[i].solutions);
	}
}

// ---- The readers of each kind of manifest ----------------------------------------------------------------------------------------

// The name a CMakeLists.txt's project() call gives, when the file declares one.
static bool cmake_project_name(dd_string text, dd_string* name)
{
	size_t pos = 0;
	while (pos < text.len)
	{
		const dd_string line = trim(next_line(text, &pos));
		if (line.len < 8 || !eq_ic(ld_string_sub(line, 0, 7), lit("project"))) continue;
		dd_string rest = ld_string_sub(line, 7, line.len - 7);
		while (rest.len > 0 && (rest.p[0] == ' ' || rest.p[0] == '\t')) rest = ld_string_sub(rest, 1, rest.len - 1);
		if (rest.len == 0 || rest.p[0] != '(') continue;
		rest = trim(ld_string_sub(rest, 1, rest.len - 1));
		size_t end = 0;
		while (end < rest.len && !is_blank(rest.p[end]) && rest.p[end] != ')' && rest.p[end] != '#') ++end;
		dd_string found = ld_string_sub(rest, 0, end);
		if (found.len >= 2 && found.p[0] == '"' && found.p[found.len - 1] == '"')
			found = ld_string_sub(found, 1, found.len - 2);
		*name = found;
		return true;
	}
	return false;
}

static bool is_cmake_root(pj_context* ctx, pj_folder* f)
{
	if (f->cmake_root < 0)
	{
		dd_string name = none();
		const bool named = f->cmake_lists.len > 0 && cmake_project_name(read_small(ctx, f->cmake_lists), &name);
		f->cmake_root = f->cmake_presets || named ? 1 : 0;
		f->cmake_name = named ? copy_text(ctx->arena, name) : none();
	}
	return f->cmake_root == 1;
}

static bool is_cmake_root_match(pj_context* ctx, pj_folder* above)
{
	return is_cmake_root(ctx, above);
}

// The make targets a Makefile names at its lines' starts.
typedef struct pj_make
{
	bool any;
	bool run;
	bool build;
	bool all;
	bool test;
	bool check;
	bool all_first;
} pj_make;

static pj_make read_make_targets(dd_string text)
{
	pj_make t = {0};
	bool in_define = false;
	size_t pos = 0;
	while (pos < text.len)
	{
		const dd_string line = next_line(text, &pos);
		const dd_string trimmed = trim(line);
		if (in_define)
		{
			in_define = !starts(trimmed, lit("endef"));
			continue;
		}
		if (starts(trimmed, lit("define ")) || eq(trimmed, lit("define")))
		{
			in_define = true;
			continue;
		}
		if (line.len == 0 || is_blank(line.p[0]) || line.p[0] == '#') continue;
		const size_t colon = find_byte(line, ':', 0);
		if (colon == SIZE_MAX || starts(ld_string_sub(line, colon, line.len - colon), lit(":=")) ||
		    starts(ld_string_sub(line, colon, line.len - colon), lit("::=")))
			continue;
		const dd_string targets = ld_string_sub(line, 0, colon);
		if (find_byte(targets, '=', 0) != SIZE_MAX) continue;
		for (size_t i = 0; i < targets.len;)
		{
			while (i < targets.len && is_blank(targets.p[i])) ++i;
			const size_t start = i;
			while (i < targets.len && !is_blank(targets.p[i])) ++i;
			const dd_string name = ld_string_sub(targets, start, i - start);
			if (name.len == 0 || name.p[0] == '.' || find_byte(name, '%', 0) != SIZE_MAX ||
			    find_byte(name, '$', 0) != SIZE_MAX)
				continue;
			if (!t.any) t.all_first = eq(name, lit("all"));
			t.any = true;
			if (eq(name, lit("run"))) t.run = true;
			else if (eq(name, lit("build"))) t.build = true;
			else if (eq(name, lit("all"))) t.all = true;
			else if (eq(name, lit("test"))) t.test = true;
			else if (eq(name, lit("check"))) t.check = true;
		}
	}
	return t;
}

static bool is_just_name(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

// A just recipe: `name params...:` or `@name:` at a line's start, or an alias to one; `name := value` is a variable.
static bool has_just_recipe(dd_string text, dd_string recipe)
{
	size_t pos = 0;
	while (pos < text.len)
	{
		dd_string line = next_line(text, &pos);
		if (starts(line, lit("alias ")) || starts(line, lit("alias\t")))
		{
			const dd_string alias = trim(ld_string_sub(line, 6, line.len - 6));
			if (starts(alias, recipe) &&
			    starts(trim(ld_string_sub(alias, recipe.len, alias.len - recipe.len)), lit(":=")))
				return true;
			continue;
		}
		if (line.len > 0 && line.p[0] == '@') line = ld_string_sub(line, 1, line.len - 1);
		if (!starts(line, recipe)) continue;
		const dd_string rest = ld_string_sub(line, recipe.len, line.len - recipe.len);
		if (rest.len > 0 && is_just_name(rest.p[0])) continue;
		uint8_t quote = 0;
		for (size_t i = 0; i < rest.len; ++i)
		{
			const uint8_t c = rest.p[i];
			if (quote != 0)
			{
				if (c == quote) quote = 0;
			}
			else if (c == '"' || c == '\'') quote = c;
			else if (c == '#') break;
			else if (c == ':') return i + 1 >= rest.len || rest.p[i + 1] != '=';
		}
	}
	return false;
}

// The package name, the bin targets and the flags projects.cpp reads from a Cargo.toml.
static void cargo_bin_add(pj_context* ctx, pj_cargo* m)
{
	if (m->bin_count == m->bin_cap)
	{
		const size_t cap = m->bin_cap == 0 ? 4 : m->bin_cap * 2;
		pj_bin* grown = dd_arena_grow(ctx->arena, m->bins, m->bin_cap * sizeof(pj_bin), cap * sizeof(pj_bin),
		                              _Alignof(pj_bin));
		if (grown == NULL) return;
		m->bins = grown;
		m->bin_cap = cap;
	}
	memset(&m->bins[m->bin_count], 0, sizeof(pj_bin));
	++m->bin_count;
}

static dd_string relative_path_text(pj_context* ctx, dd_string path)
{
	uint8_t* copy = dd_arena_alloc_uninit(ctx->arena, path.len == 0 ? 1 : path.len, 1);
	if (copy == NULL) return none();
	for (size_t i = 0; i < path.len; ++i) copy[i] = path.p[i] == '\\' ? '/' : path.p[i];
	dd_string text = ld_string_make(copy, path.len);
	while (starts(text, lit("./"))) text = ld_string_sub(text, 2, text.len - 2);
	while (text.len > 0 && text.p[text.len - 1] == '/') text.len -= 1;
	return text;
}

typedef struct pj_cargo_reader
{
	pj_context* ctx;
	pj_cargo* m;
} pj_cargo_reader;

static void cargo_exclude(void* ctx, dd_string text, size_t offset)
{
	(void)offset;
	pj_cargo_reader* r = ctx;
	list_push(r->ctx->arena, &r->m->exclude, relative_path_text(r->ctx, text));
}

static void cargo_entry(void* ctx, const rt_toml_entry* e)
{
	pj_cargo_reader* r = ctx;
	pj_cargo* m = r->m;
	if (e->key.len == 0)
	{
		if (eq(e->table, lit("package"))) m->package = true;
		else if (eq(e->table, lit("workspace")) || starts(e->table, lit("workspace."))) m->workspace = true;
		else if (e->array_table && eq(e->table, lit("bin"))) cargo_bin_add(r->ctx, m);
		return;
	}
	if (eq(e->table, lit("package")) && eq(e->key, lit("name"))) m->name = rt_deps_toml_string(e->value);
	else if (eq(e->table, lit("package")) && eq(e->key, lit("default-run")))
		m->default_run = rt_deps_toml_string(e->value);
	else if (eq(e->table, lit("workspace")) && eq(e->key, lit("exclude")))
		rt_deps_toml_strings(e->value, cargo_exclude, r);
	else if (e->array_table && eq(e->table, lit("bin")) && m->bin_count > 0 && eq(e->key, lit("name")))
		m->bins[m->bin_count - 1].name = rt_deps_toml_string(e->value);
	else if (e->array_table && eq(e->table, lit("bin")) && m->bin_count > 0 && eq(e->key, lit("path")))
		m->bins[m->bin_count - 1].path = relative_path_text(r->ctx, rt_deps_toml_string(e->value));
}

static pj_cargo* cargo_of(pj_context* ctx, pj_folder* f)
{
	if (!f->cargo_loaded)
	{
		f->cargo_loaded = true;
		memset(&f->cargo_info, 0, sizeof f->cargo_info);
		pj_cargo_reader reader = {ctx, &f->cargo_info};
		rt_deps_read_toml(read_small(ctx, f->cargo), cargo_entry, &reader);
	}
	return &f->cargo_info;
}

static bool in_cargo_workspace_match(pj_context* ctx, pj_folder* f, pj_folder* above)
{
	if (above->cargo.len == 0 || !cargo_of(ctx, above)->workspace) return false;
	dd_string rel = ld_string_sub(f->rel, 0, f->rel.len);
	const size_t skip = above->rel.len < rel.len ? above->rel.len : rel.len;
	rel = ld_string_sub(rel, skip, rel.len - skip);
	while (rel.len > 0 && rt_path_is_separator(rel.p[0])) rel = ld_string_sub(rel, 1, rel.len - 1);
	uint8_t* copy = dd_arena_alloc_uninit(ctx->arena, rel.len == 0 ? 1 : rel.len, 1);
	if (copy == NULL) return false;
	for (size_t i = 0; i < rel.len; ++i) copy[i] = rel.p[i] == '\\' ? '/' : rel.p[i];
	rel = ld_string_make(copy, rel.len);
	const pj_cargo* m = cargo_of(ctx, above);
	for (size_t i = 0; i < m->exclude.count; ++i)
	{
		const dd_string excluded = m->exclude.items[i];
		if (eq(rel, excluded)) return false;
		if (starts(rel, excluded) && rel.len > excluded.len && rel.p[excluded.len] == '/') return false;
	}
	return true;
}

// A package below a [workspace] is one of its members unless the workspace excludes it.
static bool in_cargo_workspace(pj_context* ctx, pj_folder* f)
{
	dd_string dir = f->path;
	for (int32_t d = f->depth; d > 0; --d)
	{
		dir = rt_path_parent(dir);
		pj_folder* above = find_folder(ctx, dir);
		if (keep_folder(above) && in_cargo_workspace_match(ctx, f, above)) return true;
	}
	return false;
}

static bool contains_ic_text(dd_string text, dd_string what)
{
	return contains_ic(text, what);
}

// Whether a .NET project is a test project, from its name or its SDK.
static bool is_test_project(dd_string text, dd_string stem)
{
	return ends(stem, lit("Tests")) || ends(stem, lit("Test")) ||
	       contains_ic_text(text, lit("Microsoft.NET.Test.Sdk")) || contains_ic_text(text, lit("<IsTestProject>true"));
}

// Exe or WinExe for a project that runs: its OutputType says so, or its SDK makes it one by default.
static dd_string runnable_output(dd_string text)
{
	const size_t open = find_text(text, lit("<OutputType>"), 0);
	if (open != SIZE_MAX)
	{
		const size_t from = open + 12;
		const size_t close = find_byte(text, '<', from);
		const dd_string type = trim(ld_string_sub(text, from, (close == SIZE_MAX ? text.len : close) - from));
		if (eq_ic(type, lit("Exe"))) return lit("Exe");
		if (eq_ic(type, lit("WinExe"))) return lit("WinExe");
		return none();
	}
	if (contains_ic_text(text, lit("Microsoft.NET.Sdk.Web")) ||
	    contains_ic_text(text, lit("Microsoft.NET.Sdk.Worker")) ||
	    contains_ic_text(text, lit("Microsoft.NET.Sdk.BlazorWebAssembly")))
		return lit("Exe");
	return none();
}

// The module python -m runs for a distribution: its name with - and . as _, or nothing for a name no module has.
static dd_string module_of(dd_arena* arena, dd_string name)
{
	pj_text out = {arena, NULL, 0, 0};
	for (size_t i = 0; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
		if (c == '-' || c == '.') text_add(&out, lit("_"));
		else if (alnum || c == '_') text_add(&out, ld_string_sub(name, i, 1));
		else return none();
	}
	return text_done(&out);
}

// The name of a pyproject.toml's project or poetry table.
static void python_entry(void* ctx, const rt_toml_entry* e)
{
	dd_string* name = ctx;
	if (name->len == 0 && eq(e->key, lit("name")) && (eq(e->table, lit("project")) || eq(e->table, lit("tool.poetry"))))
		*name = rt_deps_toml_string(e->value);
}

// setup(name="x", ...) where the name is written as a string.
static dd_string setup_py_name(dd_string text)
{
	const size_t call = find_text(text, lit("setup("), 0);
	size_t at = find_text(text, lit("name"), call == SIZE_MAX ? 0 : call);
	while (at != SIZE_MAX)
	{
		const bool word_start = at == 0 || !((text.p[at - 1] >= 'a' && text.p[at - 1] <= 'z') ||
		                                     (text.p[at - 1] >= 'A' && text.p[at - 1] <= 'Z') ||
		                                     (text.p[at - 1] >= '0' && text.p[at - 1] <= '9') || text.p[at - 1] == '_');
		if (word_start)
		{
			size_t i = at + 4;
			while (i < text.len && is_blank(text.p[i])) ++i;
			if (i < text.len && text.p[i] == '=')
			{
				++i;
				while (i < text.len && is_blank(text.p[i])) ++i;
				if (i < text.len && (text.p[i] == '"' || text.p[i] == '\''))
				{
					const size_t close = find_byte(text, text.p[i], i + 1);
					if (close == SIZE_MAX) return none();
					return ld_string_sub(text, i + 1, close - i - 1);
				}
			}
		}
		at = find_text(text, lit("name"), at + 4);
	}
	return none();
}

// projects.cpp's script_command: npm runs its own start and test, and other scripts through run; bun runs through run too.
static dd_string script_command(dd_arena* arena, dd_string manager, dd_string script)
{
	pj_text out = {arena, NULL, 0, 0};
	if (eq(manager, lit("npm")))
	{
		const bool own = eq(script, lit("start")) || eq(script, lit("test"));
		text_add(&out, lit("npm "));
		if (!own) text_add(&out, lit("run "));
		text_add(&out, script);
		return text_done(&out);
	}
	if (eq(manager, lit("bun")))
	{
		text_add(&out, lit("bun run "));
		text_add(&out, script);
		return text_done(&out);
	}
	text_add(&out, manager);
	text_add(&out, lit(" "));
	text_add(&out, script);
	return text_done(&out);
}

// The lockfile beside a folder names the package manager that installs it.
static dd_string lockfile_manager(pj_context* ctx, dd_string dir)
{
	if (rt_cmake_path_exists(join(ctx->arena, dir, lit("pnpm-lock.yaml")))) return lit("pnpm");
	if (rt_cmake_path_exists(join(ctx->arena, dir, lit("yarn.lock")))) return lit("yarn");
	if (rt_cmake_path_exists(join(ctx->arena, dir, lit("bun.lockb"))) ||
	    rt_cmake_path_exists(join(ctx->arena, dir, lit("bun.lock"))))
		return lit("bun");
	if (rt_cmake_path_exists(join(ctx->arena, dir, lit("package-lock.json")))) return lit("npm");
	return none();
}

// The lockfile beside it, then packageManager, then a lockfile above it, else npm.
static dd_string package_manager(pj_context* ctx, pj_folder* f, txt_json_node package, const txt_json* doc)
{
	const dd_string beside = lockfile_manager(ctx, f->path);
	if (beside.len > 0) return beside;
	const dd_string declared = rt_json_text(doc, rt_json_member(doc, package, lit("packageManager")));
	static const char* const managers[] = {"pnpm", "yarn", "bun", "npm"};
	for (size_t i = 0; i < 4; ++i)
	{
		const dd_string manager = lit(managers[i]);
		if (starts(declared, manager) && declared.len > manager.len && declared.p[manager.len] == '@') return manager;
	}
	dd_string dir = f->path;
	for (int32_t d = f->depth; d > 0; --d)
	{
		dir = rt_path_parent(dir);
		const dd_string above = lockfile_manager(ctx, dir);
		if (above.len > 0) return above;
	}
	return lit("npm");
}

// ---- The project draft ---------------------------------------------------------------------------------------------------------

// The shell's quoting of a file's name, for the .NET commands.
static dd_string file_arg(pj_context* ctx, dd_string path)
{
	return quote(ctx->arena, ctx->powershell, leaf(path));
}

// One line naming the kind and its commands: "just · run, build, test".
static dd_string describe(pj_context* ctx, dd_string kind, const rt_project* p)
{
	pj_text out = {ctx->arena, NULL, 0, 0};
	text_add(&out, kind);
	bool first = true;
	static const char* const names[] = {"run", "build", "test"};
	static const rt_project_action actions[] = {RT_PROJECT_RUN, RT_PROJECT_BUILD, RT_PROJECT_TEST};
	for (size_t i = 0; i < 3; ++i)
	{
		if (p->commands[actions[i]].len == 0) continue;
		text_add(&out, first ? lit(" \xC2\xB7 ") : lit(", "));
		text_add(&out, lit(names[i]));
		first = false;
	}
	return text_done(&out);
}

static bool try_dd(pj_context* ctx, pj_folder* f, rt_project* p)
{
	if (ctx->powershell ? !f->dd_ps1 : !f->dd_sh) return false;
	const dd_string script = ctx->powershell ? lit("& .\\dd.ps1") : lit("./dd");
	p->kind = RT_PROJECT_DD;
	p->detail = lit("dd");
	pj_text run = {ctx->arena, NULL, 0, 0};
	text_add(&run, script);
	text_add(&run, lit(" run"));
	p->commands[RT_PROJECT_RUN] = text_done(&run);
	pj_text build = {ctx->arena, NULL, 0, 0};
	text_add(&build, script);
	text_add(&build, lit(" build"));
	p->commands[RT_PROJECT_BUILD] = text_done(&build);
	pj_text test = {ctx->arena, NULL, 0, 0};
	text_add(&test, script);
	text_add(&test, lit(" test"));
	p->commands[RT_PROJECT_TEST] = text_done(&test);
	return true;
}

static bool try_just(pj_context* ctx, pj_folder* f, rt_project* p)
{
	if (f->justfile.len == 0) return false;
	const dd_string text = read_small(ctx, f->justfile);
	p->kind = RT_PROJECT_JUST;
	if (has_just_recipe(text, lit("run"))) p->commands[RT_PROJECT_RUN] = lit("just run");
	if (has_just_recipe(text, lit("build"))) p->commands[RT_PROJECT_BUILD] = lit("just build");
	if (has_just_recipe(text, lit("test"))) p->commands[RT_PROJECT_TEST] = lit("just test");
	p->detail = describe(ctx, lit("just"), p);
	return true;
}

static bool try_make(pj_context* ctx, pj_folder* f, rt_project* p)
{
	if (f->makefile.len == 0) return false;
	dd_string dir = f->path;
	for (int32_t d = f->depth; d > 0; --d)
	{
		dir = rt_path_parent(dir);
		const pj_folder* above = find_folder(ctx, dir);
		if (keep_folder(above) && above->makefile.len > 0) return false;
	}
	const pj_make t = read_make_targets(read_small(ctx, f->makefile));
	p->kind = RT_PROJECT_MAKE;
	if (t.run) p->commands[RT_PROJECT_RUN] = lit("make run");
	if (t.build) p->commands[RT_PROJECT_BUILD] = lit("make build");
	else if (t.all && !t.all_first) p->commands[RT_PROJECT_BUILD] = lit("make all");
	else if (t.any) p->commands[RT_PROJECT_BUILD] = lit("make");
	if (t.test) p->commands[RT_PROJECT_TEST] = lit("make test");
	else if (t.check) p->commands[RT_PROJECT_TEST] = lit("make check");
	p->detail = describe(ctx, lit("make"), p);
	return true;
}

static bool cmake_root_match(pj_context* ctx, pj_folder* above)
{
	return is_cmake_root_match(ctx, above);
}

static dd_string host_name(pj_context* ctx)
{
	return ctx->host;
}

static bool try_cmake(pj_context* ctx, pj_folder* f, rt_project* p)
{
	// One below a CMake project is its add_subdirectory, built with it.
	if (!is_cmake_root(ctx, f) || any_ancestor(ctx, f, cmake_root_match)) return false;

	rt_cmake_project proj;
	memset(&proj, 0, sizeof proj);
	if (rt_cmake_read(f->path, ctx->arena, &proj) != DD_OK) return false;
	if (f->cmake_name.len > 0)
	{
		p->name = f->cmake_name;
		proj.name = f->cmake_name;
	}
	p->kind = RT_PROJECT_CMAKE;
	const rt_cmake_configure* cfg = rt_cmake_default_configure(&proj);
	if (cfg == NULL)
	{
		pj_text d = {ctx->arena, NULL, 0, 0};
		text_add(&d, lit("CMake \xC2\xB7 no preset for "));
		text_add(&d, host_name(ctx));
		p->detail = text_done(&d);
		return true;
	}

	const bool ps = ctx->powershell;
	const rt_cmake_build* build = rt_cmake_build_for(&proj, cfg->name);
	const rt_cmake_test* test = rt_cmake_test_for(&proj, cfg->name);
	const dd_string binary = cfg->binary_dir;
	const bool configured = rt_cmake_path_exists(join(ctx->arena, binary, lit("CMakeCache.txt")));

	// Commands run in the project's folder, so a build folder inside it is named from there.
	dd_string bin_text = binary;
	if (bin_text.len > f->path.len && rt_path_contains(f->path, bin_text))
	{
		bin_text = ld_string_sub(bin_text, f->path.len, bin_text.len - f->path.len);
		while (bin_text.len > 0 && rt_path_is_separator(bin_text.p[0]))
			bin_text = ld_string_sub(bin_text, 1, bin_text.len - 1);
	}
	const dd_string bin = word(ctx->arena, ps, bin_text);
	dd_string configuration = build != NULL ? build->configuration : none();
	if (configuration.len == 0) configuration = cfg->build_type;
	// Without a preset, a multi-config generator is told which configuration to build and test.
	dd_string configure = none();
	if (!configured && cfg->synthetic)
	{
		pj_text c = {ctx->arena, NULL, 0, 0};
		text_add(&c, lit("cmake -S . -B "));
		text_add(&c, bin);
		text_add(&c, lit(" "));
		pj_text definition = {ctx->arena, NULL, 0, 0};
		text_add(&definition, lit("-DCMAKE_BUILD_TYPE="));
		text_add(&definition, cfg->build_type);
		text_add(&c, word(ctx->arena, ps, text_done(&definition)));
		configure = text_done(&c);
	}
	else if (!configured)
	{
		pj_text c = {ctx->arena, NULL, 0, 0};
		text_add(&c, lit("cmake --preset "));
		text_add(&c, word(ctx->arena, ps, cfg->name));
		configure = text_done(&c);
	}

	dd_string build_step = none();
	{
		pj_text b = {ctx->arena, NULL, 0, 0};
		if (build != NULL && !build->synthetic)
		{
			text_add(&b, lit("cmake --build --preset "));
			text_add(&b, word(ctx->arena, ps, build->name));
		}
		else
		{
			text_add(&b, lit("cmake --build "));
			text_add(&b, bin);
			if (configuration.len > 0)
			{
				text_add(&b, lit(" --config "));
				text_add(&b, word(ctx->arena, ps, configuration));
			}
		}
		build_step = text_done(&b);
	}
	dd_string test_step = none();
	{
		pj_text t = {ctx->arena, NULL, 0, 0};
		if (test != NULL && !test->synthetic)
		{
			text_add(&t, lit("ctest --preset "));
			text_add(&t, word(ctx->arena, ps, test->name));
		}
		else
		{
			text_add(&t, lit("ctest --test-dir "));
			text_add(&t, bin);
			if (configuration.len > 0)
			{
				text_add(&t, lit(" -C "));
				text_add(&t, word(ctx->arena, ps, configuration));
			}
		}
		test_step = text_done(&t);
	}

	// What a configure wrote: the File API targets of the build folder, for the Run that launches the executable.
	const rt_cmake_target* targets = NULL;
	size_t target_count = 0;
	(void)rt_cmake_read_targets(binary, configuration, ctx->arena, &targets, &target_count);
	const rt_cmake_target* target = rt_cmake_default_run_target(targets, target_count, proj.name);
	dd_string launch = none();
	if (target != NULL && !rt_cmake_looks_like_test(target->name))
	{
		pj_text l = {ctx->arena, NULL, 0, 0};
		if (ps) text_add(&l, lit("& "));
		text_add(&l, quote(ctx->arena, ps, target->artifact_path));
		launch = text_done(&l);
	}
	else
	{
		pj_text l = {ctx->arena, NULL, 0, 0};
		text_add(&l, lit(ps ? "Write-Host " : "echo "));
		text_add(
			&l,
			quote(
				ctx->arena, ps,
				lit("Built. The executable is not known until CMake has configured the project: Run again to launch it.")));
		launch = text_done(&l);
	}

	pj_text d = {ctx->arena, NULL, 0, 0};
	text_add(&d, lit("CMake \xC2\xB7 "));
	text_add(&d, cfg->display_name.len > 0 ? cfg->display_name : cfg->name);
	p->detail = text_done(&d);

	const dd_string build_steps[] = {configure, build_step};
	const dd_string test_steps[] = {configure, build_step, test_step};
	const dd_string run_steps[] = {configure, build_step, launch};
	p->commands[RT_PROJECT_BUILD] = chain(ctx->arena, ps, build_steps, 2);
	p->commands[RT_PROJECT_TEST] = chain(ctx->arena, ps, test_steps, 3);
	p->commands[RT_PROJECT_RUN] = chain(ctx->arena, ps, run_steps, 3);

	p->needs_msvc = eq_ic(ctx->host, lit("Windows")) && !cfg->multi_config;
	if (p->needs_msvc)
	{
		const dd_string comp = cfg->cxx_compiler.len > 0 ? cfg->cxx_compiler : cfg->c_compiler;
		if (comp.len > 0 &&
		    (contains_ic(comp, lit("gcc")) || contains_ic(comp, lit("g++")) || contains_ic(comp, lit("mingw"))))
			p->needs_msvc = false;
	}
	if (p->needs_msvc)
	{
		dd_string arch = cfg->architecture.len > 0 ? lower_ascii(ctx->arena, cfg->architecture) : host_arch();
		p->msvc_arch = arch.len > 0 ? arch : lit("x64");
	}
	return true;
}

static bool try_cargo(pj_context* ctx, pj_folder* f, rt_project* p)
{
	if (f->cargo.len == 0) return false;
	const pj_cargo* m = cargo_of(ctx, f);
	if (!m->package && !m->workspace) return false;

	p->kind = RT_PROJECT_CARGO;
	const dd_string whole = m->workspace ? lit(" --workspace") : none();
	{
		pj_text b = {ctx->arena, NULL, 0, 0};
		text_add(&b, lit("cargo build"));
		text_add(&b, whole);
		p->commands[RT_PROJECT_BUILD] = text_done(&b);
		pj_text t = {ctx->arena, NULL, 0, 0};
		text_add(&t, lit("cargo test"));
		text_add(&t, whole);
		p->commands[RT_PROJECT_TEST] = text_done(&t);
	}
	const dd_string label = m->workspace ? lit("Cargo workspace") : lit("Cargo");
	if (!m->package)
	{
		p->detail = label;
		return true;
	}
	if (m->name.len > 0) p->name = m->name;

	// A [[bin]] at src/main.rs names the binary Cargo would otherwise find there by itself.
	bool main_named = false;
	for (size_t i = 0; i < m->bin_count; ++i)
		if (eq(m->bins[i].path, lit("src/main.rs")) || (m->bins[i].path.len == 0 && eq(m->bins[i].name, m->name)))
			main_named = true;
	const bool implicit_main = !main_named &&
	                           rt_cmake_path_exists(
								   join(ctx->arena, join(ctx->arena, f->path, lit("src")), lit("main.rs")));
	const size_t binaries = m->bin_count + (implicit_main ? 1 : 0);
	if (binaries == 0)
	{
		// A library in a workspace is built and tested with it.
		if (in_cargo_workspace(ctx, f)) return false;
		pj_text d = {ctx->arena, NULL, 0, 0};
		text_add(&d, label);
		text_add(&d, lit(" \xC2\xB7 library"));
		p->detail = text_done(&d);
		return true;
	}
	// cargo run asks which binary to run when there are several and none is the default.
	if (binaries == 1 || m->default_run.len > 0)
	{
		p->commands[RT_PROJECT_RUN] = lit("cargo run");
	}
	else
	{
		pj_text r = {ctx->arena, NULL, 0, 0};
		text_add(&r, lit("cargo run --bin "));
		text_add(&r, word(ctx->arena, ctx->powershell, implicit_main ? m->name : m->bins[0].name));
		p->commands[RT_PROJECT_RUN] = text_done(&r);
	}
	pj_text d = {ctx->arena, NULL, 0, 0};
	text_add(&d, label);
	text_add(&d, lit(" \xC2\xB7 binary"));
	p->detail = text_done(&d);
	return true;
}

static bool try_dotnet(pj_context* ctx, pj_folder* f, rt_project* p)
{
	if (f->solutions.count == 0 && f->dotnet.count == 0) return false;

	dd_string exe = none();
	dd_string tests = none();
	dd_string exe_type = none();
	for (size_t i = 0; i < f->dotnet.count; ++i)
	{
		const dd_string path = f->dotnet.items[i];
		const dd_string text = read_small(ctx, path);
		const dd_string stem = rt_path_extension(leaf(path)).len > 0
		                           ? ld_string_sub(leaf(path), 0, leaf(path).len - rt_path_extension(leaf(path)).len)
		                           : leaf(path);
		if (is_test_project(text, stem))
		{
			if (tests.len == 0) tests = path;
		}
		else
		{
			const dd_string type = runnable_output(text);
			if (type.len > 0 && exe.len == 0)
			{
				exe = path;
				exe_type = type;
			}
		}
	}

	if (exe.len > 0)
	{
		pj_text r = {ctx->arena, NULL, 0, 0};
		text_add(&r, lit("dotnet run --project "));
		text_add(&r, file_arg(ctx, exe));
		p->commands[RT_PROJECT_RUN] = text_done(&r);
	}
	if (f->solutions.count > 0)
	{
		// The solution builds and tests everything in it; a runnable project beside it gives Run.
		const dd_string solution = f->solutions.items[0];
		const dd_string stem = ld_string_sub(leaf(solution), 0,
		                                     leaf(solution).len - rt_path_extension(leaf(solution)).len);
		p->name = stem;
		{
			pj_text b = {ctx->arena, NULL, 0, 0};
			text_add(&b, lit("dotnet build "));
			text_add(&b, file_arg(ctx, solution));
			p->commands[RT_PROJECT_BUILD] = text_done(&b);
			pj_text t = {ctx->arena, NULL, 0, 0};
			text_add(&t, lit("dotnet test "));
			text_add(&t, file_arg(ctx, solution));
			p->commands[RT_PROJECT_TEST] = text_done(&t);
		}
		p->detail = lit(".NET \xC2\xB7 solution");
	}
	else if (exe.len > 0 || tests.len > 0)
	{
		const dd_string primary = exe.len > 0 ? exe : tests;
		const size_t ext = rt_path_extension(leaf(primary)).len;
		p->name = ld_string_sub(leaf(primary), 0, leaf(primary).len - ext);
		{
			pj_text b = {ctx->arena, NULL, 0, 0};
			text_add(&b, lit("dotnet build "));
			text_add(&b, file_arg(ctx, primary));
			p->commands[RT_PROJECT_BUILD] = text_done(&b);
		}
		if (tests.len > 0)
		{
			pj_text t = {ctx->arena, NULL, 0, 0};
			text_add(&t, lit("dotnet test "));
			text_add(&t, file_arg(ctx, tests));
			p->commands[RT_PROJECT_TEST] = text_done(&t);
		}
		if (exe.len > 0)
		{
			pj_text d = {ctx->arena, NULL, 0, 0};
			text_add(&d, lit(".NET \xC2\xB7 "));
			text_add(&d, exe_type);
			p->detail = text_done(&d);
		}
		else p->detail = lit(".NET \xC2\xB7 tests");
	}
	else if (f->depth == 0 && f->manifests == 1)
	{
		// A library is listed only where it is all a repository holds at its root.
		const dd_string library = f->dotnet.items[0];
		const size_t ext = rt_path_extension(leaf(library)).len;
		p->name = ld_string_sub(leaf(library), 0, leaf(library).len - ext);
		pj_text b = {ctx->arena, NULL, 0, 0};
		text_add(&b, lit("dotnet build "));
		text_add(&b, file_arg(ctx, library));
		p->commands[RT_PROJECT_BUILD] = text_done(&b);
		p->detail = lit(".NET \xC2\xB7 library");
	}
	else
	{
		return false;
	}
	p->kind = RT_PROJECT_DOTNET;
	return true;
}

static bool try_node(pj_context* ctx, pj_folder* f, rt_project* p)
{
	if (f->package_json.len == 0) return false;
	dd_string raw = read_small(ctx, f->package_json);
	if (raw.len >= 3 && raw.p[0] == 0xEF && raw.p[1] == 0xBB && raw.p[2] == 0xBF)
		raw = ld_string_sub(raw, 3, raw.len - 3);
	const txt_json* doc = NULL;
	dd_error error = {0};
	if (raw.len == 0 || rt_json_parse(raw, ctx->arena, &doc, &error) != DD_OK) return false;
	const txt_json_node root = txt_json_root(doc);
	if (!rt_json_is(doc, root, TXT_JSON_OBJECT))
	{
		rt_json_free(doc);
		return false;
	}

	const dd_string name = rt_json_text(doc, rt_json_member(doc, root, lit("name")));
	if (name.len > 0) p->name = copy_text(ctx->arena, name);
	const dd_string manager = copy_text(ctx->arena, package_manager(ctx, f, root, doc));
	const txt_json_node scripts = rt_json_member(doc, root, lit("scripts"));
	p->kind = RT_PROJECT_NODE;
	{
		pj_text d = {ctx->arena, NULL, 0, 0};
		text_add(&d, lit("Node \xC2\xB7 "));
		text_add(&d, manager);
		p->detail = text_done(&d);
	}
	if (rt_json_text(doc, rt_json_member(doc, scripts, lit("dev"))).len > 0)
		p->commands[RT_PROJECT_RUN] = script_command(ctx->arena, manager, lit("dev"));
	else if (rt_json_text(doc, rt_json_member(doc, scripts, lit("start"))).len > 0)
		p->commands[RT_PROJECT_RUN] = script_command(ctx->arena, manager, lit("start"));
	if (rt_json_text(doc, rt_json_member(doc, scripts, lit("build"))).len > 0)
		p->commands[RT_PROJECT_BUILD] = script_command(ctx->arena, manager, lit("build"));
	// npm init writes a test script that only fails.
	const dd_string test = rt_json_text(doc, rt_json_member(doc, scripts, lit("test")));
	if (test.len > 0 && find_text(test, lit("no test specified"), 0) == SIZE_MAX)
		p->commands[RT_PROJECT_TEST] = script_command(ctx->arena, manager, lit("test"));
	rt_json_free(doc);
	return true;
}

static bool try_python(pj_context* ctx, pj_folder* f, rt_project* p)
{
	if (f->pyproject.len == 0 && f->setup_py.len == 0) return false;

	dd_string name = none();
	bool pytest = false;
	if (f->pyproject.len > 0)
	{
		const dd_string text = read_small(ctx, f->pyproject);
		rt_deps_read_toml(text, python_entry, &name);
		pytest = contains_ic(text, lit("pytest"));
	}
	if (name.len == 0 && f->setup_py.len > 0) name = setup_py_name(read_small(ctx, f->setup_py));
	if (name.len > 0) p->name = copy_text(ctx->arena, name);

	p->kind = RT_PROJECT_PYTHON;
	p->detail = lit("Python");
	// A distribution's module is its name as written, or that in lower case.
	const dd_string module = module_of(ctx->arena, p->name);
	dd_string lower = lower_ascii(ctx->arena, module);
	if (eq(lower, module)) lower = none();
	const dd_string candidates[] = {module, lower};
	for (size_t i = 0; i < 2; ++i)
	{
		const dd_string candidate = candidates[i];
		if (candidate.len == 0) continue;
		const dd_string main_module = join(ctx->arena, join(ctx->arena, f->path, candidate), lit("__main__.py"));
		const dd_string src_module = join(ctx->arena,
		                                  join(ctx->arena, join(ctx->arena, f->path, lit("src")), candidate),
		                                  lit("__main__.py"));
		if (rt_cmake_path_exists(main_module) || rt_cmake_path_exists(src_module))
		{
			pj_text r = {ctx->arena, NULL, 0, 0};
			text_add(&r, lit("python -m "));
			text_add(&r, candidate);
			p->commands[RT_PROJECT_RUN] = text_done(&r);
			pj_text d = {ctx->arena, NULL, 0, 0};
			text_add(&d, lit("Python \xC2\xB7 module"));
			p->detail = text_done(&d);
			break;
		}
	}
	static const char* const scripts[] = {"main.py", "app.py"};
	for (size_t i = 0; i < 2; ++i)
	{
		if (p->commands[RT_PROJECT_RUN].len > 0) break;
		const dd_string script = lit(scripts[i]);
		if (rt_cmake_path_exists(join(ctx->arena, f->path, script)))
		{
			pj_text r = {ctx->arena, NULL, 0, 0};
			text_add(&r, lit("python "));
			text_add(&r, script);
			p->commands[RT_PROJECT_RUN] = text_done(&r);
			pj_text d = {ctx->arena, NULL, 0, 0};
			text_add(&d, lit("Python \xC2\xB7 "));
			text_add(&d, script);
			p->detail = text_done(&d);
		}
	}
	if (pytest || rt_cmake_path_exists(join(ctx->arena, f->path, lit("tests"))))
		p->commands[RT_PROJECT_TEST] = lit("python -m pytest");
	return true;
}

// projects.cpp's detect_folder: the first kind with something to run wins, and a repository's root keeps the first that applies.
static bool detect_folder(pj_context* ctx, pj_folder* f, rt_project* out)
{
	rt_project base;
	memset(&base, 0, sizeof base);
	base.folder = f->path;
	base.name = leaf(f->path);
	base.depth = f->depth;
	if (f->repo < ctx->root_count) base.repository = ctx->names[f->repo];

	typedef bool (*attempt_fn)(pj_context*, pj_folder*, rt_project*);
	static const attempt_fn attempts[pj_attempts] = {try_dd,    try_just,   try_make, try_cmake,
	                                                 try_cargo, try_dotnet, try_node, try_python};
	bool has_fallback = false;
	rt_project fallback;
	memset(&fallback, 0, sizeof fallback);
	for (size_t i = 0; i < pj_attempts; ++i)
	{
		rt_project p = base;
		if (!attempts[i](ctx, f, &p)) continue;
		if (p.commands[RT_PROJECT_RUN].len > 0 || p.commands[RT_PROJECT_BUILD].len > 0 ||
		    p.commands[RT_PROJECT_TEST].len > 0)
		{
			*out = p;
			return true;
		}
		if (!has_fallback && f->depth == 0)
		{
			fallback = p;
			has_fallback = true;
		}
	}
	if (has_fallback) *out = fallback;
	return has_fallback;
}

// Paths below a repository in display order, by folder, so that a folder's subfolders follow it.
static bool path_before(dd_string a, dd_string b)
{
	for (;;)
	{
		if (a.len == 0 || b.len == 0) return a.len == 0 && b.len > 0;
		const size_t end_a = find_byte(a, '/', 0) < find_byte(a, '\\', 0) ? find_byte(a, '/', 0)
		                                                                  : find_byte(a, '\\', 0);
		const size_t end_b = find_byte(b, '/', 0) < find_byte(b, '\\', 0) ? find_byte(b, '/', 0)
		                                                                  : find_byte(b, '\\', 0);
		const dd_string part_a = ld_string_sub(a, 0, end_a == SIZE_MAX ? a.len : end_a);
		const dd_string part_b = ld_string_sub(b, 0, end_b == SIZE_MAX ? b.len : end_b);
		const int32_t c = txt_icmp(part_a, part_b);
		if (c != 0) return c < 0;
		a = end_a == SIZE_MAX ? none() : ld_string_sub(a, end_a + 1, a.len - end_a - 1);
		b = end_b == SIZE_MAX ? none() : ld_string_sub(b, end_b + 1, b.len - end_b - 1);
	}
}

// The detection: every kept folder, in display order, with its project when one applies.
static bool folder_before(const pj_folder* a, const pj_folder* b)
{
	return a->repo != b->repo ? a->repo < b->repo : path_before(a->rel, b->rel);
}

static void detect_all(pj_context* ctx, rt_project* out, size_t* out_count, size_t out_cap)
{
	size_t order_count = 0;
	size_t* order = dd_arena_array(ctx->arena, ctx->folder_count == 0 ? 1 : ctx->folder_count, sizeof *order,
	                               _Alignof(size_t));
	if (order == NULL) return;
	for (size_t i = 0; i < ctx->folder_count; ++i)
		if (keep_folder(&ctx->folders[i])) order[order_count++] = i;
	for (size_t i = 1; i < order_count; ++i)
	{
		const size_t item = order[i];
		size_t j = i;
		while (j > 0 && folder_before(&ctx->folders[item], &ctx->folders[order[j - 1]]))
		{
			order[j] = order[j - 1];
			--j;
		}
		order[j] = item;
	}
	*out_count = 0;
	for (size_t i = 0; i < order_count && *out_count < out_cap; ++i)
	{
		rt_project p;
		memset(&p, 0, sizeof p);
		if (detect_folder(ctx, &ctx->folders[order[i]], &p)) out[(*out_count)++] = p;
	}
}

// Runs the whole detection over the manifests and roots of ctx, writing the projects into arena.
static dd_status detect_projects(pj_context* ctx, rt_project** projects, size_t* count)
{
	*projects = NULL;
	*count = 0;
	rt_project* found = dd_arena_array(ctx->arena, ctx->folder_count == 0 ? 1 : ctx->folder_count, sizeof(rt_project),
	                                   _Alignof(rt_project));
	if (found == NULL) return DD_NO_MEMORY;
	detect_all(ctx, found, count, ctx->folder_count);
	*projects = found;
	return ctx->arena->failed ? DD_NO_MEMORY : DD_OK;
}

// Entry point of the detection over a list of roots and manifests, for the job and the console alike.
static dd_status run_detection(pj_context* ctx, const dd_string* manifests, size_t manifest_count,
                               rt_project** projects, size_t* count)
{
	ctx->folder_count = 0;
	ctx->folders = dd_arena_array(ctx->arena, manifest_count + 1, sizeof(pj_folder), _Alignof(pj_folder));
	if (ctx->folders == NULL) return DD_NO_MEMORY;
	gather_all(ctx, manifests, manifest_count);
	return detect_projects(ctx, projects, count);
}

dd_string rt_projects_kind_name(rt_project_kind kind)
{
	switch (kind)
	{
	case RT_PROJECT_DD: return lit("dd");
	case RT_PROJECT_JUST: return lit("just");
	case RT_PROJECT_MAKE: return lit("make");
	case RT_PROJECT_CMAKE: return lit("CMake");
	case RT_PROJECT_CARGO: return lit("Cargo");
	case RT_PROJECT_DOTNET: return lit(".NET");
	case RT_PROJECT_NODE: return lit("Node");
	case RT_PROJECT_PYTHON: return lit("Python");
	}
	return none();
}

// ---- The input snapshot and the result block --------------------------------------------------------------------------------------

#define PJ_INPUT_MAGIC 0x4E495052u

typedef struct pj_root
{
	dd_string path;
	dd_string name;
	bool is_repo;
} pj_root;

typedef struct pj_input_root
{
	dd_ref path;
	dd_ref name;
	uint32_t is_repo;
	uint32_t reserved;
} pj_input_root;

// The detection's input, one block: the roots, the manifests the listing holds, the host and the Visual Studio state.
typedef struct pj_input_block
{
	dd_block block;
	uint32_t root_count;
	uint32_t manifest_count;
	uint32_t powershell;
	uint32_t vs_searched;
	dd_span roots;     // pj_input_root[root_count]
	dd_span manifests; // dd_ref[manifest_count]
	dd_ref host;
	dd_ref vs_install;
} pj_input_block;

typedef struct pj_input_draft
{
	const pj_root* roots;
	size_t root_count;
	const dd_string* manifests;
	size_t manifest_count;
	bool powershell;
	dd_string host;
	bool vs_searched;
	dd_string vs_install;
} pj_input_draft;

static void layout_input(dd_packer* p, const void* v)
{
	const pj_input_draft* d = v;
	const dd_ref head = dd_pack_space(p, sizeof(pj_input_block), _Alignof(pj_input_block));
	const dd_span roots = dd_pack_array(p, d->root_count, sizeof(pj_input_root), _Alignof(pj_input_root));
	const dd_span manifests = dd_pack_array(p, d->manifest_count, sizeof(dd_ref), _Alignof(dd_ref));
	pj_input_root* root_records = dd_packer_records(p, roots);
	for (size_t i = 0; i < d->root_count; ++i)
	{
		pj_input_root r;
		memset(&r, 0, sizeof r);
		r.path = dd_pack_string(p, d->roots[i].path);
		r.name = dd_pack_string(p, d->roots[i].name);
		r.is_repo = d->roots[i].is_repo ? 1u : 0u;
		if (root_records != NULL) root_records[i] = r;
	}
	dd_ref* refs = dd_packer_records(p, manifests);
	for (size_t i = 0; i < d->manifest_count; ++i)
	{
		const dd_ref ref = dd_pack_string(p, d->manifests[i]);
		if (refs != NULL) refs[i] = ref;
	}
	const dd_ref host = dd_pack_string(p, d->host);
	const dd_ref vs = dd_pack_string(p, d->vs_install);
	pj_input_block* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->root_count = (uint32_t)d->root_count;
	h->manifest_count = (uint32_t)d->manifest_count;
	h->powershell = d->powershell ? 1u : 0u;
	h->vs_searched = d->vs_searched ? 1u : 0u;
	h->roots = roots;
	h->manifests = manifests;
	h->host = host;
	h->vs_install = vs;
}

// A folder's CMake reads, as the result block keeps them.
typedef struct pj_cmake_draft
{
	dd_string folder;
	dd_string build_folder;
	const rt_cmake_target* targets;
	size_t target_count;
	const dd_string* includes;
	size_t include_count;
} pj_cmake_draft;

typedef struct pj_result_draft
{
	const rt_project* projects;
	size_t project_count;
	const pj_cmake_draft* cmakes;
	size_t cmake_count;
	dd_string vs_install;
	bool vs_searched;
} pj_result_draft;

static rt_project_record pack_project(dd_packer* p, const rt_project* src)
{
	rt_project_record r;
	memset(&r, 0, sizeof r);
	r.kind = (uint32_t)src->kind;
	r.depth = src->depth;
	r.needs_msvc = src->needs_msvc ? 1u : 0u;
	r.name = dd_pack_string(p, src->name);
	r.folder = dd_pack_string(p, src->folder);
	r.repository = dd_pack_string(p, src->repository);
	r.detail = dd_pack_string(p, src->detail);
	r.msvc_arch = dd_pack_string(p, src->msvc_arch);
	for (size_t a = 0; a < RT_PROJECT_ACTION_COUNT; ++a) r.commands[a] = dd_pack_string(p, src->commands[a]);
	return r;
}

static void layout_result(dd_packer* p, const void* v)
{
	const pj_result_draft* d = v;
	const dd_ref head = dd_pack_space(p, sizeof(rt_projects_block), _Alignof(rt_projects_block));
	const dd_span projects = dd_pack_array(p, d->project_count, sizeof(rt_project_record), _Alignof(rt_project_record));
	const dd_span cmakes = dd_pack_array(p, d->cmake_count, sizeof(rt_cmake_record), _Alignof(rt_cmake_record));
	rt_project_record* project_records = dd_packer_records(p, projects);
	for (size_t i = 0; i < d->project_count; ++i)
	{
		const rt_project_record r = pack_project(p, &d->projects[i]);
		if (project_records != NULL) project_records[i] = r;
	}
	rt_cmake_record* cmake_records = dd_packer_records(p, cmakes);
	for (size_t i = 0; i < d->cmake_count; ++i)
	{
		const pj_cmake_draft* c = &d->cmakes[i];
		rt_cmake_record r;
		memset(&r, 0, sizeof r);
		r.folder = dd_pack_string(p, c->folder);
		r.build_folder = dd_pack_string(p, c->build_folder);
		r.targets = dd_pack_array(p, c->target_count, sizeof(rt_cmake_target_record), _Alignof(rt_cmake_target_record));
		r.target_count = (uint32_t)c->target_count;
		rt_cmake_target_record* targets = dd_packer_records(p, r.targets);
		for (size_t t = 0; t < c->target_count; ++t)
		{
			const rt_cmake_target* src = &c->targets[t];
			rt_cmake_target_record tr;
			memset(&tr, 0, sizeof tr);
			tr.name = dd_pack_string(p, src->name);
			tr.type = dd_pack_string(p, src->type);
			tr.artifact_path = dd_pack_string(p, src->artifact_path);
			tr.config = dd_pack_string(p, src->config);
			tr.from_dependency = src->from_dependency ? 1u : 0u;
			if (targets != NULL) targets[t] = tr;
		}
		r.includes = dd_pack_array(p, c->include_count, sizeof(dd_ref), _Alignof(dd_ref));
		r.include_count = (uint32_t)c->include_count;
		dd_ref* includes = dd_packer_records(p, r.includes);
		for (size_t k = 0; k < c->include_count; ++k)
		{
			const dd_ref ref = dd_pack_string(p, c->includes[k]);
			if (includes != NULL) includes[k] = ref;
		}
		if (cmake_records != NULL) cmake_records[i] = r;
	}
	const dd_ref vs = dd_pack_string(p, d->vs_install);
	rt_projects_block* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->project_count = (uint32_t)d->project_count;
	h->cmake_count = (uint32_t)d->cmake_count;
	h->projects = projects;
	h->cmakes = cmakes;
	h->vs_install = vs;
	h->vs_searched = d->vs_searched ? 1u : 0u;
}

// ---- The CMake reads of a repository (rt_cmake_read inside the job) ---------------------------------------------------------------

static void read_repo_cmake(pj_context* ctx, dd_string root, pj_cmake_draft* out)
{
	memset(out, 0, sizeof *out);
	out->folder = root;
	rt_cmake_project proj;
	memset(&proj, 0, sizeof proj);
	if (rt_cmake_read(root, ctx->arena, &proj) != DD_OK) return;
	const rt_cmake_configure* cfg = rt_cmake_default_configure(&proj);
	if (cfg == NULL || cfg->binary_dir.len == 0) return;
	const rt_cmake_build* build = rt_cmake_build_for(&proj, cfg->name);
	const dd_string configuration = build != NULL && build->configuration.len > 0 ? build->configuration
	                                                                              : cfg->build_type;
	out->build_folder = cfg->binary_dir;
	(void)rt_cmake_read_targets(cfg->binary_dir, configuration, ctx->arena, &out->targets, &out->target_count);
	(void)rt_cmake_read_includes(cfg->binary_dir, ctx->arena, &out->includes, &out->include_count);
}

// ---- The job --------------------------------------------------------------------------------------------------------------------

// The detection over one input block: the projects, the repositories' CMake reads, and the Visual Studio search when a project needs
// its environment. Returns the packed result, or null when memory is refused.
static const dd_block* detect_block(const dd_block* input)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	const pj_input_block* in = (const pj_input_block*)input;

	pj_context ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.arena = &scratch;
	ctx.powershell = in->powershell != 0;
	ctx.host = copy_text(&scratch, dd_block_string(input, in->host));
	ctx.vs_install = copy_text(&scratch, dd_block_string(input, in->vs_install));
	ctx.vs_searched = in->vs_searched != 0;

	size_t root_count = 0;
	const pj_input_root* roots = dd_block_array(input, in->roots, sizeof(pj_input_root), _Alignof(pj_input_root),
	                                            &root_count);
	dd_string* root_paths = dd_arena_array(&scratch, root_count == 0 ? 1 : root_count, sizeof(dd_string),
	                                       _Alignof(dd_string));
	dd_string* root_names = dd_arena_array(&scratch, root_count == 0 ? 1 : root_count, sizeof(dd_string),
	                                       _Alignof(dd_string));
	pj_root* root_info = dd_arena_array(&scratch, root_count == 0 ? 1 : root_count, sizeof(pj_root), _Alignof(pj_root));
	if (root_paths == NULL || root_names == NULL || root_info == NULL)
	{
		dd_arena_free(&scratch);
		return NULL;
	}
	for (size_t i = 0; i < root_count; ++i)
	{
		root_paths[i] = copy_text(&scratch, dd_block_string(input, roots[i].path));
		root_names[i] = copy_text(&scratch, dd_block_string(input, roots[i].name));
		root_info[i].path = root_paths[i];
		root_info[i].name = root_names[i];
		root_info[i].is_repo = roots[i].is_repo != 0;
	}
	ctx.roots = root_paths;
	ctx.names = root_names;
	ctx.root_count = root_count;

	size_t manifest_count = 0;
	const dd_ref* manifest_refs = dd_block_array(input, in->manifests, sizeof(dd_ref), _Alignof(dd_ref),
	                                             &manifest_count);
	dd_string* manifests = dd_arena_array(&scratch, manifest_count == 0 ? 1 : manifest_count, sizeof(dd_string),
	                                      _Alignof(dd_string));
	if (manifests == NULL)
	{
		dd_arena_free(&scratch);
		return NULL;
	}
	for (size_t i = 0; i < manifest_count; ++i) manifests[i] = dd_block_string(input, manifest_refs[i]);

	rt_project* projects = NULL;
	size_t project_count = 0;
	if (run_detection(&ctx, manifests, manifest_count, &projects, &project_count) != DD_OK)
	{
		dd_arena_free(&scratch);
		return NULL;
	}

	bool needs = false;
	for (size_t i = 0; i < project_count; ++i)
		if (projects[i].needs_msvc) needs = true;
	dd_string vs_install = ctx.vs_install;
	bool vs_searched = ctx.vs_searched;
	if (needs && !vs_searched && eq_ic(ctx.host, lit("Windows")))
	{
		dd_string install = none();
		(void)rt_cmake_find_vs(&scratch, &install);
		vs_install = install;
		vs_searched = true;
	}
	if (needs && eq_ic(ctx.host, lit("Windows")))
	{
		for (size_t i = 0; i < project_count; ++i)
			if (projects[i].needs_msvc)
				projects[i].msvc_arch = projects[i].msvc_arch.len > 0 ? projects[i].msvc_arch : lit("x64");
	}

	pj_cmake_draft* cmakes = dd_arena_array(&scratch, root_count == 0 ? 1 : root_count, sizeof(pj_cmake_draft),
	                                        _Alignof(pj_cmake_draft));
	size_t cmake_count = 0;
	for (size_t i = 0; cmakes != NULL && i < root_count; ++i)
	{
		if (!root_info[i].is_repo || !rt_cmake_is_project(root_info[i].path)) continue;
		read_repo_cmake(&ctx, root_info[i].path, &cmakes[cmake_count]);
		++cmake_count;
	}

	pj_result_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.projects = projects;
	draft.project_count = project_count;
	draft.cmakes = cmakes;
	draft.cmake_count = cmake_count;
	draft.vs_install = vs_install;
	draft.vs_searched = vs_searched;
	const dd_block* result = rt_pack(layout_result, &draft, RT_PROJECTS_MAGIC, 1);
	dd_arena_free(&scratch);
	return result;
}

static void detect_work(void* ctx, rt_ticket ticket)
{
	const rt_input* input = ctx;
	rt_job_deliver(&rt_state()->jobs, ticket, detect_block(input->block));
}

// The input of a detection, built on the UI thread from the repositories and the folder listing.
static void collect_listing(const rt_workspace_file* files, size_t begin, size_t end, int32_t depth,
                            const dd_block* listing, dd_string root, pj_list* out, dd_arena* arena)
{
	size_t i = begin;
	while (i < end)
	{
		const rt_workspace_file* e = &files[i];
		if ((e->flags & RT_WORKSPACE_ENTRY_FOLDER) != 0)
		{
			if (depth < (int32_t)pj_index_depth && (e->flags & RT_WORKSPACE_ENTRY_LAZY) == 0)
				collect_listing(files, i + 1, i + 1 + e->below, depth + 1, listing, root, out, arena);
			i += 1 + e->below;
			continue;
		}
		if (manifest_of(dd_block_string(listing, e->name)) != pj_none)
		{
			const dd_string joined = join(arena, root, dd_block_string(listing, e->path));
			uint8_t* copy = dd_arena_alloc_uninit(arena, joined.len == 0 ? 1 : joined.len, 1);
			if (copy != NULL)
			{
				for (size_t k = 0; k < joined.len; ++k)
					copy[k] = joined.p[k] == '/' && rt_path_separator() == '\\'
					              ? '\\'
					              : (joined.p[k] == '\\' && rt_path_separator() == '/' ? '/' : joined.p[k]);
				list_push(arena, out, ld_string_make(copy, joined.len));
			}
		}
		++i;
	}
}

static const dd_block* build_input(void)
{
	rt_app* app = rt_state();
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	const dd_string root = app->workspace.root;

	size_t repo_count = 0;
	rt_repo repo;
	while (rt_workspace_repo_at(repo_count, &repo)) ++repo_count;
	const bool use_root = repo_count == 0;
	const size_t root_count = use_root ? 1 : repo_count;
	pj_root* roots = dd_arena_array(&scratch, root_count, sizeof(pj_root), _Alignof(pj_root));
	if (roots == NULL)
	{
		dd_arena_free(&scratch);
		return NULL;
	}
	if (use_root)
	{
		roots[0].path = root;
		roots[0].name = leaf(root);
		roots[0].is_repo = false;
	}
	else
	{
		for (size_t i = 0; i < repo_count; ++i)
		{
			(void)rt_workspace_repo_at(i, &repo);
			roots[i].path = copy_text(&scratch, repo.path);
			roots[i].name = copy_text(&scratch, repo.name);
			roots[i].is_repo = true;
		}
	}

	pj_list manifests = {0};
	const dd_block* files = rt_workspace_files();
	size_t file_count = 0;
	const rt_workspace_file* records = rt_workspace_files_in(files, &file_count);
	if (files != NULL) collect_listing(records, 0, file_count, 0, files, root, &manifests, &scratch);

	pj_input_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.roots = roots;
	draft.root_count = root_count;
	draft.manifests = manifests.items;
	draft.manifest_count = manifests.count;
	draft.powershell = rt_host_is_windows();
	draft.host = rt_host_system_name();
	draft.vs_searched = app->cmake.vs_searched;
	draft.vs_install = app->cmake.vs_install;
	const dd_block* block = rt_pack(layout_input, &draft, PJ_INPUT_MAGIC, 1);
	dd_arena_free(&scratch);
	return block;
}

dd_status rt_projects_detect(void)
{
	rt_app* app = rt_state();
	if (app->workspace.root.len == 0)
	{
		// A detection still running reads the folder that was, so its result is dropped
		app->projects.generation = 0;
		rt_block_free(app->projects.block);
		app->projects.block = NULL;
		app->projects.count = 0;
		return DD_OK;
	}
	const dd_block* block = build_input();
	if (block == NULL) return DD_NO_MEMORY;
	// A slot still held by a job not yet taken is not reused: the run is refused, and the block is ours to free.
	rt_input* input = &app->projects.inputs[app->projects.started % RT_JOB_QUEUE_MAX];
	if (!rt_input_is_free(input))
	{
		rt_block_free(block);
		return DD_LIMIT;
	}
	rt_input_init(input, block);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_PROJECTS);
	const dd_status status = rt_job_run_input(&app->jobs, ticket, input, detect_work, input);
	if (status != DD_OK)
	{
		rt_input_release(input);
		return status;
	}
	app->projects.generation = ticket.generation;
	++app->projects.started;
	return DD_OK;
}

// The Visual Studio search the job made is kept in the session once, as C++'s _vs_searched is.
static void adopt_vs(rt_cmake_state* cmake, dd_string install)
{
	if (cmake->cache.chunk_size == 0 && cmake->cache.base == NULL) dd_arena_init_growable(&cmake->cache, rt_alloc(), 0);
	cmake->vs_install = copy_text(&cmake->cache, install);
	cmake->vs_searched = true;
}

void rt_projects_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	if (!rt_job_is_current(&app->jobs, ticket) || ticket.generation != app->projects.generation)
	{
		rt_block_free(result);
		return;
	}
	if (result == NULL) return;
	const rt_projects_block* header = (const rt_projects_block*)result;
	if (header->vs_searched != 0) adopt_vs(&app->cmake, dd_block_string(result, header->vs_install));
	rt_block_free(app->projects.block);
	app->projects.block = result;
	app->projects.count = header->project_count;
	rt_flow_invalidate(RT_INVALID_LISTS);
}

const dd_block* rt_projects_newest_block(void)
{
	return rt_state()->projects.block;
}

size_t rt_projects_count(void)
{
	return rt_state()->projects.count;
}

// The record of project index in block, or null when the index is out of range.
static const rt_project_record* record_at(const dd_block* block, size_t index)
{
	if (block == NULL) return NULL;
	const rt_projects_block* header = (const rt_projects_block*)block;
	size_t count = 0;
	const rt_project_record* records = dd_block_array(block, header->projects, sizeof(rt_project_record),
	                                                  _Alignof(rt_project_record), &count);
	return index < count ? &records[index] : NULL;
}

bool rt_projects_block_at(const dd_block* block, size_t index, rt_project* out)
{
	memset(out, 0, sizeof *out);
	const rt_project_record* r = record_at(block, index);
	if (r == NULL) return false;
	out->kind = (rt_project_kind)r->kind;
	out->depth = r->depth;
	out->needs_msvc = r->needs_msvc != 0;
	out->name = dd_block_string(block, r->name);
	out->folder = dd_block_string(block, r->folder);
	out->repository = dd_block_string(block, r->repository);
	out->detail = dd_block_string(block, r->detail);
	out->msvc_arch = dd_block_string(block, r->msvc_arch);
	for (size_t a = 0; a < RT_PROJECT_ACTION_COUNT; ++a) out->commands[a] = dd_block_string(block, r->commands[a]);
	return true;
}

bool rt_projects_at(size_t index, rt_project* out)
{
	if (!rt_projects_block_at(rt_state()->projects.block, index, out)) return false;
	// The run override the user set for the folder replaces the detected run command.
	bool found = false;
	const dd_string override_command = rt_run_overrides_command(&rt_state()->session.runs, out->folder, &found);
	if (found && override_command.len > 0) out->commands[RT_PROJECT_RUN] = override_command;
	return true;
}

const dd_block* rt_projects_detect_block(const rt_projects_root* roots, size_t root_count, const dd_string* manifests,
                                         size_t manifest_count, bool powershell, dd_string host, dd_string vs_install,
                                         bool vs_searched)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	pj_root* packed = dd_arena_array(&scratch, root_count == 0 ? 1 : root_count, sizeof *packed, _Alignof(pj_root));
	if (packed == NULL)
	{
		dd_arena_free(&scratch);
		return NULL;
	}
	for (size_t i = 0; i < root_count; ++i)
	{
		packed[i].path = roots[i].path;
		packed[i].name = roots[i].name;
		packed[i].is_repo = roots[i].is_repo;
	}
	pj_input_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.roots = packed;
	draft.root_count = root_count;
	draft.manifests = manifests;
	draft.manifest_count = manifest_count;
	draft.powershell = powershell;
	draft.host = host;
	draft.vs_searched = vs_searched;
	draft.vs_install = vs_install;
	const dd_block* input = rt_pack(layout_input, &draft, PJ_INPUT_MAGIC, 1);
	dd_arena_free(&scratch);
	if (input == NULL) return NULL;
	const dd_block* result = detect_block(input);
	rt_block_free(input);
	return result;
}

dd_status rt_projects_command(size_t index, rt_project_action action, dd_arena* arena, dd_string* command)
{
	*command = none();
	rt_project p;
	if (!rt_projects_at(index, &p)) return DD_INVALID_ARGUMENT;
	if (action == RT_PROJECT_CONSOLE) return DD_OK;
	const dd_string text = p.commands[action];
	if (text.len == 0) return DD_OK;
	const dd_string vs = rt_state()->cmake.vs_install;
	if (p.needs_msvc && eq_ic(rt_host_system_name(), lit("Windows")) && vs.len > 0)
	{
		dd_string arch = p.msvc_arch.len > 0 ? p.msvc_arch : lit("x64");
		dd_string install = vs;
		while (install.len > 3 && (install.p[install.len - 1] == '\\' || install.p[install.len - 1] == '/'))
			install.len -= 1;
		pj_text b = {arena, NULL, 0, 0};
		text_add(&b, lit("Import-Module "));
		text_add(&b, powershell_quote(arena, join(arena, install,
		                                          lit("Common7\\Tools\\Microsoft.VisualStudio.DevShell.dll"))));
		text_add(&b, lit("; Enter-VsDevShell -VsInstallPath "));
		text_add(&b, powershell_quote(arena, install));
		text_add(&b, lit(" -SkipAutomaticLocation -DevCmdArguments "));
		pj_text args = {arena, NULL, 0, 0};
		text_add(&args, lit("-arch="));
		text_add(&args, arch);
		text_add(&args, lit(" -host_arch=x64"));
		text_add(&b, powershell_quote(arena, text_done(&args)));
		text_add(&b, lit("; "));
		text_add(&b, text);
		*command = text_done(&b);
	}
	else
	{
		*command = text;
	}
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

dd_status rt_projects_set_run_override(size_t index, dd_string command)
{
	rt_project p;
	if (!rt_projects_at(index, &p)) return DD_INVALID_ARGUMENT;
	rt_run_overrides* runs = &rt_state()->session.runs;
	if (command.len > 0) return rt_run_overrides_set(runs, p.folder, command);
	// An empty command takes the override away, as the C++ program erases its map entry.
	for (size_t i = 0; i < runs->count; ++i)
	{
		if (!dd_string_eq(runs->items[i].folder, p.folder)) continue;
		runs->items[i] = runs->items[runs->count - 1];
		--runs->count;
		break;
	}
	return DD_OK;
}

int32_t rt_projects_of_path(dd_string path)
{
	int32_t best = -1;
	size_t best_length = 0;
	const size_t count = rt_projects_count();
	for (size_t i = 0; i < count; ++i)
	{
		rt_project p;
		if (!rt_projects_at(i, &p)) continue;
		if (!rt_path_contains(p.folder, path) || p.folder.len < best_length) continue;
		best = (int32_t)i;
		best_length = p.folder.len;
	}
	return best;
}

// ---- The /projects report -------------------------------------------------------------------------------------------------------

// The repositories of a folder as the report finds them: the folder if it is one, else the repositories directly in it and those in
// its groups, named by their folder or group/name.
static void find_repositories(dd_arena* arena, dd_string root, pj_list* roots, pj_list* names)
{
	if (rt_workspace_is_repository(root))
	{
		list_push(arena, roots, root);
		list_push(arena, names, leaf(root));
		return;
	}
	const dd_block* listing = NULL;
	dd_error error = {0};
	if (rt_listing(root, NULL, &listing, &error) != DD_OK) return;
	size_t count = 0;
	const sys_entry* entries = sys_listing_entries(listing, &count);
	for (size_t i = 0; i < count; ++i)
	{
		if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0) continue;
		const dd_string name = sys_listing_name(listing, &entries[i]);
		if (rt_workspace_is_artifact_folder(name)) continue;
		const dd_string path = join(arena, root, name);
		if (rt_workspace_is_repository(path))
		{
			list_push(arena, roots, path);
			list_push(arena, names, copy_text(arena, name));
			continue;
		}
		const dd_block* sub_listing = NULL;
		if (rt_listing(path, NULL, &sub_listing, &error) != DD_OK) continue;
		size_t sub_count = 0;
		const sys_entry* sub_entries = sys_listing_entries(sub_listing, &sub_count);
		for (size_t k = 0; k < sub_count; ++k)
		{
			if ((sub_entries[k].flags & SYS_STATE_DIRECTORY) == 0) continue;
			const dd_string sub = sys_listing_name(sub_listing, &sub_entries[k]);
			if (rt_workspace_is_artifact_folder(sub)) continue;
			const dd_string sub_path = join(arena, path, sub);
			if (!rt_workspace_is_repository(sub_path)) continue;
			list_push(arena, roots, sub_path);
			pj_text joined = {arena, NULL, 0, 0};
			text_add(&joined, name);
			text_add(&joined, lit("/"));
			text_add(&joined, sub);
			list_push(arena, names, text_done(&joined));
		}
		rt_block_free(sub_listing);
	}
	rt_block_free(listing);
}

// The manifests below a folder, from the disk: build output and dot folders are left out, down to the depth a project can be.
static void walk_manifests(dd_arena* arena, dd_string folder, int32_t depth, pj_list* out)
{
	const dd_block* listing = NULL;
	dd_error error = {0};
	if (rt_listing(folder, NULL, &listing, &error) != DD_OK) return;
	size_t count = 0;
	const sys_entry* entries = sys_listing_entries(listing, &count);
	for (size_t i = 0; i < count; ++i)
		if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0 &&
		    manifest_of(sys_listing_name(listing, &entries[i])) != pj_none)
			list_push(arena, out, join(arena, folder, sys_listing_name(listing, &entries[i])));
	if (depth < (int32_t)pj_index_depth)
	{
		for (size_t i = 0; i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0) continue;
			const dd_string name = sys_listing_name(listing, &entries[i]);
			if (name.len == 0 || name.p[0] == '.' || rt_workspace_is_artifact_folder(name)) continue;
			walk_manifests(arena, join(arena, folder, name), depth + 1, out);
		}
	}
	rt_block_free(listing);
}

dd_status rt_projects_console(dd_string folder, dd_arena* arena, dd_string* text)
{
	*text = none();
	if (folder.len == 0) return DD_INVALID_ARGUMENT;
	dd_string root = none();
	dd_status status = rt_path_normalize(folder, arena, &root);
	if (status != DD_OK) return status;

	pj_list repo_paths = {0};
	pj_list repo_names = {0};
	find_repositories(arena, root, &repo_paths, &repo_names);
	if (repo_paths.count == 0)
	{
		list_push(arena, &repo_paths, root);
		list_push(arena, &repo_names, leaf(root));
	}
	pj_list manifests = {0};
	walk_manifests(arena, root, 0, &manifests);

	pj_context ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.arena = arena;
	ctx.roots = repo_paths.items;
	ctx.names = repo_names.items;
	ctx.root_count = repo_paths.count;
	ctx.powershell = rt_host_is_windows();
	ctx.host = rt_host_system_name();
	rt_project* projects = NULL;
	size_t project_count = 0;
	status = run_detection(&ctx, manifests.items, manifests.count, &projects, &project_count);
	if (status != DD_OK) return status;

	pj_text out = {arena, NULL, 0, 0};
	text_add(&out, lit("Folder: "));
	text_add(&out, root);
	text_add(&out, lit("\n"));
	char count_text[32];
	int32_t written = 0;
	{
		size_t n = project_count;
		char digits[24];
		size_t len = 0;
		do
		{
			digits[len++] = (char)('0' + n % 10);
			n /= 10;
		} while (n > 0);
		for (size_t k = 0; k < len; ++k) count_text[k] = digits[len - 1 - k];
		written = (int32_t)len;
	}
	text_add(&out, ld_string_make((const uint8_t*)count_text, (size_t)written));
	text_add(&out, lit(" projects\n"));
	for (size_t i = 0; i < project_count; ++i)
	{
		const rt_project* p = &projects[i];
		text_add(&out, lit("\n"));
		text_add(&out, p->name);
		text_add(&out, lit(" ("));
		text_add(&out, rt_projects_kind_name(p->kind));
		text_add(&out, lit(") in "));
		text_add(&out, p->folder);
		text_add(&out, lit("\n"));
		if (p->detail.len > 0)
		{
			text_add(&out, lit("  "));
			text_add(&out, p->detail);
			text_add(&out, lit("\n"));
		}
		if (p->commands[RT_PROJECT_RUN].len > 0)
		{
			text_add(&out, lit("  run:   "));
			text_add(&out, p->commands[RT_PROJECT_RUN]);
			text_add(&out, lit("\n"));
		}
		if (p->commands[RT_PROJECT_BUILD].len > 0)
		{
			text_add(&out, lit("  build: "));
			text_add(&out, p->commands[RT_PROJECT_BUILD]);
			text_add(&out, lit("\n"));
		}
		if (p->commands[RT_PROJECT_TEST].len > 0)
		{
			text_add(&out, lit("  test:  "));
			text_add(&out, p->commands[RT_PROJECT_TEST]);
			text_add(&out, lit("\n"));
		}
		if (p->needs_msvc)
		{
			text_add(&out, lit("  needs Visual Studio's environment ("));
			text_add(&out, p->msvc_arch);
			text_add(&out, lit(")\n"));
		}
	}
	*text = text_done(&out);
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}
