// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8. The tests of rt_resolve: the qualifier a name is written after, the scopes a qualifier matches, and where C and C++
// names lead (tests_cpp.cpp "should read the qualifier before a name" and the resolver's cases). Each folder is written into the
// run's own folder and indexed by rt_index_scan; the resolver reads the files back through the index's readers.

#include "rt_resolve.h"

#include "rt_test_support.h"

#include "rt_disk.h"
#include "rt_path.h"

#include "libdesktop/sys/transfer.h"

#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#define RESOLVE_FILES_MAX 24

// One case's folder: the files written in order (a file's id is its position), their texts as the editor reads them, the index
// built over them, and the resolver's environment.
typedef struct fixture
{
	rt_test_run* run;
	dd_arena* arena;  // the case's text: paths, leads and the sources
	dd_arena scratch; // the resolver's working storage
	dd_string root;   // the run's folder, which the leads leave out
	rt_source sources[RESOLVE_FILES_MAX];
	dd_string texts[RESOLVE_FILES_MAX];
	size_t count;
	bool failed;
	const dd_block* index;
	rt_resolve_env env;
} fixture;

static void fixture_begin(fixture* fx, rt_test_run* run)
{
	memset(fx, 0, sizeof *fx);
	fx->run = run;
	fx->arena = rt_test_arena(run);
	dd_arena_init_growable(&fx->scratch, rt_alloc(), 0);
}

static void fixture_end(fixture* fx)
{
	if (fx->index != NULL) rt_block_free(fx->index);
	dd_arena_free(&fx->scratch);
}

// The text of the parts joined, in arena.
static dd_string join(dd_arena* arena, const size_t count, ...)
{
	size_t total = 0;
	va_list args;
	va_start(args, count);
	for (size_t i = 0; i < count; ++i) total += va_arg(args, dd_string).len;
	va_end(args);
	uint8_t* p = total == 0 ? NULL : dd_arena_alloc_uninit(arena, total, 1);
	if (total != 0 && p == NULL) return ld_string_make(NULL, 0);
	size_t at = 0;
	va_start(args, count);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string s = va_arg(args, dd_string);
		if (s.len != 0) memcpy(p + at, s.p, s.len);
		at += s.len;
	}
	va_end(args);
	return ld_string_make(p, total);
}

static dd_string number(dd_arena* arena, const uint64_t value)
{
	char digits[24];
	size_t n = 0;
	uint64_t rest = value;
	do
	{
		digits[n++] = (char)('0' + rest % 10);
		rest /= 10;
	} while (rest != 0);
	uint8_t* p = dd_arena_alloc_uninit(arena, n, 1);
	if (p == NULL) return ld_string_make(NULL, 0);
	for (size_t i = 0; i < n; ++i) p[i] = (uint8_t)digits[n - 1 - i];
	return ld_string_make(p, n);
}

// The root folder of the case: the folder a probe file of the run names.
static dd_string fixture_root(fixture* fx)
{
	if (fx->root.len == 0)
	{
		dd_string probe = ld_string_make(NULL, 0);
		if (rt_test_file(fx->run, dd_string_cstr("probe.txt"), &probe)) fx->root = rt_path_parent(probe);
	}
	return fx->root;
}

// Writes relative (with / between its folders) beneath the run's folder, making its folders, and adds it to the sources. Returns its
// file id, or UINT32_MAX with the case failing.
static uint32_t fixture_add(fixture* fx, const char* relative, const char* text)
{
	const dd_string root = fixture_root(fx);
	if (root.len == 0 || fx->count == RESOLVE_FILES_MAX)
	{
		fx->failed = true;
		return UINT32_MAX;
	}
	const uint8_t sep = rt_path_separator();
	const size_t rel = strlen(relative);
	uint8_t* p = dd_arena_alloc_uninit(fx->arena, root.len + 1 + rel, 1);
	if (p == NULL)
	{
		fx->failed = true;
		return UINT32_MAX;
	}
	memcpy(p, root.p, root.len);
	p[root.len] = sep;
	size_t dir_end = root.len;
	for (size_t i = 0; i < rel; ++i)
	{
		const uint8_t c = (uint8_t)relative[i];
		p[root.len + 1 + i] = (uint8_t)(c == '/' ? sep : c);
		if (c == '/') dir_end = root.len + 1 + i;
	}
	const dd_string path = ld_string_make(p, root.len + 1 + rel);
	if (dir_end > root.len)
	{
		dd_error error = {0};
		if (sys_dir_create_chain(ld_string_make(p, dir_end), &error) != DD_OK)
		{
			fx->failed = true;
			return UINT32_MAX;
		}
	}
	const dd_view_u8 bytes = {(const uint8_t*)text, strlen(text)};
	if (!rt_test_write_file(fx->run, path, bytes))
	{
		fx->failed = true;
		return UINT32_MAX;
	}
	const uint32_t id = (uint32_t)fx->count;
	fx->sources[fx->count].path = path;
	fx->sources[fx->count].size = bytes.len;
	fx->texts[fx->count] = ld_string_make(bytes.p, bytes.len);
	++fx->count;
	return id;
}

