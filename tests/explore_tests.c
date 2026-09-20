// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Explore cases (tests_cpp.cpp's explore cases): a huge workspace's treemap culled, a polyglot workspace's graphs,
// Rust and Python complexity, temporal coupling mined from git, Tarjan's cycles, the matrix and the change briefing,
// includes that make no false cycle, and Rust modules kept to their crate. Then the model refused whole in any arena
// too small for it, the job's input block packed and read back, and the agent's documents written over a model.

#include "rt_explore.h"

#include "rt_test_support.h"

#include "rt_alloc.h"
#include "rt_app.h"
#include "rt_code.h"
#include "rt_git.h"
#include "rt_index.h"
#include "rt_job.h"
#include "rt_path.h"

#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/json_write.h"

#include <stdio.h>
#include <string.h>

// ---- A workspace on disk ------------------------------------------------------------------------------------------------

enum
{
	WS_FILES_MAX = 16,
	JSON_STORAGE = 256 * 1024,
};

// A case's workspace: its folder, the files listed in it, and those of them the index reads.
typedef struct workspace
{
	rt_test_run* run;
	dd_string root;
	rt_explore_file_snap files[WS_FILES_MAX];
	size_t file_count;
	rt_source sources[WS_FILES_MAX];
	size_t source_count;
	bool ok;
} workspace;

static bool make_folder(rt_test_run* run, const dd_string path)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status st = sys_dir_create_chain(path, &error);
	return rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the case's folder is made"));
}

// The name after the last '/' of rel.
static dd_string leaf_of(const dd_string rel)
{
	size_t cut = rel.len;
	while (cut > 0 && rel.p[cut - 1] != '/')
	{
		--cut;
	}
	return dd_string_make(rel.p + cut, rel.len - cut);
}

static bool ws_start(rt_test_run* run, const char* name, workspace* ws)
{
	memset(ws, 0, sizeof *ws);
	ws->run = run;
	ws->ok = rt_test_file(run, dd_string_cstr(name), &ws->root) && make_folder(run, ws->root);
	return ws->ok;
}

// The path of rel under the workspace, in the case's arena; empty when it cannot be made.
static dd_string ws_path(workspace* ws, const char* rel)
{
	dd_string path = dd_string_make(NULL, 0);
	if (rt_path_join(rt_test_arena(ws->run), ws->root, dd_string_cstr(rel), &path) != DD_OK)
	{
		ws->ok = false;
	}
	return path;
}

// Lists rel in the workspace at bytes (zero: its text's size). A text is written there, with the folders above it, and
// is read by the index when indexed; a null text lists a file that is never written.
static void ws_add(workspace* ws, const char* rel, const char* text, const uint64_t bytes, const bool indexed)
{
	if (!ws->ok || ws->file_count == WS_FILES_MAX)
	{
		ws->ok = false;
		return;
	}
	const dd_string path = ws_path(ws, rel);
	if (!ws->ok)
	{
		return;
	}
	if (text != NULL)
	{
		size_t cut = path.len;
		while (cut > 0 && path.p[cut - 1] != '\\' && path.p[cut - 1] != '/')
		{
			--cut;
		}
		if ((cut > 1 && !make_folder(ws->run, dd_string_make(path.p, cut - 1))) ||
		    !rt_test_write_file(ws->run, path, dd_string_bytes(dd_string_cstr(text))))
		{
			ws->ok = false;
			return;
		}
	}
	rt_explore_file_snap* f = &ws->files[ws->file_count++];
	f->path = path;
	f->rel_path = dd_string_cstr(rel);
	f->name = leaf_of(f->rel_path);
	f->bytes = bytes != 0 ? bytes : (text != NULL ? strlen(text) : 0);
	f->modified = 0;
	if (indexed && text != NULL)
	{
		ws->sources[ws->source_count].path = path;
		ws->sources[ws->source_count].size = strlen(text);
		++ws->source_count;
	}
}

// The index of the workspace's indexed files; null, with the case failed, when it cannot be built.
static const dd_block* ws_index(workspace* ws)
{
	const dd_block* block = NULL;
	const dd_status st = rt_index_scan((rt_source_view){ws->sources, ws->source_count}, NULL, &block);
	if (!rt_test_expect_true(ws->run, st == DD_OK && block != NULL, dd_string_cstr("the index is built")))
	{
		rt_block_free(block);
		return NULL;
	}
	return block;
}

static rt_explore_request ws_request(const workspace* ws, const char* name, const dd_block* index)
{
	rt_explore_request req;
	memset(&req, 0, sizeof req);
	req.root_path = ws->root;
	req.root_name = dd_string_cstr(name);
	req.files = ws->files;
	req.file_count = ws->file_count;
	req.index = index;
	return req;
}

static const dd_block* build(rt_test_run* run, const rt_explore_request* req)
{
	const dd_block* model = NULL;
	const dd_status st = rt_explore_model_build(req, rt_test_arena(run), &model);
	if (!rt_test_expect_true(run, st == DD_OK && rt_explore_head_of(model) != NULL, dd_string_cstr("the model is built")))
	{
		rt_block_free(model);
		return NULL;
	}
	return model;
}

static bool text_is(const dd_string text, const char* value)
{
	const size_t len = strlen(value);
	return text.len == len && (len == 0 || memcmp(text.p, value, len) == 0);
}

static bool contains(const dd_string text, const char* needle)
{
	const size_t len = strlen(needle);
	if (len == 0)
	{
		return true;
	}
	for (size_t i = 0; i + len <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle, len) == 0)
		{
			return true;
		}
	}
	return false;
}

// ---- The cases --------------------------------------------------------------------------------------------------------

