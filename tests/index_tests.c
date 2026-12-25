// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The index cases of tests_cpp.cpp that need files, the app's state or this repository's own sources: the files kept apart, a file
// reparsed, a file's declarations, ranges, enclosing scopes and includes, and the repository. Then the packed block itself: the sizes
// of its records, the same index from one worker and from several, and the app's readers over it. The parser's cases of one text are
// in rt_cparse_tests.c.

#include "rt_index.h"

#include "rt_test_support.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_path.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/pool.h"

#include <stdio.h>
#include <string.h>

// Writes text to a file of the test's folder, and names it as an index source: its path and its size.
static bool write_source(rt_test_run* run, const char* name, const char* text, rt_source* out)
{
	dd_string path = {0};
	if (!rt_test_file(run, dd_string_cstr(name), &path)) return false;
	if (!rt_test_write_file(run, path, dd_string_bytes(dd_string_cstr(text)))) return false;
	out->path = path;
	out->size = strlen(text);
	return true;
}

// The index of sources, built on pool (null: the caller alone). The caller frees the block; null when the build fails.
static const dd_block* build(rt_test_run* run, const rt_source* sources, size_t count, sys_pool* pool)
{
	const dd_block* block = NULL;
	const dd_status st = rt_index_scan((rt_source_view){sources, count}, pool, &block);
	if (!rt_test_expect_true(run, st == DD_OK && block != NULL, dd_string_cstr("the index is built"))) return NULL;
	return block;
}

// The symbols of block called name, in scratch: their number, and the views in *found.
static size_t count_named(rt_test_run* run, const dd_block* block, const char* name, rt_symbol_view* found)
{
	*found = (rt_symbol_view){0};
	if (rt_index_find_in(block, dd_string_cstr(name), rt_test_arena(run), found) != DD_OK) return 0;
	return found->len;
}

// The symbols the app's readers give for name, in scratch: their number.
static size_t app_count(rt_test_run* run, const char* name)
{
	rt_symbol_view found = {0};
	if (rt_index_find(dd_string_cstr(name), rt_test_arena(run), &found) != DD_OK) return 0;
	return found.len;
}

static void should_keep_symbols_from_two_files_apart(rt_test_run* run)
{
	rt_source files[2];
	if (!write_source(run, "a.cpp", "void shared() {}", &files[0]) ||
	    !write_source(run, "b.cpp", "void shared() {}", &files[1]))
		return;

	const dd_block* both = build(run, files, 2, NULL);
	if (both == NULL) return;
	rt_symbol_view found = {0};
	if (rt_test_expect_equal_size(run, 2, count_named(run, both, "shared", &found),
	                              dd_string_cstr("an overload set, not one symbol")))
	{
		(void)rt_test_expect_true(run, found.p[0].file != found.p[1].file, dd_string_cstr("from different files"));
	}
	rt_block_free(both);

	// The index of one file is the other file's alone: removing a file leaves the other.
	const dd_block* only_b = build(run, &files[1], 1, NULL);
	if (only_b != NULL)
	{
		(void)rt_test_expect_equal_size(run, 1, count_named(run, only_b, "shared", &found),
		                                dd_string_cstr("and removing one leaves the other"));
	}
	rt_block_free(only_b);
}

static void check_workspace_symbol(rt_test_run* run, const char* name, const char* scope)
{
	dd_test* t = rt_test_of(run);
	DD_EXPECT_OK(t, rt_quick_query(RT_PREFIX_WORKSPACE_SYMBOL, dd_string_cstr(name), (dd_string){0}, 1));
	size_t count = 0;
	const rt_quick_row* rows = rt_quick_rows(&count);
	if (scope == NULL) DD_EXPECT_EQ_U64(t, 0, count);
	else if (DD_EXPECT_EQ_U64(t, 1, count))
	{
		const dd_string description = rt_quick_text(rows[0].description);
		DD_EXPECT(t, description.len > strlen(scope) && memcmp(description.p, scope, strlen(scope)) == 0);
	}
}