// Indexes the folder's files, as the index builds them, and sets the resolver's environment over the index. A folder that could not be
// written or indexed fails the case.
static void fixture_env(fixture* fx);

static void fixture_index(fixture* fx)
{
	const rt_source_view view = {fx->sources, fx->count};
	if (!fx->failed && rt_index_scan(view, NULL, &fx->index) != DD_OK) fx->failed = true;
	(void)rt_test_expect_true(fx->run, !fx->failed && fx->index != NULL,
	                          dd_string_cstr("the case's folder is written and indexed"));
	fixture_env(fx);
}

// The index's readers, over the one block the case built. The overlay is empty, and the files are read from disk.
static dd_status t_find(const void* ctx, const dd_string name, dd_arena* scratch, rt_symbol_view* out)
{
	const fixture* fx = ctx;
	return rt_index_find_in(fx->index, name, scratch, out);
}

static rt_symbol_view t_in_file(const void* ctx, const uint32_t file)
{
	const fixture* fx = ctx;
	return rt_index_in_file_in(fx->index, file);
}

static rt_include_view t_includes(const void* ctx, const uint32_t file)
{
	const fixture* fx = ctx;
	return rt_index_includes_in(fx->index, file);
}

static dd_string t_name(const void* ctx, const uint32_t id)
{
	const fixture* fx = ctx;
	return rt_index_name_in(fx->index, id);
}

static dd_string t_file_path(const void* ctx, const uint32_t file)
{
	const fixture* fx = ctx;
	return rt_index_file_in(fx->index, file);
}

static rt_language t_language(const void* ctx, const uint32_t file)
{
	const fixture* fx = ctx;
	return rt_index_language_in(fx->index, file);
}

static bool t_find_file(const void* ctx, const dd_string path, uint32_t* file)
{
	const fixture* fx = ctx;
	return rt_index_find_file_in(fx->index, path, file);
}

static size_t t_frozen_count(const void* ctx)
{
	const fixture* fx = ctx;
	return rt_index_file_count_in(fx->index);
}

static rt_u32_view t_overlay_files(const void* ctx, dd_arena* scratch)
{
	(void)ctx;
	(void)scratch;
	const rt_u32_view none = {NULL, 0};
	return none;
}

static dd_string t_text(const void* ctx, const uint32_t file, dd_arena* scratch)
{
	const fixture* fx = ctx;
	dd_view_u8 bytes = {NULL, 0};
	bool too_large = false;
	const dd_string path = rt_index_file_in(fx->index, file);
	if (rt_disk_read_file(path, RT_INDEXED_SOURCE_MAX, scratch, &bytes, &too_large) != DD_OK || too_large)
		return ld_string_make(NULL, 0);
	return ld_string_make(bytes.p, bytes.len);
}

static void fixture_env(fixture* fx)
{
	memset(&fx->env, 0, sizeof fx->env);
	fx->env.index.ctx = fx;
	fx->env.index.find = t_find;
	fx->env.index.in_file = t_in_file;
	fx->env.index.includes = t_includes;
	fx->env.index.name = t_name;
	fx->env.index.file_path = t_file_path;
	fx->env.index.language = t_language;
	fx->env.index.find_file = t_find_file;
	fx->env.index.frozen_count = t_frozen_count;
	fx->env.index.overlay_files = t_overlay_files;
	fx->env.text.ctx = fx;
	fx->env.text.text = t_text;
	// The index's own tables, as the production resolver reads them; a query builds its own only when they are missing.
	fx->env.tables = fx->index != NULL ? rt_resolve_check(rt_index_resolve_bytes(fx->index)) : NULL;
	fx->env.scratch = &fx->scratch;
}

// The first occurrence of needle in text, or SIZE_MAX.
static size_t find_in(const dd_string text, const char* needle)
{
	const size_t n = strlen(needle);
	for (size_t i = 0; i + n <= text.len; ++i)
		if (memcmp(text.p + i, needle, n) == 0) return i;
	return SIZE_MAX;
}