static void should_build_explore_model_and_cull_large_treemap(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	enum
	{
		MODULES = 20,
		PER_MODULE = 200,
		FILES = MODULES * PER_MODULE,
	};
	const uint32_t today = (uint32_t)rt_code_unix_to_day(1765324800);
	rt_explore_file_snap* files = dd_arena_array(arena, FILES, sizeof *files, _Alignof(rt_explore_file_snap));
	if (!rt_test_expect_true(run, files != NULL, dd_string_cstr("the listing fits")))
	{
		return;
	}
	// 4,000 files across 20 modules: the treemap of a large codebase is culled, and its hotspots ranked
	char text[96];
	for (int m = 0; m < MODULES; ++m)
	{
		for (int f = 0; f < PER_MODULE; ++f)
		{
			rt_explore_file_snap* s = &files[m * PER_MODULE + f];
			const char* ext = f % 3 == 0 ? "h" : "cpp";
			(void)snprintf(text, sizeof text, "mod%02d/file_%03d.%s", m, f, ext);
			s->rel_path = dd_arena_string(arena, dd_string_cstr(text));
			s->name = leaf_of(s->rel_path);
			(void)snprintf(text, sizeof text, "C:\\big\\mod%02d\\file_%03d.%s", m, f, ext);
			s->path = dd_arena_string(arena, dd_string_cstr(text));
			s->bytes = (uint64_t)(500 + (f * 37) % 20000);
			s->modified = (int64_t)txt_date_from_days(today - (uint32_t)(f % 30)).intervals;
		}
	}
	rt_explore_request req;
	memset(&req, 0, sizeof req);
	req.root_path = dd_string_cstr("C:\\big");
	req.root_name = dd_string_cstr("big");
	req.today = today;
	req.files = files;
	req.file_count = FILES;

	const dd_block* model = build(run, &req);
	if (model == NULL)
	{
		return;
	}
	size_t count = 0;
	(void)rt_explore_files(model, &count);
	rt_test_expect_equal_size(run, FILES, count, dd_string_cstr("stores all 4000 files"));
	(void)rt_explore_hotspots(model, &count);
	rt_test_expect_true(run, count <= 400 && count != 0, dd_string_cstr("caps hotspot scatter plot at 400"));
	(void)rt_explore_days(model, &count);
	rt_test_expect_true(run, count != 0, dd_string_cstr("populates mtime timeline fallback"));

	rt_explore_tiles tiles = {NULL, 0};
	const rt_explore_rect bounds = {0, 0, 640, 480};
	const dd_status st = rt_explore_layout_treemap(model, 0, bounds, 18, 4, arena, &tiles);
	rt_test_expect_true(run, st == DD_OK && tiles.len != 0 && tiles.len < 2000,
	                    dd_string_cstr("detail culling keeps rendered treemap tile count bounded for huge codebases"));
	rt_block_free(model);
}

static void should_prioritize_code_and_polyglot_graphs_in_explore(rt_test_run* run)
{
	workspace ws;
	if (!ws_start(run, "demo", &ws))
	{
		return;
	}
	ws_add(&ws, "Cargo.toml", "[package]\nname = \"demo_crate\"\n[dependencies]\n", 48, false);
	ws_add(&ws, "Core.csproj", "<Project Sdk=\"Microsoft.NET.Sdk\"></Project>\n", 48, false);
	ws_add(&ws, "src/client/mod.rs", "pub struct Client {}\n", 25000, true);
	ws_add(&ws, "src/main.rs", "use crate::client::Client;\nfn main() {}\n", 25000, true);
	ws_add(&ws, "cs/Cache.cs", "namespace Acme.Cache;\npublic class CacheStore {}\n", 25000, true);
	ws_add(&ws, "cs/App.cs", "using Acme.Cache;\npublic class Runner {}\n", 25000, true);
	ws_add(&ws, "data/heap_dump.json", NULL, 50000000, false); // a 50 MB JSON dump
	if (!rt_test_expect_true(run, ws.ok, dd_string_cstr("the workspace is written")))
	{
		return;
	}
	const dd_block* index = ws_index(&ws);
	if (index == NULL)
	{
		return;
	}
	const rt_explore_target_snap target = {dd_string_cstr("demo_cpp"), dd_string_cstr("EXECUTABLE")};
	rt_explore_repo_snap repo;
	memset(&repo, 0, sizeof repo);
	repo.path = ws.root;
	repo.name = dd_string_cstr("demo");
	repo.targets = &target;
	repo.target_count = 1;
	rt_explore_request req = ws_request(&ws, "demo", index);
	req.repos = &repo;
	req.repo_count = 1;

	const dd_block* model = build(run, &req);
	if (model != NULL)
	{
		const rt_explore_head* h = rt_explore_head_of(model);
		rt_test_expect_true(run, h->predominantly_polyglot, dd_string_cstr("detects predominantly polyglot workspace"));

		// The 50 MB data file is capped at 16 KB in the treemap, so code dominates
		uint64_t json_weight = 0;
		uint64_t rs_weight = 0;
		size_t count = 0;
		const rt_explore_node* tree = rt_explore_tree(model, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string name = rt_explore_text(model, tree[i].name);
			if (text_is(name, "heap_dump.json")) json_weight = tree[i].weight;
			if (text_is(name, "main.rs")) rs_weight = tree[i].weight;
		}
		rt_test_expect_true(run, json_weight <= 16384 && rs_weight > json_weight,
		                    dd_string_cstr("caps large non-code data blobs so source code dominates the treemap"));
		size_t file_count = 0;
		const rt_explore_file* files = rt_explore_files(model, &file_count);
		const rt_explore_hotspot* hotspots = rt_explore_hotspots(model, &count);
		bool all_code = true;
		for (size_t i = 0; i < count; ++i)
		{
			all_code = all_code && hotspots[i].file_id < file_count &&
			           rt_code_is_code_category((rt_code_category)files[hotspots[i].file_id].cat);
		}
		rt_test_expect_true(run, all_code, dd_string_cstr("hotspots exclude non-code data fixtures"));

		// The targets graph keeps CMake, Cargo and .csproj together
		bool has_cmake = false;
		bool has_cargo = false;
		bool has_csproj = false;
		const rt_explore_dep_node* nodes = rt_explore_graph_nodes(model, RT_GRAPH_TARGETS, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string label = rt_explore_text(model, nodes[i].label);
			has_cmake = has_cmake || text_is(label, "demo_cpp");
			has_cargo = has_cargo || text_is(label, "demo_crate");
			has_csproj = has_csproj || text_is(label, "Core");
		}
		rt_test_expect_true(run, has_cmake && has_cargo && has_csproj,
		                    dd_string_cstr("mixed workspace Targets graph includes CMake, Cargo, and .csproj together"));

		// Rust's mod.rs parent module and C#'s namespace using both resolve real import edges
		rt_test_expect_true(
			run, h->total_include_edges >= 2,
			dd_string_cstr("resolves Rust crate::client::Client -> client/mod.rs and C# using Acme.Cache -> Cache.cs"));
		rt_block_free(model);
	}
	rt_block_free(index);
}