static void should_replace_a_file_when_it_is_reparsed(rt_test_run* run)
{
	rt_source file;
	if (!write_source(run, "a.cpp", "namespace api { struct Client { void first() {} }; }", &file)) return;
	const dd_block* frozen = build(run, &file, 1, NULL);
	if (frozen == NULL) return;

	// The app's readers see the block as the state holds it: through the state's input, which the test sets and restores.
	rt_index_state* state = &rt_state()->index;
	rt_input* saved = state->input;
	rt_input* slot = NULL;
	for (size_t k = 0; k < RT_INDEX_VERSIONS && slot == NULL; ++k)
	{
		if (rt_input_is_free(&state->versions[k])) slot = &state->versions[k];
	}
	if (!rt_test_expect_true(run, slot != NULL, dd_string_cstr("a free version of the index"))) return;
	rt_input_init(slot, frozen);
	state->input = slot;

	(void)rt_test_expect_equal_size(run, 1, app_count(run, "first"), dd_string_cstr("the frozen declaration is found"));
	(void)rt_test_expect_equal_size(run, 1, rt_index_frozen_count(), dd_string_cstr("one frozen file"));
	check_workspace_symbol(run, "first", "api::Client");

	// The document is edited: its overlay replaces the file's declarations, and the frozen ones are no longer found.
	const dd_string text = dd_string_cstr("namespace api { struct Server { void second() {} }; }");
	rt_index_worker worker;
	memset(&worker, 0, sizeof worker);
	const dd_block* overlay = NULL;
	const dd_status built = rt_index_overlay_block((rt_source_view){&file, 1}, &text, &worker, &overlay);
	rt_index_worker_free(&worker);
	if (rt_test_expect_true(run, built == DD_OK && overlay != NULL, dd_string_cstr("the overlay is built")))
	{
		rt_state()->symbols.symbols = overlay;
		check_workspace_symbol(run, "second", "api::Server");
		check_workspace_symbol(run, "first", NULL);
		(void)rt_test_expect_equal_size(run, 0, app_count(run, "first"), dd_string_cstr("the old symbols are gone"));
		(void)rt_test_expect_equal_size(run, 1, app_count(run, "second"), dd_string_cstr("the new symbol is found"));
		(void)rt_test_expect_equal_size(run, 1, rt_index_file_count(), dd_string_cstr("and nothing is counted twice"));
		rt_state()->symbols.symbols = NULL;
		rt_block_free(overlay);
	}

	const dd_string empty = {0};
	overlay = NULL;
	if (DD_EXPECT_OK(rt_test_of(run), rt_index_overlay_block((rt_source_view){&file, 1}, &empty, &worker, &overlay)))
	{
		rt_state()->symbols.symbols = overlay;
		check_workspace_symbol(run, "first", NULL);
		rt_state()->symbols.symbols = NULL;
		rt_block_free(overlay);
	}
	rt_index_worker_free(&worker);
	rt_quick_free();

	// The document is closed and nothing was indexed: the app has no declarations at all.
	state->input = saved;
	rt_input_release(slot);
	(void)rt_test_expect_equal_size(run, 0, app_count(run, "first"), dd_string_cstr("the index is empty again"));
	(void)rt_test_expect_equal_size(run, 0, rt_index_file_count(), dd_string_cstr("and has no file"));
}