// Resolves the name at offset bytes into where needle first is on line, as the C++ tests' at does.
static dd_status at_in(const fixture* fx, const rt_resolve_env* env, const uint32_t file, const uint32_t line,
                       const char* needle, const size_t offset, rt_resolution* out)
{
	memset(out, 0, sizeof *out);
	if (fx->failed || file >= fx->count)
	{
		return DD_NOT_FOUND;
	}
	const dd_string text = fx->texts[file];
	size_t start = 0;
	for (uint32_t l = 0; l < line; ++l)
	{
		while (start < text.len && text.p[start] != '\n') ++start;
		if (start < text.len) ++start;
	}
	size_t end = start;
	while (end < text.len && text.p[end] != '\n') ++end;
	const size_t found = find_in(ld_string_sub(text, start, end - start), needle);
	return rt_resolve_at(env, file, line, (uint32_t)(found + offset), out);
}

static dd_status at(const fixture* fx, const uint32_t file, const uint32_t line, const char* needle,
                    const size_t offset, rt_resolution* out)
{
	return at_in(fx, &fx->env, file, line, needle, offset, out);
}

// The path without the run's folder, with / between its parts, as the C++ tests name a file.
static dd_string relative(fixture* fx, const dd_string path)
{
	size_t from = 0;
	if (path.len > fx->root.len && memcmp(path.p, fx->root.p, fx->root.len) == 0) from = fx->root.len + 1;
	const uint8_t sep = rt_path_separator();
	const size_t n = path.len - from;
	uint8_t* p = n == 0 ? NULL : dd_arena_alloc_uninit(fx->arena, n, 1);
	if (n != 0 && p == NULL) return ld_string_make(NULL, 0);
	for (size_t i = 0; i < n; ++i) p[i] = path.p[from + i] == sep ? (uint8_t)'/' : path.p[from + i];
	return ld_string_make(p, n);
}

// Where a resolution leads first, as the C++ tests write it: "local N", "none", or "file:line scope".
static dd_string lead(fixture* fx, const rt_resolution* res)
{
	if (res->found == RT_RESOLVE_LOCAL)
		return join(fx->arena, 2, dd_string_cstr("local "), number(fx->arena, res->local_line));
	if (res->candidates.len == 0) return dd_string_cstr("none");
	const rt_symbol* s = &res->candidates.p[0];
	return join(fx->arena, 5, relative(fx, rt_index_file_in(fx->index, s->file)), dd_string_cstr(":"),
	            number(fx->arena, s->line), dd_string_cstr(" "), rt_index_name_in(fx->index, s->scope));
}

// The scope of the first candidate, or "none".
static dd_string scope_first(const fixture* fx, const rt_resolution* res)
{
	if (res->candidates.len == 0) return dd_string_cstr("none");
	return rt_index_name_in(fx->index, res->candidates.p[0].scope);
}

static void expect_text(rt_test_run* run, const char* expected, const dd_string actual, const char* message)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr(expected), actual, dd_string_cstr(message));
}

static void expect_lead(rt_test_run* run, fixture* fx, const uint32_t file, const uint32_t line, const char* needle,
                        const size_t offset, const char* expected, const char* message)
{
	rt_resolution res;
	if (at(fx, file, line, needle, offset, &res) != DD_OK)
	{
		(void)rt_test_expect_true(run, false, dd_string_cstr("the resolver answers"));
		return;
	}
	expect_text(run, expected, lead(fx, &res), message);
}

static void expect_scope(rt_test_run* run, fixture* fx, const uint32_t file, const uint32_t line, const char* needle,
                         const size_t offset, const char* expected, const char* message)
{
	rt_resolution res;
	if (at(fx, file, line, needle, offset, &res) != DD_OK)
	{
		(void)rt_test_expect_true(run, false, dd_string_cstr("the resolver answers"));
		return;
	}
	expect_text(run, expected, scope_first(fx, &res), message);
}

// The qualifier written before the last occurrence of name in line, and whether the name follows . or ->.
static dd_string qualifier_of(rt_test_run* run, dd_arena* arena, const char* line, const char* name, bool* member)
{
	const dd_string text = dd_string_cstr(line);
	const size_t n = strlen(name);
	size_t at_name = SIZE_MAX;
	for (size_t i = 0; i + n <= text.len; ++i)
		if (memcmp(text.p + i, name, n) == 0) at_name = i;
	dd_string out = ld_string_make(NULL, 0);
	if (at_name == SIZE_MAX || rt_qualifier_before(text, at_name, member, arena, &out) != DD_OK)
		(void)rt_test_expect_true(run, false, dd_string_cstr("the qualifier is read"));
	return out;
}