static void should_measure_rust_and_python_complexity(rt_test_run* run)
{
	workspace ws;
	if (!ws_start(run, "cx", &ws))
	{
		return;
	}
	ws_add(&ws, "lib.rs",
	       "fn check(v: &[i32]) -> i32 {\n"
	       "  for x in v {\n"
	       "    if *x > 0 {\n"
	       "      match *x { 1 => return 1, _ => {} }\n"
	       "    }\n"
	       "  }\n"
	       "  0\n"
	       "}\n",
	       0, true);
	ws_add(&ws, "script.py",
	       "def decide(xs):\n"
	       "    for x in xs:\n"
	       "        if x > 0:\n"
	       "            while x > 1:\n"
	       "                x -= 1\n"
	       "    return 0\n",
	       0, true);
	if (!rt_test_expect_true(run, ws.ok, dd_string_cstr("the sources are written")))
	{
		return;
	}
	const dd_block* index = ws_index(&ws);
	if (index == NULL)
	{
		return;
	}
	rt_symbol_view found = {NULL, 0};
	(void)rt_index_find_in(index, dd_string_cstr("check"), rt_test_arena(run), &found);
	rt_test_expect_true(run, found.len == 1 && found.p[0].complexity >= 6 && found.p[0].max_nesting >= 3,
	                    dd_string_cstr("measures Rust cognitive complexity and nesting"));
	found = (rt_symbol_view){NULL, 0};
	(void)rt_index_find_in(index, dd_string_cstr("decide"), rt_test_arena(run), &found);
	rt_test_expect_true(run, found.len == 1 && found.p[0].complexity >= 6 && found.p[0].max_nesting >= 3,
	                    dd_string_cstr("measures Python indentation-based cognitive complexity and nesting"));
	rt_block_free(index);
}

static void should_mine_temporal_coupling_from_git_history(rt_test_run* run)
{
	static const char* const log[] = {
		"@aaa1\t1700000100\tdev\tfeat: step 1", "10\t2\tsrc/core.h", "20\t5\tsrc/core_tests.cpp",
		"@aaa2\t1700000200\tdev\tfeat: step 2", "8\t1\tsrc/core.h",  "12\t3\tsrc/core_tests.cpp",
		"@aaa3\t1700000300\tdev\tfeat: step 3", "5\t2\tsrc/core.h",  "9\t1\tsrc/core_tests.cpp",
		"@aaa4\t1700000400\tdev\tfeat: step 4", "4\t0\tsrc/other.cpp",
	};
	rt_git_parser* parser = NULL;
	if (!rt_test_expect_true(run,
	                         rt_git_parser_init(&parser, rt_test_arena(run), dd_string_cstr("repo"),
	                                            dd_string_cstr("C:\\repo")) == DD_OK,
	                         dd_string_cstr("a parser starts")))
	{
		return;
	}
	for (size_t i = 0; i < sizeof log / sizeof log[0]; ++i)
	{
		(void)rt_git_parse_line(parser, dd_string_cstr(log[i]));
	}
	const int32_t today = rt_code_unix_to_day(1700000400) + 1;
	const dd_block* histories = NULL;
	rt_git_parser* parsers[1] = {parser};
	if (!rt_test_expect_true(run,
	                         rt_git_parser_finish(parser, RT_HISTORY_COMMITS_MAX, today) == DD_OK &&
	                             rt_git_pack(parsers, 1, &histories) == DD_OK,
	                         dd_string_cstr("the history is read")))
	{
		return;
	}
	size_t count = 0;
	const rt_git_repo_info* repo = rt_git_repo_at(histories, 0);
	const rt_git_couple* couples = repo != NULL ? rt_git_couples(histories, repo, &count) : NULL;
	rt_test_expect_true(run, couples != NULL && count != 0 && couples[0].shared_commits == 3 && couples[0].strength >= 0.99f,
	                    dd_string_cstr("mines temporal co-change pairs with strength from git history"));
	rt_block_free(histories);
}

static const char a_src[] = "#include \"b.h\"\n"
                            "int dup_work(int x) {\n"
                            "  int value_alpha = x * 10 + 1;\n"
                            "  int value_beta  = value_alpha + 2;\n"
                            "  int value_gamma = value_beta * 3;\n"
                            "  int value_delta = value_gamma - 4;\n"
                            "  int value_alpha = x * 10 + 1;\n"
                            "  int value_beta  = value_alpha + 2;\n"
                            "  int value_gamma = value_beta * 3;\n"
                            "  int value_delta = value_gamma - 4;\n"
                            "  return value_delta;\n"
                            "}\n";