static void should_record_declaration_ranges_enclosing_scopes_and_includes(rt_test_run* run)
{
	rt_source file;
	if (!write_source(run, "engine.cpp",
	                  "#include \"widget.h\"\n"
	                  "#include <vector>\n"
	                  "namespace demo {\n"
	                  "struct Engine {\n"
	                  "\tint run(int x) {\n"
	                  "\t\tint y = x + 1;\n"
	                  "\t\treturn y;\n"
	                  "\t}\n"
	                  "\tvoid stop() {\n"
	                  "\t}\n"
	                  "};\n"
	                  "}\n",
	                  &file))
		return;
	const dd_block* block = build(run, &file, 1, NULL);
	if (block == NULL) return;

	rt_include_view includes = rt_index_includes_in(block, 0);
	if (rt_test_expect_equal_size(run, 2, includes.len, dd_string_cstr("captures both local and angled #includes")))
	{
		(void)rt_test_expect_equal_string(run, dd_string_cstr("widget.h"), rt_index_name_in(block, includes.p[0].name),
		                                  dd_string_cstr("first include name"));
		(void)rt_test_expect_true(run, includes.p[0].angled == 0, dd_string_cstr("local include is not angled"));
		(void)rt_test_expect_equal_string(run, dd_string_cstr("vector"), rt_index_name_in(block, includes.p[1].name),
		                                  dd_string_cstr("second include name"));
		(void)rt_test_expect_true(run, includes.p[1].angled == 1, dd_string_cstr("system include is angled"));
	}

	// Line 6 (0-based) is inside demo -> Engine -> run
	const rt_symbol_view symbols = rt_index_in_file_in(block, 0);
	rt_symbol_view chain = {0};
	(void)rt_index_enclosing_chain(symbols, 6, rt_test_arena(run), &chain);
	if (rt_test_expect_equal_size(run, 3, chain.len,
	                              dd_string_cstr("enclosing symbols are namespace, struct and function")))
	{
		(void)rt_test_expect_equal_string(run, dd_string_cstr("demo"), rt_index_name_in(block, chain.p[0].name),
		                                  dd_string_cstr("outermost scope is namespace"));
		(void)rt_test_expect_equal_string(run, dd_string_cstr("Engine"), rt_index_name_in(block, chain.p[1].name),
		                                  dd_string_cstr("middle scope is struct"));
		(void)rt_test_expect_equal_string(run, dd_string_cstr("run"), rt_index_name_in(block, chain.p[2].name),
		                                  dd_string_cstr("innermost scope is function"));
	}

	// Changed line 6 hits Engine and run, not stop
	const int32_t changed[1] = {6};
	rt_symbol_view hit = {0};
	(void)rt_index_changed_symbols(symbols, changed, 1, rt_test_arena(run), &hit);
	bool saw_run = false;
	bool saw_stop = false;
	for (size_t i = 0; i < hit.len; ++i)
	{
		const dd_string name = rt_index_name_in(block, hit.p[i].name);
		if (dd_string_eq(name, dd_string_cstr("run"))) saw_run = true;
		if (dd_string_eq(name, dd_string_cstr("stop"))) saw_stop = true;
	}
	(void)rt_test_expect_true(run, saw_run, dd_string_cstr("changed_symbols reports modified function"));
	(void)rt_test_expect_true(run, !saw_stop, dd_string_cstr("changed_symbols ignores untouched sibling function"));
	rt_block_free(block);
}