// What is written before a name says which declarations it can mean.
static void should_read_the_qualifier_before_a_name(rt_test_run* run)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	bool member = false;
	expect_text(run, "std", qualifier_of(run, &arena, "std::string s;", "string", &member), "one namespace");
	(void)rt_test_expect_true(run, !member, dd_string_cstr("a qualified name is no member"));
	expect_text(run, "ui::style", qualifier_of(run, &arena, "x = ui::style::colors;", "colors", &member),
	            "nested scopes");
	expect_text(run, "std::vector", qualifier_of(run, &arena, "std::vector<int>::iterator it;", "iterator", &member),
	            "a template's arguments are skipped");
	expect_text(run, "::std", qualifier_of(run, &arena, "::std::move(x);", "move", &member),
	            "a leading :: is the global scope");
	expect_text(run, "", qualifier_of(run, &arena, "auto n = v.size();", "size", &member), "a member has no qualifier");
	(void)rt_test_expect_true(run, member, dd_string_cstr("but is a member after ."));
	(void)qualifier_of(run, &arena, "p->next", "next", &member);
	(void)rt_test_expect_true(run, member, dd_string_cstr("and after ->"));
	expect_text(run, "", qualifier_of(run, &arena, "plain(x);", "plain", &member), "nothing before");
	(void)rt_test_expect_true(run, !member, dd_string_cstr("is no member"));

	(void)rt_test_expect_true(run, rt_scope_matches(dd_string_cstr("json::value"), dd_string_cstr("value")),
	                          dd_string_cstr("a scope ending with the qualifier"));
	(void)rt_test_expect_true(run, rt_scope_matches(dd_string_cstr("json::value"), dd_string_cstr("json::value")),
	                          dd_string_cstr("or the qualifier itself"));
	(void)rt_test_expect_true(run, !rt_scope_matches(dd_string_cstr("json::value"), dd_string_cstr("std")),
	                          dd_string_cstr("but not another scope"));
	(void)rt_test_expect_true(run, !rt_scope_matches(dd_string_cstr("myvalue"), dd_string_cstr("value")),
	                          dd_string_cstr("nor a name merely ending the same"));
	(void)rt_test_expect_true(run, !rt_scope_matches(dd_string_cstr("app::std"), dd_string_cstr("::std")),
	                          dd_string_cstr("a leading :: matches only the global scope's"));
	(void)rt_test_expect_true(run, rt_scope_matches(dd_string_cstr("std"), dd_string_cstr("::std")),
	                          dd_string_cstr("which it does"));
	dd_arena_free(&arena);
}

// A local or a parameter leads to where its function declares it: blocks hide what they declare once closed, a for's, a lambda's
// and a structured binding's names are theirs, and a global of the same name is not it.
static void should_resolve_locals_and_parameters(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	const uint32_t file = fixture_add(&fx, "locals.cpp",
	                                  "struct item { int path; };\n"                          // 0
	                                  "int path;\n"                                           // 1
	                                  "int f(int count)\n"                                    // 2
	                                  "{\n"                                                   // 3
	                                  "\tint path = count, hi = 3;\n"                         // 4
	                                  "\t{\n"                                                 // 5
	                                  "\t\tint inner = path;\n"                               // 6
	                                  "\t\tint hidden = inner;\n"                             // 7
	                                  "\t}\n"                                                 // 8
	                                  "\tfor (int i = 0; i < count; ++i) path += i;\n"        // 9
	                                  "\tauto add = [&](int step) { return path + step; };\n" // 10
	                                  "\tconst auto& [first, second] = pair();\n"             // 11
	                                  "\tif (count < 1 && count > hi) return hi;\n"           // 12
	                                  "\treturn path + add(1) + first + hidden;\n"            // 13
	                                  "}\n"                                                   // 14
	                                  "int g() { return path; }\n");                          // 15
	fixture_index(&fx);
	expect_lead(run, &fx, file, 6, "path", 0, "local 4", "a local declared before the block");
	expect_lead(run, &fx, file, 4, "count", 0, "local 2", "a parameter");
	expect_lead(run, &fx, file, 9, "+= i", 3, "local 9", "what a for declares");
	expect_lead(run, &fx, file, 10, "+ step", 2, "local 10", "a lambda's parameter");
	expect_lead(run, &fx, file, 10, "return path", 7, "local 4", "captured from the function");
	expect_lead(run, &fx, file, 13, "first", 0, "local 11", "a structured binding");
	expect_lead(run, &fx, file, 12, "return hi", 7, "local 4", "a declarator after a comma, not a comparison");
	expect_lead(run, &fx, file, 13, "hidden", 0, "none", "a block's local is gone once it closes");
	expect_lead(run, &fx, file, 15, "path", 0, "locals.cpp:1 ", "a global, not a member that shares its name");
	rt_resolution declared;
	(void)at(&fx, file, 4, "path", 0, &declared);
	(void)rt_test_expect_true(run, declared.found == RT_RESOLVE_LOCAL && declared.at_declaration,
	                          dd_string_cstr("a local where it is declared"));
	fixture_end(&fx);
}