// The workspace of a cycle a.h <-> b.h, c.cpp and a_tests.cpp including a.h, and a.h changed: its request in *req, over
// *repo; false when it cannot be made. The caller frees *index.
static bool cycle_request(rt_test_run* run, workspace* ws, rt_explore_repo_snap* repo, rt_explore_request* req,
                          const dd_block** index)
{
	*index = NULL;
	if (!ws_start(run, "cyc", ws))
	{
		return false;
	}
	ws_add(ws, "src/a.h", a_src, 0, true);
	ws_add(ws, "src/b.h", "#include \"a.h\"\nstruct B { int v; };\n", 0, true);
	ws_add(ws, "src/c.cpp", "#include \"a.h\"\nint main() { return dup_work(1); }\n", 0, true);
	ws_add(ws, "src/a_tests.cpp", "#include \"a.h\"\nvoid test_a() {}\n", 0, true);
	if (!rt_test_expect_true(run, ws->ok, dd_string_cstr("the workspace is written")))
	{
		return false;
	}
	*index = ws_index(ws);
	if (*index == NULL)
	{
		return false;
	}
	static const rt_explore_status_snap changed = {{(const uint8_t*)"src/a.h", 7}, 'M', 12, 2};
	memset(repo, 0, sizeof *repo);
	repo->path = ws->root;
	repo->name = dd_string_cstr("cyc");
	repo->git = true;
	repo->status_known = true;
	repo->changes = 1;
	repo->status = &changed;
	repo->status_count = 1;
	*req = ws_request(ws, "cyc", *index);
	req->repos = repo;
	req->repo_count = 1;
	return true;
}

// The cycle workspace's model, null when it cannot be built. The caller frees the model and *index.
static const dd_block* cycle_model(rt_test_run* run, workspace* ws, const dd_block** index)
{
	rt_explore_repo_snap repo;
	rt_explore_request req;
	return cycle_request(run, ws, &repo, &req, index) ? build(run, &req) : NULL;
}

static void should_find_cycles_dsm_and_change_briefing(rt_test_run* run)
{
	workspace ws;
	const dd_block* index = NULL;
	const dd_block* model = cycle_model(run, &ws, &index);
	if (model != NULL)
	{
		const rt_explore_head* h = rt_explore_head_of(model);
		rt_test_expect_equal_size(run, 1, h->cycle_count, dd_string_cstr("Tarjan SCC detects a.h <-> b.h cycle"));
		size_t count = 0;
		(void)rt_explore_dsm_nodes(model, &count);
		rt_test_expect_true(run, count >= 3 && h->dsm_cycle_cells >= 1,
		                    dd_string_cstr("DSM flags cyclic dependency above diagonal"));
		const rt_explore_briefing* b = &h->changes;
		rt_test_expect_equal_size(run, 1, b->total_changed_files, dd_string_cstr("briefing tracks changed a.h"));
		rt_test_expect_true(run, b->changed_in_cycles == 1, dd_string_cstr("briefing flags changed file in cycle"));
		rt_test_expect_true(run, b->total_duplicate_blocks >= 1,
		                    dd_string_cstr("briefing detects copy-pasted 4-line block"));
		(void)rt_explore_blast_files(model, &count);
		rt_test_expect_true(run, count >= 2,
		                    dd_string_cstr("briefing computes untouched blast-radius dependents (b.h, c.cpp, a_tests.cpp)"));
		rt_test_expect_true(run, b->missing_test_count == 1,
		                    dd_string_cstr("briefing flags untouched paired test a_tests.cpp"));
		(void)rt_explore_graph_nodes(model, RT_GRAPH_IMPACT, &count);
		rt_test_expect_true(run, count != 0, dd_string_cstr("briefing builds causal Change Impact Graph"));
		const rt_explore_cycle* cycles = rt_explore_cycles(model, &count);
		rt_test_expect_true(run, count == 1 && cycles[0].count == 2, dd_string_cstr("records exact Tarjan SCC cycle member list"));
		rt_block_free(model);
	}
	rt_block_free(index);
}

// The histories block of one repository at root, read from a git log; null, with the case failed, when it cannot be.
static const dd_block* history_of(rt_test_run* run, const dd_string root, const char* const* log, const size_t count,
                                  const int32_t today)
{
	rt_git_parser* parser = NULL;
	const dd_block* histories = NULL;
	if (rt_git_parser_init(&parser, rt_test_arena(run), dd_string_cstr("cyc"), root) == DD_OK)
	{
		for (size_t i = 0; i < count; ++i)
		{
			(void)rt_git_parse_line(parser, dd_string_cstr(log[i]));
		}
		rt_git_parser* parsers[1] = {parser};
		if (rt_git_parser_finish(parser, RT_HISTORY_COMMITS_MAX, today) != DD_OK ||
		    rt_git_pack(parsers, 1, &histories) != DD_OK)
		{
			histories = NULL;
		}
	}
	rt_test_expect_true(run, histories != NULL, dd_string_cstr("the history is read"));
	return histories;
}