static void should_index_this_repository(rt_test_run* run)
{
	// The C sources of this repository, in the folder the tests run from. Without that folder there is nothing to read, and the test
	// passes, as an installed copy's suite does.
	const dd_string folder = dd_string_cstr("src");
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_block* listing = NULL;
	dd_pack pack = dd_pack_alloc(rt_alloc());
	if (sys_listing_list(folder, true, rt_test_arena(run), &pack, &listing, &error) != DD_OK) return;

	dd_arena* arena = rt_test_arena(run);
	size_t entries = 0;
	const sys_entry* records = sys_listing_entries(listing, &entries);
	rt_source* sources = dd_arena_alloc(arena, (entries != 0 ? entries : 1) * sizeof *sources, _Alignof(rt_source));
	size_t count = 0;
	uint64_t bytes = 0;
	bool joined = sources != NULL;
	for (size_t i = 0; joined && i < entries; ++i)
	{
		if ((records[i].flags & SYS_STATE_DIRECTORY) != 0) continue;
		const dd_string name = sys_listing_name(listing, &records[i]);
		if (rt_code_language_of(name) == RT_LANG_NONE) continue;
		dd_string path = {0};
		joined = rt_path_join(arena, folder, name, &path) == DD_OK;
		sources[count].path = path;
		sources[count].size = records[i].size;
		bytes += records[i].size;
		++count;
	}
	rt_block_free(listing);
	if (!rt_test_expect_true(run, joined, dd_string_cstr("the sources are listed"))) return;

	const dd_block* block = build(run, sources, count, NULL);
	if (block == NULL) return;

	size_t symbol_count = 0;
	(void)rt_index_symbols_in(block, &symbol_count);
	(void)rt_test_expect_true(run, count > 20, dd_string_cstr("more than twenty sources"));
	(void)rt_test_expect_true(run, symbol_count > 1000, dd_string_cstr("more than a thousand declarations"));
	(void)rt_test_expect_true(run, bytes > 100 * 1024, dd_string_cstr("over 100 KB of real source"));

	// Each of these is a declaration the parser has to get right, by its name and its scope
	static const struct
	{
		const char* name;
		const char* scope;
	} expected[] = {
		{"rt_index_scan", ""}, {"rt_cparse_file", ""}, {"rt_lex_next", ""}, {"rt_names_id", ""}, {"rt_symbol", ""},
	};
	for (size_t e = 0; e < sizeof expected / sizeof expected[0]; ++e)
	{
		rt_symbol_view found = {0};
		(void)count_named(run, block, expected[e].name, &found);
		bool matched = false;
		for (size_t k = 0; k < found.len && !matched; ++k)
		{
			matched = dd_string_eq(rt_index_name_in(block, found.p[k].scope), dd_string_cstr(expected[e].scope));
		}
		(void)rt_test_expect_true(run, matched, dd_string_cstr(expected[e].name));
	}
	rt_block_free(block);
}

static void should_read_a_files_path_language_and_id(rt_test_run* run)
{
	rt_source file;
	if (!write_source(run, "reader.cpp", "int x;", &file)) return;
	const dd_block* block = build(run, &file, 1, NULL);
	if (block == NULL) return;

	(void)rt_test_expect_equal_string(run, file.path, rt_index_file_in(block, 0), dd_string_cstr("the path"));
	(void)rt_test_expect_true(run, rt_index_language_in(block, 0) == RT_LANG_CPP, dd_string_cstr("a C++ file"));
	uint32_t id = 99;
	(void)rt_test_expect_true(run, rt_index_find_file_in(block, file.path, &id) && id == 0,
	                          dd_string_cstr("found by its path"));
	(void)rt_test_expect_equal_string(run, dd_string_cstr(""), rt_index_name_in(block, 0),
	                                  dd_string_cstr("name 0 is the empty text"));
	rt_block_free(block);
}

// The files are found as rt_path_compare matches paths: a spelling in another case finds the file where the file system
// ignores case (Windows and macOS), and the files whose case orders them apart from their bytes are found too.
static void should_find_a_file_by_its_path_as_paths_compare(rt_test_run* run)
{
	rt_source files[] = {
		{dd_string_cstr("no-such-folder\\Beta.cpp"), 1},
		{dd_string_cstr("no-such-folder\\alpha.cpp"), 1},
		{dd_string_cstr("no-such-folder\\Gamma.cpp"), 1},
		{dd_string_cstr("no-such-folder\\delta.cpp"), 1},
	};
	const size_t count = sizeof files / sizeof files[0];
	const dd_block* block = build(run, files, count, NULL);
	if (block == NULL) return;
	for (uint32_t f = 0; f < count; ++f)
	{
		uint32_t id = 99;
		(void)rt_test_expect_true(run, rt_index_find_file_in(block, files[f].path, &id) && id == f, files[f].path);
	}
	const dd_string upper = dd_string_cstr("NO-SUCH-FOLDER\\ALPHA.CPP");
	uint32_t id = 99;
	const bool found = rt_index_find_file_in(block, upper, &id);
	const bool same = rt_path_compare(upper, files[1].path) == 0;
	(void)rt_test_expect_true(run, found == same && (!found || id == 1),
	                          dd_string_cstr("another case finds the file where paths ignore case"));
	rt_block_free(block);
}