// A member reached through something leads to its class, worked out from what it is reached through: a parameter, a pointer, an
// alias of a smart pointer, auto from a call or std::make_unique, a base, a member's member, a function's result, an element of a
// container. The standard library's members lead nowhere.
static void should_resolve_members_through_their_types(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	fixture_add(&fx, "shapes.h",
	            "#pragma once\n"                                     // 0
	            "#include <memory>\n"                                // 1
	            "struct shape { int area() const; int id = 0; };\n"  // 2
	            "struct circle { int area() const; int id = 0; };\n" // 3
	            "struct square : public shape { int side = 0; };\n"  // 4
	            "using shape_ptr = std::shared_ptr<shape>;\n"        // 5
	            "shape_ptr make_shape();\n"                          // 6
	            "struct holder { shape_ptr held; circle* ring = nullptr; shape_ptr get_shape() const; };\n");
	const uint32_t file =
		fixture_add(&fx, "shapes.cpp",
	                "#include \"shapes.h\"\n"                                                       // 0
	                "int shape::area() const { return id; }\n"                                      // 1
	                "int circle::area() const { return id * 2; }\n"                                 // 2
	                "int use(const shape& s, circle* c, square q, const holder& h)\n"               // 3
	                "{\n"                                                                           // 4
	                "\tshape_ptr p = make_shape();\n"                                               // 5
	                "\tauto made = make_shape();\n"                                                 // 6
	                "\tauto owned = std::make_unique<circle>();\n"                                  // 7
	                "\tstd::vector<circle> rings;\n"                                                // 8
	                "\tint total = s.area() + c->area() + p->area();\n"                             // 9
	                "\ttotal += made->area() + owned->area() + q.area();\n"                         // 10
	                "\ttotal += q.id + q.side + h.held->id + h.ring->id + h.get_shape()->area();\n" // 11
	                "\ttotal += rings[0].area() + static_cast<int>(rings.size());\n"                // 12
	                "\tfor (const auto& r : rings) total += r.area();\n"                            // 13
	                "\treturn total;\n"                                                             // 14
	                "}\n");
	fixture_index(&fx);
	expect_scope(run, &fx, file, 9, "s.area", 2, "shape", "through a reference parameter");
	expect_scope(run, &fx, file, 9, "c->area", 3, "circle", "through a pointer");
	expect_scope(run, &fx, file, 9, "p->area", 3, "shape", "through an alias of a smart pointer");
	expect_scope(run, &fx, file, 10, "made->area", 6, "shape", "through auto given a function's result");
	expect_scope(run, &fx, file, 10, "owned->area", 7, "circle", "through auto given std::make_unique");
	expect_scope(run, &fx, file, 10, "q.area", 2, "shape", "found in a base");
	expect_scope(run, &fx, file, 11, "q.id", 2, "shape", "a base's member variable");
	expect_scope(run, &fx, file, 11, "q.side", 2, "square", "the class's own");
	expect_scope(run, &fx, file, 11, "held->id", 6, "shape", "through a member");
	expect_scope(run, &fx, file, 11, "ring->id", 6, "circle", "through a member pointer");
	expect_scope(run, &fx, file, 11, "get_shape()->area", 13, "shape", "through what a member function returns");
	expect_scope(run, &fx, file, 12, "].area", 2, "circle", "an element of a container");
	expect_scope(run, &fx, file, 13, "r.area", 2, "circle", "what a range-for walks");
	expect_scope(run, &fx, file, 12, "rings.size", 6, "none", "the standard library's member leads nowhere");
	expect_scope(run, &fx, file, 1, "return id", 7, "shape", "a member written alone in a method");
	expect_scope(run, &fx, file, 2, "return id", 7, "circle", "of its own class");
	rt_resolution area;
	(void)at(&fx, file, 9, "s.area", 2, &area);
	(void)rt_test_expect_true(run, area.candidates.len == 2 && (area.candidates.p[0].flags & RT_SYMBOL_DEFINITION) != 0,
	                          dd_string_cstr("the definition first, then the declaration"));
	fixture_end(&fx);
}