// An arena too small for the model refuses the build whole, at whichever piece it runs out, without the builder
// following the id of a day, commit, node or name the arena refused; the build succeeds once the arena holds it.
static void should_refuse_the_explore_model_in_any_arena_too_small(rt_test_run* run)
{
	enum
	{
		ROOM = 1024 * 1024,
		STEP = 16,
	};
	static const char* const log[] = {
		"@bbb1\t1700000100\tdev\tfeat: a and b", "10\t2\tsrc/a.h",    "20\t5\tsrc/b.h",
		"@bbb2\t1700090000\tdev\tfeat: c",       "8\t1\tsrc/c.cpp",   "12\t3\tsrc/a.h",
		"@bbb3\t1700180000\tdev\ttest: a",       "5\t2\tsrc/a_tests.cpp",
	};
	const int32_t today = rt_code_unix_to_day(1700180000) + 1;
	workspace ws;
	rt_explore_repo_snap repos[2];
	rt_explore_request req;
	const dd_block* index = NULL;
	const dd_block* histories = NULL;
	if (cycle_request(run, &ws, &repos[0], &req, &index) &&
	    (histories = history_of(run, ws.root, log, sizeof log / sizeof log[0], today)) != NULL)
	{
		// Crates, one using another, the repository's targets, and a second repository, each using the other, so the
		// repository and targets graphs have nodes and edges; C# namespaces, two in a file; and the file the user is
		// on, with its changed functions
		ws_add(&ws, "Cargo.toml", "[workspace]\nmembers = [\"app\", \"lib\"]\n", 0, false);
		ws_add(&ws, "app/Cargo.toml", "[package]\nname = \"app\"\n[dependencies]\nlib = { path = \"../lib\" }\n", 0,
		       false);
		ws_add(&ws, "lib/Cargo.toml", "[package]\nname = \"lib\"\n", 0, false);
		ws_add(&ws, "cmake/dd-dependencies.json", "{\"dependencies\": {\"dep\": {}}}\n", 0, false);
		ws_add(&ws, "dep/Cargo.toml", "[package]\nname = \"dep\"\n[dependencies]\ncyc = \"1\"\n", 0, false);
		ws_add(&ws, "cs/Cache.cs", "namespace Acme.Cache { class Store {} }\nnamespace Acme.Shelf { class Row {} }\n",
		       0, true);
		ws_add(&ws, "cs/App.cs", "using Acme.Cache;\nusing Acme.Shelf;\nclass Runner {}\n", 0, true);
		rt_block_free(index);
		index = ws_index(&ws);
		// The files' times, in sys's unit, so a history the arena refused falls back to the days the files changed
		for (size_t i = 0; i < ws.file_count; ++i)
		{
			ws.files[i].modified = (int64_t)(116444736000000000ull + 1700180000ull * 10000000ull);
		}
		const rt_explore_target_snap targets[2] = {{dd_string_cstr("cyc"), dd_string_cstr("EXECUTABLE")},
		                                           {dd_string_cstr("cyc_core"), dd_string_cstr("STATIC_LIBRARY")}};
		static const dd_string names[2] = {{(const uint8_t*)"dup_work", 8}, {(const uint8_t*)"value_of", 8}};
		const rt_explore_symbols_snap symbols = {ws.files[0].path, {names, 2}};
		repos[0].targets = targets;
		repos[0].target_count = 2;
		repos[0].history = rt_git_repo_at(histories, 0);
		memset(&repos[1], 0, sizeof repos[1]);
		repos[1].path = ws_path(&ws, "dep");
		repos[1].name = dd_string_cstr("dep");
		req.repos = repos;
		req.repo_count = 2;
		req.file_count = ws.file_count;
		req.index = index;
		req.histories = histories;
		req.today = (uint32_t)today;
		req.active_file = ws.files[0].path;
		req.symbols_by_path = &symbols;
		req.symbols_count = 1;
		const dd_allocator* heap = rt_alloc();
		size_t refused = 0;
		size_t fits = 0;
		bool whole = true;
		for (size_t size = STEP; size <= ROOM && fits == 0 && whole; size += STEP)
		{
			// A block of its own each time, so a sanitizer sees a write past the arena
			uint8_t* room = heap->alloc(heap->ctx, size);
			if (room == NULL)
			{
				whole = false;
				break;
			}
			dd_arena small;
			dd_arena_init(&small, dd_slice_of(room, size));
			const dd_block* model = NULL;
			const dd_status st = rt_explore_model_build(&req, &small, &model);
			if (st == DD_OK)
			{
				const rt_explore_head* h = rt_explore_head_of(model);
				size_t target_nodes = 0;
				size_t target_edges = 0;
				size_t repo_nodes = 0;
				size_t repo_edges = 0;
				size_t active_nodes = 0;
				(void)rt_explore_graph_nodes(model, RT_GRAPH_TARGETS, &target_nodes);
				(void)rt_explore_graph_edges(model, RT_GRAPH_TARGETS, &target_edges);
				(void)rt_explore_graph_nodes(model, RT_GRAPH_REPOS, &repo_nodes);
				(void)rt_explore_graph_edges(model, RT_GRAPH_REPOS, &repo_edges);
				(void)rt_explore_graph_nodes(model, RT_GRAPH_ACTIVE_FILE, &active_nodes);
				fits = size;
				// The project node, two targets and three crates, each target in its project and app using lib; the two
				// repositories, each using the other; and the cycle's four includes and App.cs using Cache.cs
				whole = h != NULL && h->cycle_count == 1 && target_nodes == 6 && target_edges == 3 && repo_nodes == 2 &&
				        repo_edges == 2 && h->total_include_edges == 5 && active_nodes != 0 &&
				        h->changes.total_changed_functions == 2;
			}
			else
			{
				++refused;
				whole = st == DD_NO_MEMORY && model == NULL;
			}
			rt_block_free(model);
			heap->free(heap->ctx, room, size);
		}
		rt_test_expect_true(run, ws.ok && refused != 0 && fits != 0 && whole,
		                    dd_string_cstr("every arena too small refuses the build whole; one that holds it builds"));
	}
	rt_block_free(histories);
	rt_block_free(index);
}