static void should_keep_a_file_that_cannot_be_read_without_symbols(rt_test_run* run)
{
	rt_source file = {dd_string_cstr("no-such-folder\\missing.cpp"), 10};
	const dd_block* block = build(run, &file, 1, NULL);
	if (block == NULL) return;

	(void)rt_test_expect_equal_size(run, 1, rt_index_file_count_in(block), dd_string_cstr("the file keeps its id"));
	size_t symbol_count = 1;
	(void)rt_index_symbols_in(block, &symbol_count);
	(void)rt_test_expect_equal_size(run, 0, symbol_count, dd_string_cstr("and has no declarations"));
	(void)rt_test_expect_equal_string(run, file.path, rt_index_file_in(block, 0), dd_string_cstr("and its path"));
	rt_block_free(block);
}

static void should_index_no_sources_as_an_empty_index(rt_test_run* run)
{
	const dd_block* block = build(run, NULL, 0, NULL);
	if (block == NULL) return;
	(void)rt_test_expect_equal_size(run, 0, rt_index_file_count_in(block), dd_string_cstr("no files"));
	size_t symbol_count = 1;
	(void)rt_index_symbols_in(block, &symbol_count);
	(void)rt_test_expect_equal_size(run, 0, symbol_count, dd_string_cstr("no declarations"));
	rt_block_free(block);
}

static void should_pack_32_bytes_a_declaration_and_12_bytes_an_include(rt_test_run* run)
{
	rt_source file;
	if (!write_source(run, "layout.cpp", "void a() {}\nvoid b() {}\n#include \"x.h\"\n", &file)) return;
	const dd_block* block = build(run, &file, 1, NULL);
	if (block == NULL) return;

	const rt_index_head* head = (const rt_index_head*)block;
	(void)rt_test_expect_equal_size(run, 32, sizeof(rt_symbol), dd_string_cstr("a declaration is 32 bytes"));
	(void)rt_test_expect_equal_size(run, 12, sizeof(rt_include), dd_string_cstr("an include is 12 bytes"));
	(void)rt_test_expect_equal_size(run, 2, head->symbol_count, dd_string_cstr("two declarations"));
	(void)rt_test_expect_equal_size(run, 2, head->symbols.count, dd_string_cstr("two declarations in the span"));
	(void)rt_test_expect_equal_size(run, 2 * 32, (size_t)head->symbols.count * sizeof(rt_symbol),
	                                dd_string_cstr("the block holds 32 bytes a declaration"));
	(void)rt_test_expect_equal_size(run, 1, head->include_count, dd_string_cstr("one include"));
	(void)rt_test_expect_equal_size(run, 1, head->includes.count, dd_string_cstr("one include in the span"));
	(void)rt_test_expect_equal_size(run, 12, (size_t)head->includes.count * sizeof(rt_include),
	                                dd_string_cstr("the block holds 12 bytes an include"));
	rt_block_free(block);
}