// A type's names are looked up where the type is written, so review::model_ptr is review's model and not explore's; a member of a
// type the folder does not declare leads nowhere rather than to another class's; a && b(c) in a condition declares nothing; an auto
// given a qualified function's result; a base named after a template's parameter; a structured binding over a map.
static void should_resolve_types_where_they_are_written(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	fixture_add(&fx, "models.h",
	            "#include <memory>\n"
	            "namespace review { struct model { int files = 0; }; "
	            "using model_ptr = std::shared_ptr<const model>; }\n"
	            "namespace explore { struct model { int files = 0; }; "
	            "using model_ptr = std::shared_ptr<const model>; }\n"
	            "struct widget { void layout(); };\n");
	const uint32_t file = fixture_add(&fx, "use.cpp",
	                                  "#include \"models.h\"\n"
	                                  "struct holder { review::model_ptr _review; };\n"
	                                  "int use(holder& h, ui::element& e, bool ready)\n"
	                                  "{\n"
	                                  "\te.layout();\n"
	                                  "\tif (ready && check(h)) return h._review->files;\n"
	                                  "\treturn 0;\n"
	                                  "}\n");
	fixture_add(&fx, "lib/file.h",
	            "namespace platform\n{\n\tclass file\n\t{\n\tpublic:\n"
	            "\t\t[[nodiscard]] virtual uint64_t size() const = 0;\n"
	            "\t\tvirtual uint64_t read(uint8_t* buf, uint64_t buf_size) const = 0;\n\t};\n"
	            "\tusing file_ptr = std::shared_ptr<file>;\n"
	            "\tfile_ptr open_file(core::file_path path, file_open_mode mode);\n}\n");
	const uint32_t reader =
		fixture_add(&fx, "app/read.cpp",
	                "#include \"lib/file.h\"\nnamespace\n{\n"
	                "\tstd::string read_text(const core::file_path& path)\n\t{\n"
	                "\t\tconst auto handle = platform::open_file(path, platform::file_open_mode::read);\n"
	                "\t\treturn handle->read(nullptr, handle->size());\n\t}\n}\n");
	const uint32_t controls =
		fixture_add(&fx, "lib/control.h",
	                "namespace ui\n{\n\tclass control { public: void invalidate(); };\n"
	                "\ttemplate <class Derived, class Base> class control_with_features : public Base {};\n"
	                "\tclass view : public control_with_features<view, control> "
	                "{ void paint() { invalidate(); } ui::control* parent = nullptr; };\n}\n");
	const uint32_t items = fixture_add(&fx, "app/items.cpp",
	                                   "#include <map>\nstruct entry { int size_hint = 0; };\n"
	                                   "struct list_item { template <typename T> std::shared_ptr<T> as() const; };\n"
	                                   "void walk(const std::map<int, entry>& entries, const list_item& item)\n{\n"
	                                   "\tfor (const auto& [key, value] : entries) (void)value.size_hint;\n"
	                                   "\tconst auto row = item.as<entry>();\n\t(void)row->size_hint;\n}\n");
	fixture_index(&fx);
	expect_scope(run, &fx, file, 5, "->files", 2, "review::model",
	             "an alias's type looked up in the alias's namespace");
	expect_scope(run, &fx, file, 4, "e.layout", 2, "none", "a member of a type outside the folder is nothing in it");
	rt_resolution check;
	(void)at(&fx, file, 5, "check", 0, &check);
	(void)rt_test_expect_true(run, check.found != RT_RESOLVE_LOCAL,
	                          dd_string_cstr("a call in a condition is no declaration"));
	expect_scope(run, &fx, reader, 6, "->read", 2, "platform::file",
	             "through auto given a qualified function's result");
	expect_scope(run, &fx, controls, 4, "{ invalidate", 2, "ui::control",
	             "a member of the base a template parameter names");
	rt_resolution qualifier;
	(void)at(&fx, controls, 4, "ui::", 0, &qualifier);
	(void)rt_test_expect_true(run, qualifier.found == RT_RESOLVE_NONE,
	                          dd_string_cstr("a namespace qualifying a name is no link"));
	expect_scope(run, &fx, items, 5, "value.size_hint", 6, "entry", "a map's value, bound");
	expect_scope(run, &fx, items, 7, "row->size_hint", 5, "entry", "what as<entry>() makes");
	fixture_end(&fx);
}

// What a file sees through its #includes decides which of two same-named types it means; an #include not beside the file is found
// by the end of its path.
static void should_resolve_what_the_includes_reach(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	const uint32_t one_header = fixture_add(&fx, "one/gadget.h", "struct gadget { void run(); };\n");
	const uint32_t two_header = fixture_add(&fx, "two/gadget.h", "struct gadget { void stop(); };\n");
	const uint32_t one = fixture_add(&fx, "one/use.cpp", "#include \"gadget.h\"\nvoid use(gadget& g) { g.run(); }\n");
	const uint32_t app = fixture_add(&fx, "app/main.cpp",
	                                 "#include \"two/gadget.h\"\nvoid main_loop(gadget& g) { g.stop(); }\n");
	fixture_index(&fx);
	expect_lead(run, &fx, one, 1, "gadget&", 0, "one/gadget.h:0 ", "the header beside the file");
	expect_lead(run, &fx, app, 1, "gadget&", 0, "two/gadget.h:0 ", "the header its path names");
	(void)rt_test_expect_true(run, rt_resolve_include(&fx.env, app, dd_string_cstr("two/gadget.h")) == two_header,
	                          dd_string_cstr("and only what it includes: the path resolves to the included header"));
	(void)rt_test_expect_true(run, rt_resolve_include(&fx.env, one, dd_string_cstr("gadget.h")) == one_header,
	                          dd_string_cstr("an include beside its file is that file"));
	fixture_end(&fx);
}