static void should_not_find_false_cycles(rt_test_run* run)
{
	workspace ws;
	if (!ws_start(run, "clean", &ws))
	{
		return;
	}
	// A bare angled C library <locale.h> must not match platform/locale.h, JS's ./ imports resolve without false
	// cycles, and a header that includes its definitions at its end, from a part that includes it back to stand alone,
	// is no cycle
	ws_add(&ws, "core/dialect.h", "#include <locale.h>\nint dialect_fn() { return 1; }\n", 0, true);
	ws_add(&ws, "platform/locale.h", "#include \"core/dialect.h\"\nint loc_fn() { return 2; }\n", 0, true);
	ws_add(&ws, "web/main.js", "const cfg = require('./config');\nfunction run() { return cfg; }\n", 0, true);
	ws_add(&ws, "web/config.js", "function load() { return 1; }\n", 0, true);
	ws_add(&ws, "lib/codec.h", "int decode(int v);\n#include \"lib/detail/codec.h\"\n", 0, true);
	ws_add(&ws, "lib/detail/codec.h", "#include \"lib/codec.h\"\ninline int decode(int v) { return v; }\n", 0, true);
	if (!rt_test_expect_true(run, ws.ok, dd_string_cstr("the workspace is written")))
	{
		return;
	}
	const dd_block* index = ws_index(&ws);
	if (index == NULL)
	{
		return;
	}
	const rt_explore_request req = ws_request(&ws, "clean", index);
	const dd_block* model = build(run, &req);
	if (model != NULL)
	{
		const rt_explore_head* h = rt_explore_head_of(model);
		rt_test_expect_equal_size(
			run, 0, h->cycle_count,
			dd_string_cstr("neither bare angled <locale.h> with platform/locale.h nor a header and its detail part is a cycle"));
		rt_test_expect_true(
			run, h->total_include_edges >= 2,
			dd_string_cstr("resolves platform/locale.h -> core/dialect.h AND JS require('./config') -> web/config.js"));
		rt_block_free(model);
	}
	rt_block_free(index);
}

static void should_resolve_rust_modules_within_their_crate(rt_test_run* run)
{
	workspace ws;
	if (!ws_start(run, "rust", &ws))
	{
		return;
	}
	// A Rust module names a file of its own crate: never its namesake in another crate, or another repository
	static const char cargo_src[] = "[package]\nname = \"crate\"\n";
	static const char namesake_src[] = "use crate::client;\npub fn log() {}\n";
	ws_add(&ws, "one/app/Cargo.toml", cargo_src, 0, false);
	ws_add(&ws, "one/app/src/client.rs", "use crate::logging;\npub fn connect() {}\n", 0, true);
	ws_add(&ws, "one/app/src/logging.rs", "pub fn log() {}\n", 0, true);
	ws_add(&ws, "one/util/Cargo.toml", cargo_src, 0, false);
	ws_add(&ws, "one/util/src/logging.rs", namesake_src, 0, true);
	ws_add(&ws, "two/src/logging.rs", namesake_src, 0, true);
	rt_explore_repo_snap repos[2];
	memset(repos, 0, sizeof repos);
	repos[0].path = ws_path(&ws, "one");
	repos[0].name = dd_string_cstr("one");
	repos[0].git = true;
	repos[1].path = ws_path(&ws, "two");
	repos[1].name = dd_string_cstr("two");
	repos[1].git = true;
	if (!rt_test_expect_true(run, ws.ok, dd_string_cstr("the workspace is written")))
	{
		return;
	}
	const dd_block* index = ws_index(&ws);
	if (index == NULL)
	{
		return;
	}
	rt_explore_request req = ws_request(&ws, "rust", index);
	req.repos = repos;
	req.repo_count = 2;
	const dd_block* model = build(run, &req);
	if (model != NULL)
	{
		rt_test_expect_equal_size(
			run, 1, rt_explore_head_of(model)->total_include_edges,
			dd_string_cstr("app's client.rs uses its own logging.rs; util's and two's crate::client name no file of theirs"));
		rt_block_free(model);
	}
	rt_block_free(index);
}