static void should_give_the_same_index_from_one_worker_and_from_several(rt_test_run* run)
{
	enum
	{
		DETERMINISM_FILES = 40, // at least RT_INDEX_PARALLEL_MIN, so the pool parses them
	};
	rt_source files[DETERMINISM_FILES];
	for (size_t i = 0; i < DETERMINISM_FILES; ++i)
	{
		char name[32];
		char text[256];
		(void)snprintf(name, sizeof name, "det_%02zu.cpp", i);
		(void)snprintf(text, sizeof text,
		               "struct Type%zu {\n\tint member%zu;\n};\nvoid run%zu(int x) { if (x) { helper%zu(); } }\n"
		               "#include \"inc%zu.h\"\n",
		               i, i, i, i % 7, i);
		if (!write_source(run, name, text, &files[i])) return;
	}

	const dd_block* one = build(run, files, DETERMINISM_FILES, NULL);
	sys_pool pool;
	memset(&pool, 0, sizeof pool);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!rt_test_expect_true(run, sys_pool_start(&pool, 4, &error) == DD_OK,
	                         dd_string_cstr("a four-participant pool starts")))
	{
		rt_block_free(one);
		return;
	}
	const dd_block* many = build(run, files, DETERMINISM_FILES, &pool);
	sys_pool_stop(&pool);
	if (one != NULL && many != NULL)
	{
		(void)rt_test_expect_equal_size(run, one->size, many->size, dd_string_cstr("the same size"));
		(void)rt_test_expect_true(run, one->size == many->size && memcmp(one, many, one->size) == 0,
		                          dd_string_cstr("the same bytes, so the same sorted names and ids"));
	}
	rt_block_free(one);
	rt_block_free(many);
}

static void should_keep_symbols_from_two_files_apart_case(dd_test* t)
{
	rt_test_case(t, should_keep_symbols_from_two_files_apart);
}

static void should_replace_a_file_when_it_is_reparsed_case(dd_test* t)
{
	rt_test_case(t, should_replace_a_file_when_it_is_reparsed);
}

static void should_record_declaration_ranges_enclosing_scopes_and_includes_case(dd_test* t)
{
	rt_test_case(t, should_record_declaration_ranges_enclosing_scopes_and_includes);
}

static void should_index_this_repository_case(dd_test* t)
{
	rt_test_case(t, should_index_this_repository);
}

static void should_read_a_files_path_language_and_id_case(dd_test* t)
{
	rt_test_case(t, should_read_a_files_path_language_and_id);
}

static void should_find_a_file_by_its_path_as_paths_compare_case(dd_test* t)
{
	rt_test_case(t, should_find_a_file_by_its_path_as_paths_compare);
}

static void should_keep_a_file_that_cannot_be_read_without_symbols_case(dd_test* t)
{
	rt_test_case(t, should_keep_a_file_that_cannot_be_read_without_symbols);
}

static void should_index_no_sources_as_an_empty_index_case(dd_test* t)
{
	rt_test_case(t, should_index_no_sources_as_an_empty_index);
}

static void should_pack_32_bytes_a_declaration_and_12_bytes_an_include_case(dd_test* t)
{
	rt_test_case(t, should_pack_32_bytes_a_declaration_and_12_bytes_an_include);
}

static void should_give_the_same_index_from_one_worker_and_from_several_case(dd_test* t)
{
	rt_test_case(t, should_give_the_same_index_from_one_worker_and_from_several);
}

static const dd_test_case index_cases[] = {
	{"should_keep_symbols_from_two_files_apart", should_keep_symbols_from_two_files_apart_case},
	{"should_replace_a_file_when_it_is_reparsed", should_replace_a_file_when_it_is_reparsed_case},
	{"should_record_declaration_ranges_enclosing_scopes_and_includes",
     should_record_declaration_ranges_enclosing_scopes_and_includes_case},
	{"should_index_this_repository", should_index_this_repository_case},
	{"should_read_a_files_path_language_and_id", should_read_a_files_path_language_and_id_case},
	{"should_find_a_file_by_its_path_as_paths_compare", should_find_a_file_by_its_path_as_paths_compare_case},
	{"should_keep_a_file_that_cannot_be_read_without_symbols",
     should_keep_a_file_that_cannot_be_read_without_symbols_case},
	{"should_index_no_sources_as_an_empty_index", should_index_no_sources_as_an_empty_index_case},
	{"should_pack_32_bytes_a_declaration_and_12_bytes_an_include",
     should_pack_32_bytes_a_declaration_and_12_bytes_an_include_case},
	{"should_give_the_same_index_from_one_worker_and_from_several",
     should_give_the_same_index_from_one_worker_and_from_several_case},
};

const dd_test_suite rt_index_suite = {"index", index_cases, sizeof index_cases / sizeof index_cases[0]};