// A name where it is declared leads to its other half: the same overload in the same class, not another class's.
static void should_resolve_a_declaration_to_its_other_half(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	const uint32_t header = fixture_add(&fx, "both.h",
	                                    "struct first { void run(); void run(int times); };\n"
	                                    "struct second { void run(); };\n");
	const uint32_t source = fixture_add(&fx, "both.cpp",
	                                    "#include \"both.h\"\n"
	                                    "void first::run() {}\n"
	                                    "void first::run(int times) {}\n"
	                                    "void second::run() {}\n");
	fixture_index(&fx);
	rt_resolution definition;
	(void)at(&fx, source, 1, "run", 0, &definition);
	(void)rt_test_expect_true(run, definition.at_declaration, dd_string_cstr("a definition is a declaration"));
	expect_text(run, "both.h:0 first", lead(&fx, &definition), "leads to its own declaration");
	(void)rt_test_expect_true(run, definition.candidates.len != 0 && definition.candidates.p[0].column == 20,
	                          dd_string_cstr("the overload taking nothing"));
	expect_lead(run, &fx, header, 0, "run(int", 0, "both.cpp:2 first", "and a declaration to its definition");
	fixture_end(&fx);
}

// A name written alone in a method is the class's member before a free function of the same name, and in nested namespaces the
// innermost's; a call is matched to the overload taking as many arguments.
static void should_resolve_names_by_scope_and_overload(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	const uint32_t file = fixture_add(&fx, "calls.cpp",
	                                  "void draw();\n"
	                                  "struct canvas { void draw(); void paint() { draw(); } };\n"
	                                  "namespace outer { void helper(); namespace inner { void helper(); "
	                                  "void go() { helper(); } } }\n"
	                                  "int pick(int a);\n"
	                                  "int pick(int a, int b);\n"
	                                  "int call() { return pick(1, 2); }\n");
	fixture_index(&fx);
	expect_lead(run, &fx, file, 1, "{ draw", 2, "calls.cpp:1 canvas", "the class's own member");
	expect_lead(run, &fx, file, 2, "{ helper", 2, "calls.cpp:2 outer::inner", "the innermost namespace's");
	expect_lead(run, &fx, file, 5, "pick", 0, "calls.cpp:4 ", "the overload taking two");
	fixture_end(&fx);
}

// The index's own tables, which its build made, and a query's own build answer alike: every name of a small folder gets the same lead
// from both.
static void should_answer_alike_from_the_index_tables_and_a_query_build(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	fixture_add(&fx, "gadget.h", "struct gadget { void run(); int id = 0; };\n");
	const uint32_t use = fixture_add(&fx, "one/use.cpp",
	                                 "#include \"gadget.h\"\n"               // 0
	                                 "int f(gadget& g, int count)\n"         // 1
	                                 "{\n"                                   // 2
	                                 "\tint path = count;\n"                 // 3
	                                 "\tif (path > 0) return g.id + path;\n" // 4
	                                 "\treturn path;\n"                      // 5
	                                 "}\n");                                 // 6
	fixture_index(&fx);
	rt_resolve_env query_env = fx.env;
	query_env.tables = NULL;
	const struct
	{
		uint32_t line;
		const char* needle;
		size_t offset;
	} queries[] = {{1, "gadget&", 0}, {3, "count", 0},       {4, "path", 0},
	               {4, "g.id", 2},    {5, "return path", 7}, {5, "path", 0}};
	for (size_t q = 0; q < sizeof queries / sizeof queries[0]; ++q)
	{
		rt_resolution from_index;
		rt_resolution from_query;
		const dd_status a = at(&fx, use, queries[q].line, queries[q].needle, queries[q].offset, &from_index);
		const dd_status b = at_in(&fx, &query_env, use, queries[q].line, queries[q].needle, queries[q].offset,
		                          &from_query);
		(void)rt_test_expect_true(run, a == DD_OK && b == DD_OK, dd_string_cstr("both tables answer the query"));
		(void)rt_test_expect_equal_string(run, lead(&fx, &from_query), lead(&fx, &from_index),
		                                  dd_string_cstr("the index's tables and a query's build give the same lead"));
	}
	expect_lead(run, &fx, use, 4, "path", 0, "local 3", "a local, from the index's tables");
	fixture_end(&fx);
}