static void should_pack_and_read_back_the_explore_request(rt_test_run* run)
{
	const rt_explore_file_snap files[2] = {
		{dd_string_cstr("C:\\ws\\src\\a.c"), dd_string_cstr("src/a.c"), dd_string_cstr("a.c"), 120, 1234},
		{dd_string_cstr("C:\\ws\\README.md"), dd_string_cstr("README.md"), dd_string_cstr("README.md"), 64, 0},
	};
	const rt_explore_status_snap status = {{(const uint8_t*)"src/a.c", 7}, 'M', 3, -1};
	const rt_explore_target_snap target = {dd_string_cstr("app"), dd_string_cstr("EXECUTABLE")};
	rt_explore_repo_snap repo;
	memset(&repo, 0, sizeof repo);
	repo.path = dd_string_cstr("C:\\ws");
	repo.name = dd_string_cstr("ws");
	repo.branch = dd_string_cstr("main");
	repo.git = true;
	repo.status_known = true;
	repo.changes = 1;
	repo.status = &status;
	repo.status_count = 1;
	repo.targets = &target;
	repo.target_count = 1;
	const rt_explore_review_snap review = {dd_string_cstr("src/a.c"), 3, 0, 2, 1, 2};
	const dd_string reviewed[1] = {dd_string_cstr("src/a.c")};
	rt_explore_request req;
	memset(&req, 0, sizeof req);
	req.root_path = dd_string_cstr("C:\\ws");
	req.root_name = dd_string_cstr("ws");
	req.active_file = dd_string_cstr("C:\\ws\\src\\a.c");
	req.today = 20000;
	req.files = files;
	req.file_count = 2;
	req.repos = &repo;
	req.repo_count = 1;
	req.reviews = &review;
	req.review_count = 1;
	req.review_known = true;
	req.reviewed_paths = (dd_view_string){reviewed, 1};

	const dd_block* input = NULL;
	if (!rt_test_expect_true(run, rt_explore_pack_request(&req, &input) == DD_OK && input != NULL,
	                         dd_string_cstr("the request packs into one block")))
	{
		return;
	}
	rt_explore_request back;
	const dd_status st = rt_explore_unpack_request(input, NULL, rt_test_arena(run), &back);
	if (rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the block reads back")))
	{
		rt_test_expect_equal_string(run, req.root_path, back.root_path, dd_string_cstr("the root"));
		rt_test_expect_equal_string(run, req.active_file, back.active_file, dd_string_cstr("the active file"));
		rt_test_expect_equal_size(run, 20000, back.today, dd_string_cstr("the day"));
		rt_test_expect_true(run, back.review_known && back.index == NULL && back.histories == NULL,
		                    dd_string_cstr("the flags, and no index or history"));
		if (rt_test_expect_equal_size(run, 2, back.file_count, dd_string_cstr("both files")))
		{
			rt_test_expect_equal_string(run, files[0].rel_path, back.files[0].rel_path, dd_string_cstr("a file's path"));
			rt_test_expect_equal_i64(run, 1234, back.files[0].modified, dd_string_cstr("a file's time"));
			rt_test_expect_equal_i64(run, 64, (int64_t)back.files[1].bytes, dd_string_cstr("a file's size"));
		}
		if (rt_test_expect_equal_size(run, 1, back.repo_count, dd_string_cstr("the repository")))
		{
			const rt_explore_repo_snap* r = &back.repos[0];
			rt_test_expect_equal_string(run, repo.branch, r->branch, dd_string_cstr("its branch"));
			rt_test_expect_true(run, r->git && r->status_known && r->changes == 1 && r->history == NULL,
			                    dd_string_cstr("its flags"));
			rt_test_expect_true(run,
			                    r->status_count == 1 && text_is(r->status[0].path, "src/a.c") &&
			                        r->status[0].code == 'M' && r->status[0].added == 3 && r->status[0].removed == -1,
			                    dd_string_cstr("its status"));
			rt_test_expect_true(run, r->target_count == 1 && text_is(r->targets[0].type, "EXECUTABLE"),
			                    dd_string_cstr("its targets"));
		}
		rt_test_expect_true(run,
		                    back.review_count == 1 && back.reviews[0].complexity_delta == 2 &&
		                        back.reviews[0].worst == 2 && text_is(back.reviews[0].path, "src/a.c"),
		                    dd_string_cstr("the review"));
		rt_test_expect_true(run, back.reviewed_paths.len == 1 && text_is(back.reviewed_paths.p[0], "src/a.c"),
		                    dd_string_cstr("the reviewed paths"));
	}
	rt_block_free(input);

	const dd_block not_input = {0x12345678u, 1, sizeof(dd_block), 0};
	rt_test_expect_true(run, rt_explore_unpack_request(&not_input, NULL, rt_test_arena(run), &back) == DD_MALFORMED,
	                    dd_string_cstr("a block of another kind is refused"));
}

static void should_write_the_agent_documents_over_a_model(rt_test_run* run)
{
	workspace ws;
	const dd_block* index = NULL;
	const dd_block* model = cycle_model(run, &ws, &index);
	if (model == NULL)
	{
		rt_block_free(index);
		return;
	}
	dd_arena* arena = rt_test_arena(run);
	txt_json_writer* json = dd_arena_alloc(arena, sizeof *json, _Alignof(txt_json_writer));
	uint8_t* storage = dd_arena_alloc_uninit(arena, JSON_STORAGE, 1);
	if (rt_test_expect_true(run, json != NULL && storage != NULL, dd_string_cstr("the writer fits")))
	{
		dd_string text = dd_string_make(NULL, 0);
		dd_string summary = dd_string_make(NULL, 0);

		txt_json_writer_init(json, dd_slice_u8_make(storage, JSON_STORAGE));
		txt_json_writer_object(json);
		rt_explore_info_write(model, RT_LENS_DEPENDENCIES, RT_DEP_DSM, json);
		txt_json_writer_end_object(json);
		rt_test_expect_true(run,
		                    txt_json_writer_finish(json, &text) == DD_OK && contains(text, "\"cycle_count\":1") &&
		                        contains(text, "\"changed_files\":1"),
		                    dd_string_cstr("explore_info counts the cycle and the changed file"));
		rt_test_expect_true(run, rt_explore_info_summary(model, arena, &summary) == DD_OK && contains(summary, "symbols"),
		                    dd_string_cstr("explore_info's summary names the symbols"));

		txt_json_writer_init(json, dd_slice_u8_make(storage, JSON_STORAGE));
		const dd_status briefed = rt_explore_briefing_write(model, dd_string_cstr("HEAD"), 50, json, arena, &summary);
		rt_test_expect_true(run,
		                    briefed == DD_OK && txt_json_writer_finish(json, &text) == DD_OK &&
		                        contains(text, "\"baseline\":\"HEAD\"") && contains(text, "\"total_changed_files\":1") &&
		                        contains(text, "a.h") && summary.len != 0,
		                    dd_string_cstr("change_briefing writes the changed file against its baseline"));

		rt_explore_quality_query q;
		memset(&q, 0, sizeof q);
		q.limit = 10;
		txt_json_writer_init(json, dd_slice_u8_make(storage, JSON_STORAGE));
		const dd_status audited = rt_explore_quality_write(model, index, &q, json, arena, &summary);
		rt_test_expect_true(run,
		                    audited == DD_OK && txt_json_writer_finish(json, &text) == DD_OK &&
		                        contains(text, "\"cycles\"") && contains(text, "\"worst_files\"") && summary.len != 0,
		                    dd_string_cstr("code_quality audits the workspace: its cycles and worst files"));

		q.path = dd_string_cstr("src/a.h");
		txt_json_writer_init(json, dd_slice_u8_make(storage, JSON_STORAGE));
		const dd_status file_audit = rt_explore_quality_write(model, index, &q, json, arena, &summary);
		rt_test_expect_true(run,
		                    file_audit == DD_OK && txt_json_writer_finish(json, &text) == DD_OK &&
		                        contains(text, "\"in_cycle\":true"),
		                    dd_string_cstr("code_quality audits one file, found by its relative path"));

		q.path = dd_string_cstr("src/missing.h");
		txt_json_writer_init(json, dd_slice_u8_make(storage, JSON_STORAGE));
		rt_test_expect_true(run,
		                    rt_explore_quality_write(model, index, &q, json, arena, &summary) == DD_NOT_FOUND &&
		                        text_is(summary, "File 'src/missing.h' not found in workspace."),
		                    dd_string_cstr("code_quality names a file it cannot find"));
	}
	rt_block_free(model);
	rt_block_free(index);
}

// ---- The suite ----------------------------------------------------------------------------------------------------------

// A refresh that the job queue cannot take yet stays wanted: while its slot is still held, a refresh and a timer tick both leave it
// due, and hiding Explore drops it, so nothing is built for a view that is not shown.
static void should_keep_a_refused_explore_build_wanted_until_explore_hides(rt_test_run* run)
{
	rt_app* app = rt_state();
	rt_explore_state* s = &app->explore;
	const bool saved_shown = s->shown;
	const dd_string saved_root = app->workspace.root;
	rt_explore_slot* slot = &s->slots[s->started % RT_JOB_QUEUE_MAX];
	rt_input* saved_index = slot->index;
	rt_input held;
	memset(&held, 0, sizeof held);

	app->workspace.root = dd_string_cstr("workspace");
	s->shown = true;
	s->build_wanted = false;
	slot->index = &held; // the slot holds an index until its delivery is handled, so the build is refused
	const uint32_t started = s->started;
	rt_explore_refresh();
	rt_test_expect_true(run, s->build_wanted && s->started == started,
	                    dd_string_cstr("a refresh its slot refuses stays wanted, and no build starts"));
	rt_explore_timer();
	rt_test_expect_true(run, s->build_wanted && s->started == started,
	                    dd_string_cstr("the timer asks again, and a held slot still refuses it"));
	rt_explore_refresh();
	rt_test_expect_true(run, s->build_wanted && s->started == started,
	                    dd_string_cstr("repeated refreshes wait for the one build"));
	rt_explore_show(false);
	rt_test_expect_true(run, !s->build_wanted && !s->shown, dd_string_cstr("hiding Explore drops the wanted build"));

	slot->index = saved_index;
	s->shown = saved_shown;
	app->workspace.root = saved_root;
}

static void should_build_explore_model_and_cull_large_treemap_case(dd_test* t)
{
	rt_test_case(t, should_build_explore_model_and_cull_large_treemap);
}

static void should_prioritize_code_and_polyglot_graphs_in_explore_case(dd_test* t)
{
	rt_test_case(t, should_prioritize_code_and_polyglot_graphs_in_explore);
}

static void should_measure_rust_and_python_complexity_case(dd_test* t)
{
	rt_test_case(t, should_measure_rust_and_python_complexity);
}

static void should_mine_temporal_coupling_from_git_history_case(dd_test* t)
{
	rt_test_case(t, should_mine_temporal_coupling_from_git_history);
}

static void should_find_cycles_dsm_and_change_briefing_case(dd_test* t)
{
	rt_test_case(t, should_find_cycles_dsm_and_change_briefing);
}

static void should_refuse_the_explore_model_in_any_arena_too_small_case(dd_test* t)
{
	rt_test_case(t, should_refuse_the_explore_model_in_any_arena_too_small);
}

static void should_not_find_false_cycles_case(dd_test* t)
{
	rt_test_case(t, should_not_find_false_cycles);
}

static void should_resolve_rust_modules_within_their_crate_case(dd_test* t)
{
	rt_test_case(t, should_resolve_rust_modules_within_their_crate);
}

static void should_pack_and_read_back_the_explore_request_case(dd_test* t)
{
	rt_test_case(t, should_pack_and_read_back_the_explore_request);
}

static void should_write_the_agent_documents_over_a_model_case(dd_test* t)
{
	rt_test_case(t, should_write_the_agent_documents_over_a_model);
}

static void should_keep_a_refused_explore_build_wanted_until_explore_hides_case(dd_test* t)
{
	rt_test_case(t, should_keep_a_refused_explore_build_wanted_until_explore_hides);
}

static const dd_test_case cases[] = {
	{"should_build_explore_model_and_cull_large_treemap", should_build_explore_model_and_cull_large_treemap_case},
	{"should_prioritize_code_and_polyglot_graphs_in_explore", should_prioritize_code_and_polyglot_graphs_in_explore_case},
	{"should_measure_rust_and_python_complexity", should_measure_rust_and_python_complexity_case},
	{"should_mine_temporal_coupling_from_git_history", should_mine_temporal_coupling_from_git_history_case},
	{"should_find_cycles_dsm_and_change_briefing", should_find_cycles_dsm_and_change_briefing_case},
	{"should_refuse_the_explore_model_in_any_arena_too_small",
	 should_refuse_the_explore_model_in_any_arena_too_small_case},
	{"should_not_find_false_cycles", should_not_find_false_cycles_case},
	{"should_resolve_rust_modules_within_their_crate", should_resolve_rust_modules_within_their_crate_case},
	{"should_pack_and_read_back_the_explore_request", should_pack_and_read_back_the_explore_request_case},
	{"should_write_the_agent_documents_over_a_model", should_write_the_agent_documents_over_a_model_case},
	{"should_keep_a_refused_explore_build_wanted_until_explore_hides",
     should_keep_a_refused_explore_build_wanted_until_explore_hides_case},
};

const dd_test_suite rt_explore_suite = {"explore", cases, sizeof cases / sizeof cases[0]};