static void should_link_only_unique_same_language_definitions(rt_test_run* run)
{
	fixture fx;
	fixture_begin(&fx, run);
	const uint32_t source = fixture_add(&fx, "use.py", "send(Packet())\nlog()\n");
	const uint32_t model = fixture_add(&fx, "model.py", "class Packet:\n    pass\ndef send(p):\n    pass\ndef log():\n    pass\n");
	(void)fixture_add(&fx, "other.py", "def log():\n    pass\n");
	(void)fixture_add(&fx, "other.rs", "fn send() {}\nstruct Foreign;\n");
	fixture_index(&fx);
	if (!fx.failed)
	{
		const dd_string path = fx.sources[source].path;
		rt_resolution res = {0};
		if (rt_test_expect_true(run, rt_resolve_indexed_link(&fx.env, path, 0, 0, dd_string_cstr("send"), &res),
		                        dd_string_cstr("a Rust namesake does not hide a Python function")))
			expect_text(run, "model.py:2 ", lead(&fx, &res), "the call leads to its definition");
		if (rt_test_expect_true(run, rt_resolve_indexed_link(&fx.env, path, 0, 5, dd_string_cstr("Packet"), &res),
		                        dd_string_cstr("the type is a link")))
			expect_text(run, "model.py:0 ", lead(&fx, &res), "the constructor leads to the class");
		(void)rt_test_expect_true(run, !rt_resolve_indexed_link(&fx.env, path, 1, 0, dd_string_cstr("log"), &res),
		                          dd_string_cstr("ambiguous definitions are left for F12"));
		(void)rt_test_expect_true(run, !rt_resolve_indexed_link(&fx.env, path, 2, 0, dd_string_cstr("Foreign"), &res),
		                          dd_string_cstr("another language alone is not a match"));
		(void)rt_test_expect_true(run, !rt_resolve_indexed_link(&fx.env, fx.sources[model].path, 0, 6,
		                                                        dd_string_cstr("Packet"), &res),
		                          dd_string_cstr("the definition is not a link to itself"));
	}
	fixture_end(&fx);
}

static void should_link_only_unique_same_language_definitions_case(dd_test* t)
{
	rt_test_case(t, should_link_only_unique_same_language_definitions);
}

static void should_read_the_qualifier_before_a_name_case(dd_test* t)
{
	rt_test_case(t, should_read_the_qualifier_before_a_name);
}

static void should_resolve_locals_and_parameters_case(dd_test* t)
{
	rt_test_case(t, should_resolve_locals_and_parameters);
}

static void should_resolve_members_through_their_types_case(dd_test* t)
{
	rt_test_case(t, should_resolve_members_through_their_types);
}

static void should_resolve_types_where_they_are_written_case(dd_test* t)
{
	rt_test_case(t, should_resolve_types_where_they_are_written);
}

static void should_resolve_what_the_includes_reach_case(dd_test* t)
{
	rt_test_case(t, should_resolve_what_the_includes_reach);
}

static void should_resolve_a_declaration_to_its_other_half_case(dd_test* t)
{
	rt_test_case(t, should_resolve_a_declaration_to_its_other_half);
}

static void should_resolve_names_by_scope_and_overload_case(dd_test* t)
{
	rt_test_case(t, should_resolve_names_by_scope_and_overload);
}

static void should_answer_alike_from_the_index_tables_and_a_query_build_case(dd_test* t)
{
	rt_test_case(t, should_answer_alike_from_the_index_tables_and_a_query_build);
}

static const dd_test_case resolve_cases[] = {
	{"should_read_the_qualifier_before_a_name", should_read_the_qualifier_before_a_name_case},
	{"should_link_only_unique_same_language_definitions", should_link_only_unique_same_language_definitions_case},
	{"should_resolve_locals_and_parameters", should_resolve_locals_and_parameters_case},
	{"should_resolve_members_through_their_types", should_resolve_members_through_their_types_case},
	{"should_resolve_types_where_they_are_written", should_resolve_types_where_they_are_written_case},
	{"should_resolve_what_the_includes_reach", should_resolve_what_the_includes_reach_case},
	{"should_resolve_a_declaration_to_its_other_half", should_resolve_a_declaration_to_its_other_half_case},
	{"should_resolve_names_by_scope_and_overload", should_resolve_names_by_scope_and_overload_case},
	{"should_answer_alike_from_the_index_tables_and_a_query_build", should_answer_alike_from_the_index_tables_and_a_query_build_case},
};

const dd_test_suite rt_resolve_suite = {"resolve", resolve_cases, sizeof resolve_cases / sizeof resolve_cases[0]};
