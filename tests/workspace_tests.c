// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The workspace module's cases: git's path quoting, the status run's reading and its folder totals (through a stand-in for the
// process seam, so no git runs), a run that git never starts, and the listing's packed records.

#include "rt_workspace.h"

#include "rt_test_support.h"

#include "rt_app.h"
#include "rt_flow.h"
#include "rt_git.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_seams.h"

#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/transfer.h"

#include <string.h>

// What the stand-in process answers: the status and numstat lines it delivers, and the status exit code. Each run's argument
// list is kept as text, to compare with what git is asked.
typedef struct status_fake
{
	dd_arena* arena;
	dd_string status_args;
	dd_string counts_args;
	int32_t calls;
	const char* status_lines;
	const char* counts_lines;
	int32_t status_code;
	const char* status_error;
	dd_string fail_in;
	sys_event delivered;
} status_fake;

static dd_string join_args(const dd_view_string args, dd_arena* arena)
{
	size_t total = 0;
	for (size_t i = 0; i < args.len; ++i) total += args.p[i].len + 1;
	const dd_slice_u8 buf = dd_arena_bytes(arena, total != 0 ? total : 1);
	size_t o = 0;
	for (size_t i = 0; i < args.len; ++i)
	{
		if (i != 0) buf.p[o++] = ' ';
		if (args.p[i].len != 0) memcpy(buf.p + o, args.p[i].p, args.p[i].len);
		o += args.p[i].len;
	}
	return ld_string_make(buf.p, o);
}

// Delivers each line of text to the request's line callback, without its break, as git's output arrives.
static void deliver_lines(const rt_proc_request* request, const char* text)
{
	if (request->on_line == NULL || text == NULL) return;
	const char* start = text;
	while (*start != '\0')
	{
		const char* end = strchr(start, '\n');
		const size_t len = end != NULL ? (size_t)(end - start) : strlen(start);
		request->on_line(request->ctx, ld_string_make((const uint8_t*)start, len));
		if (end == NULL) break;
		start = end + 1;
	}
}

static dd_status fake_run(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code, dd_error* error)
{
	(void)scratch;
	(void)error;
	status_fake* fake = ctx;
	const dd_string joined = join_args(request->args, fake->arena);
	const dd_string copy = dd_arena_string(fake->arena, joined);
	fake->calls += 1;
	const bool status_run = strstr((const char*)copy.p, "--porcelain=v2") != NULL;
	if (status_run)
	{
		fake->status_args = joined;
		const bool fails = fake->fail_in.len == 0 || rt_path_compare(fake->fail_in, request->folder) == 0;
		*exit_code = fails ? fake->status_code : 0;
		deliver_lines(request, fake->status_lines);
		if (fails && request->on_error_line != NULL && fake->status_error != NULL)
			request->on_error_line(request->ctx, dd_string_cstr(fake->status_error));
	}
	else
	{
		fake->counts_args = joined;
		*exit_code = 0;
		deliver_lines(request, fake->counts_lines);
	}
	return DD_OK;
}

// Runs fn with the stand-in process installed, and the production table restored after.
static void with_fake_git(status_fake* fake, void (*fn)(status_fake*, dd_arena*, rt_status_draft*, bool*, dd_status*),
                          rt_status_draft* draft, bool* known, dd_status* status, dd_arena* arena)
{
	const rt_seams original = *rt_seams_get();
	rt_seams seams = original;
	seams.ctx = fake;
	seams.run_process = fake_run;
	rt_seams_set(&seams);
	fn(fake, arena, draft, known, status);
	rt_seams_set(&original);
}

static const char* const status_sample =
    "# branch.oid 0123456789abcdef0123456789abcdef01234567\n"
    "# branch.head main\n"
    "# branch.upstream origin/main\n"
    "# branch.ab +1 -2\n"
    "1 .M N... 100644 100644 100644 aaaa bbbb src/a.cpp\n"
    "2 R. N... 100644 100644 100644 aaaa bbbb R100 new name.txt\told name.txt\n"
    "? untracked.txt\n";

static const char* const counts_sample = "3\t1\tsrc/a.cpp\n";

static void read_status_run(status_fake* fake, dd_arena* arena, rt_status_draft* draft, bool* known, dd_status* status)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	*status = rt_workspace_read_status(dd_string_cstr("git"), dd_string_cstr("C:\\code\\apps\\rethinkify"), arena, &scratch,
	                                   draft, known);
	dd_arena_free(&scratch);
	(void)fake;
}

static void should_unquote_paths_as_git_quotes_them(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	dd_string out;
	rt_test_expect_true(run, rt_status_unquote(dd_string_cstr("\"caf\\303\\251.txt\""), arena, &out) == DD_OK,
	                    dd_string_cstr("an octal-escaped path unquotes"));
	rt_test_expect_equal_string(run, dd_string_cstr("caf\xC3\xA9.txt"), out,
	                            dd_string_cstr("each octal triple is one byte of the UTF-8 name"));
	rt_test_expect_true(run, rt_status_unquote(dd_string_cstr("\"a\\tb\\\"c\\\\d\""), arena, &out) == DD_OK,
	                    dd_string_cstr("an escaped tab, quote and backslash unquote"));
	rt_test_expect_equal_string(run, dd_string_cstr("a\tb\"c\\d"), out, dd_string_cstr("they are the bytes they name"));
	rt_test_expect_true(run, rt_status_unquote(dd_string_cstr("plain.txt"), arena, &out) == DD_OK,
	                    dd_string_cstr("a path git does not quote is as it is"));
	rt_test_expect_equal_string(run, dd_string_cstr("plain.txt"), out, dd_string_cstr("unquoted"));
}

static void should_read_a_repository_status_and_its_folder_totals(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	status_fake fake;
	memset(&fake, 0, sizeof fake);
	fake.arena = arena;
	fake.status_lines = status_sample;
	fake.counts_lines = counts_sample;
	rt_status_draft draft;
	bool known = false;
	dd_status status = DD_OK;
	with_fake_git(&fake, read_status_run, &draft, &known, &status, arena);

	rt_test_expect_true(run, status == DD_OK && known, dd_string_cstr("a status run that answers is known"));
	rt_test_expect_equal_size(run, 2, (size_t)fake.calls, dd_string_cstr("the status run and the numstat run each start once"));
	rt_test_expect_equal_string(
		run,
		dd_string_cstr(
			"--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c status.renames=false status --porcelain=v2 --branch --untracked-files=all"),
		fake.status_args, dd_string_cstr("the status run is asked for exactly git's list"));
	rt_test_expect_equal_string(
	    run,
	    dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false diff HEAD --numstat --no-renames "
	                   "--no-ext-diff --no-textconv --no-color"),
	    fake.counts_args, dd_string_cstr("the numstat run is asked for exactly git's list"));
	rt_test_expect_equal_string(run, dd_string_cstr("main"), draft.branch, dd_string_cstr("the branch is read"));
	rt_test_expect_equal_i64(run, 1, draft.ahead, dd_string_cstr("ahead of upstream by one"));
	rt_test_expect_equal_i64(run, 2, draft.behind, dd_string_cstr("behind by two, kept as a positive count"));
	rt_test_expect_equal_size(run, 2, draft.changed, dd_string_cstr("two entries changed"));
	rt_test_expect_equal_size(run, 1, draft.untracked, dd_string_cstr("one file is untracked"));
	rt_test_expect_equal_size(run, 3, draft.file_count, dd_string_cstr("three paths are listed"));
	if (draft.file_count == 3)
	{
		rt_test_expect_equal_string(run, dd_string_cstr("new name.txt"), draft.files[0].path,
		                            dd_string_cstr("a rename gives its new path, sorted by path"));
		rt_test_expect_equal_string(run, dd_string_cstr("src/a.cpp"), draft.files[1].path, dd_string_cstr("sorted"));
		rt_test_expect_equal_i64(run, 3, draft.files[1].added, dd_string_cstr("the numstat count is applied"));
		rt_test_expect_equal_i64(run, 1, draft.files[1].removed, dd_string_cstr("and its removals"));
		rt_test_expect_equal_i64(run, -1, draft.files[0].added, dd_string_cstr("a file numstat did not count keeps -1"));
	}
	rt_test_expect_equal_size(run, 2, draft.folder_count, dd_string_cstr("the repository and src are the folders with changes"));
}

static void should_not_read_a_status_when_git_does_not_start(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	status_fake fake;
	memset(&fake, 0, sizeof fake);
	fake.arena = arena;
	rt_status_draft draft;
	bool known = true;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	const rt_seams original = *rt_seams_get();
	rt_seams seams = original;
	seams.ctx = &fake;
	seams.run_process = fake_run;
	rt_seams_set(&seams);
	const dd_status status = rt_workspace_read_status(ld_string_make(NULL, 0), dd_string_cstr("C:\\code\\apps\\rethinkify"),
	                                                  arena, &scratch, &draft, &known);
	rt_seams_set(&original);
	dd_arena_free(&scratch);
	rt_test_expect_true(run, status == DD_OK && !known, dd_string_cstr("with no git the repository stays unknown"));
	rt_test_expect_equal_string(run, dd_string_cstr("Git executable not found."), draft.error,
	                            dd_string_cstr("missing Git is distinct from a clean repository"));
	rt_test_expect_equal_size(run, 0, (size_t)fake.calls, dd_string_cstr("no process is started"));
}

static void should_keep_git_diagnostics_without_partial_status(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const char* message = "fatal: not a git repository";
	status_fake fake = {.arena = arena, .status_lines = status_sample, .status_code = 128, .status_error = message};
	rt_status_draft draft;
	bool known = true;
	dd_status status = DD_OK;
	with_fake_git(&fake, read_status_run, &draft, &known, &status, arena);
	DD_EXPECT(rt_test_of(run), status == DD_OK && !known);
	DD_EXPECT_EQ_U64(rt_test_of(run), 0, draft.file_count);
	DD_EXPECT_EQ_I64(rt_test_of(run), 1, fake.calls);
	rt_test_expect_equal_string(run, dd_string_cstr(message), draft.error, dd_string_cstr("Git's error survives"));
}

static dd_status status_post(void* ctx, uint64_t token, int64_t value)
{
	status_fake* fake = ctx;
	if (token == RT_POST_JOB_DONE && value == RT_JOB_GIT) sys_event_set(&fake->delivered);
	return DD_OK;
}

static void check_status_batch(rt_test_run* run, dd_string good, dd_string bad)
{
	dd_test* t = rt_test_of(run);
	const char* message = "fatal: invalid gitdir";
	status_fake fake = {.arena = rt_test_arena(run),
	                    .status_lines = status_sample,
	                    .counts_lines = counts_sample,
	                    .status_code = 128,
	                    .status_error = message,
	                    .fail_in = bad};
	if (!DD_EXPECT_OK(t, sys_event_init(&fake.delivered, false, false, NULL))) return;
	rt_app* app = rt_state();
	if (DD_EXPECT_OK(t, rt_jobs_start(&app->jobs, 1, NULL)))
	{
		const rt_seams original = *rt_seams_get();
		rt_seams seams = original;
		seams.ctx = &fake;
		seams.post = status_post;
		seams.run_process = fake_run;
		rt_seams_set(&seams);
		const dd_string saved_git = app->git.path;
		const bool located = app->git.located;
		app->git.path = dd_string_cstr("fake-git");
		app->git.located = true;
		const uint64_t due = app->review.due_ms;
		app->review.due_ms = 0;
		if (DD_EXPECT_OK(t, rt_workspace_status()) && DD_EXPECT_OK(t, sys_event_wait(&fake.delivered, 5000)))
		{
			rt_ticket ticket;
			const dd_block* result = NULL;
			if (DD_EXPECT(t, rt_job_take(&app->jobs, RT_JOB_GIT, &ticket, &result)))
			{
				rt_workspace_job_done(ticket, result);
				DD_EXPECT(t, app->review.due_ms != 0); // the changed files are listed without Review being shown
				const uint32_t good_index = rt_workspace_repo_index_of(good);
				const uint32_t bad_index = rt_workspace_repo_index_of(bad);
				rt_repo_status repo;
				DD_EXPECT(t, rt_workspace_repo_status(good_index, &repo) && repo.known);
				rt_file_status file;
				DD_EXPECT(t, rt_workspace_file_status(good_index, dd_string_cstr("src/a.cpp"), &file) && file.code == 'M');
				dd_string src;
				if (DD_EXPECT_OK(t, rt_path_join(fake.arena, good, dd_string_cstr("src"), &src)))
				{
					ui_binding list = {0};
					bool incomplete;
					if (DD_EXPECT_OK(t, rt_tree_changes(src, fake.arena, &list, &incomplete)) && DD_EXPECT_EQ_U64(t, 1, list.count))
					{
						DD_EXPECT(t, !incomplete);
						const rt_side_record* row = list.records;
						DD_EXPECT(t, dd_string_eq(row->title, dd_string_cstr("a.cpp")));
						DD_EXPECT(t, dd_string_eq(row->added, dd_string_cstr("+3")));
						DD_EXPECT(t, dd_string_eq(row->removed, dd_string_cstr("\xE2\x88\x92" "1")));
					}
					DD_EXPECT_OK(t, rt_tree_changes(rt_path_parent(good), fake.arena, &list, &incomplete));
					DD_EXPECT(t, incomplete && list.count == 3);
				}
				DD_EXPECT(t, rt_workspace_repo_status(bad_index, &repo) && !repo.known);
				DD_EXPECT_EQ_U64(t, 0, rt_workspace_status_count(bad_index));
				rt_test_expect_equal_string(run, dd_string_cstr(message), repo.error, dd_string_cstr("the status error"));
			}
		}
		rt_jobs_stop(&app->jobs);
		app->git.path = saved_git;
		app->git.located = located;
		app->review.due_ms = due;
		rt_seams_set(&original);
	}
	sys_event_destroy(&fake.delivered);
}

static void should_discover_git_checkouts_below_a_cmake_root(rt_test_run* run)
{
	dd_string cmake;
	dd_string direct;
	dd_string grouped;
	dd_string worktree;
	if (!rt_test_file(run, dd_string_cstr("CMakeLists.txt"), &cmake) ||
	    !rt_test_file(run, dd_string_cstr("direct/.git"), &direct) ||
	    !rt_test_file(run, dd_string_cstr("group/checkout"), &grouped)) return;
	dd_error error = {0};
	dd_test* t = rt_test_of(run);
	if (!DD_EXPECT_OK(t, sys_dir_create_chain(direct, &error)) ||
	    !DD_EXPECT_OK(t, sys_dir_create_chain(grouped, &error)) ||
	    !DD_EXPECT_OK(t, rt_path_join(rt_test_arena(run), grouped, dd_string_cstr(".git"), &worktree)) ||
	    !rt_test_write_file(run, worktree, dd_string_bytes(dd_string_cstr("gitdir: ../store\n"))) ||
	    !rt_test_write_file(run, cmake, (dd_view_u8){0})) return;

	const dd_string root = rt_path_parent(cmake);
	if (DD_EXPECT_OK(t, rt_workspace_scan(root)))
	{
		rt_repo repo;
		DD_EXPECT(t, rt_workspace_repo_of(root, &repo) && !repo.git);
		const dd_string child = rt_path_parent(direct);
		DD_EXPECT(t, rt_workspace_repo_of(child, &repo) && repo.git && rt_path_compare(child, repo.path) == 0);
		DD_EXPECT(t, rt_workspace_repo_of(grouped, &repo) && repo.git && rt_path_compare(grouped, repo.path) == 0);
		check_status_batch(run, child, grouped);
	}
	rt_workspace_reset();
}

static dd_status listing_post(void* ctx, uint64_t token, int64_t value)
{
	status_fake* fake = ctx;
	if (token == RT_POST_JOB_DONE && value == RT_JOB_DISK) sys_event_set(&fake->delivered);
	return DD_OK;
}

static void should_refresh_new_repositories_from_search(rt_test_run* run)
{
	dd_test* t = rt_test_of(run);
	dd_string git, file;
	if (!rt_test_file(run, dd_string_cstr("new/.git"), &git) ||
	    !rt_test_file(run, dd_string_cstr("new/file.c"), &file)) return;
	const dd_string root = rt_path_parent(rt_path_parent(git));
	if (!DD_EXPECT_OK(t, rt_workspace_scan(root))) return;
	rt_app* app = rt_state();
	dd_error error = {0};
	status_fake fake = {.arena = rt_test_arena(run), .status_lines = status_sample};
	if (DD_EXPECT_EQ_U64(t, 0, app->workspace.repo_count) && DD_EXPECT_OK(t, sys_dir_create_chain(git, &error)) &&
	    rt_test_write_file(run, file, dd_string_bytes(dd_string_cstr("int here;\n"))) &&
	    DD_EXPECT_OK(t, sys_event_init(&fake.delivered, false, false, NULL)))
	{
		const rt_seams original = *rt_seams_get();
		rt_seams seams = original;
		seams.ctx = &fake;
		seams.post = listing_post;
		seams.run_process = fake_run;
		rt_seams_set(&seams);
		const dd_string saved_git = app->git.path;
		const bool located = app->git.located;
		const rt_view_focus focus = app->flow.focus;
		const bool search = app->flow.mode.search;
		const dd_string query = app->search.query;
		const bool pending = app->search.pending;
		const uint64_t due = app->search.due_ms;
		const uint32_t content = app->search.content_generation;
		const uint32_t invalid = app->flow.invalid;
		app->git.path = dd_string_cstr("fake-git");
		app->git.located = true;
		app->flow.focus = RT_FOCUS_LIST;
		app->flow.mode.search = true;
		app->search.query = dd_string_cstr("here");
		if (DD_EXPECT_OK(t, rt_jobs_start(&app->jobs, 1, NULL)))
		{
			rt_flow_refresh_focused();
			DD_EXPECT(t, app->search.pending && app->search.content_generation != content);
			rt_repo repo;
			DD_EXPECT(t, rt_workspace_repo_of(file, &repo) && repo.git);
			rt_ticket ticket;
			const dd_block* result = NULL;
			if (DD_EXPECT_OK(t, sys_event_wait(&fake.delivered, 5000)) &&
			    DD_EXPECT(t, rt_job_take(&app->jobs, RT_JOB_DISK, &ticket, &result)))
			{
				size_t count = 0;
				const rt_workspace_file* files = rt_workspace_files_in(result, &count);
				bool found = false;
				for (size_t i = 0; i < count; ++i)
					if (dd_string_eq(dd_block_string(result, files[i].path), dd_string_cstr("new/file.c")))
						found = files[i].repo == rt_workspace_repo_index_of(file);
				DD_EXPECT(t, found);
				rt_block_free(result);
			}
			rt_jobs_stop(&app->jobs);
		}
		app->flow.focus = focus;
		app->flow.mode.search = search;
		app->search.query = query;
		app->search.pending = pending;
		app->search.due_ms = due;
		app->search.content_generation = content;
		app->flow.invalid = invalid;
		app->git.path = saved_git;
		app->git.located = located;
		rt_seams_set(&original);
		sys_event_destroy(&fake.delivered);
	}
	rt_workspace_reset();
}

static void should_pack_the_listing_in_tree_order(rt_test_run* run)
{
	const rt_workspace_entry entries[] = {
	    {dd_string_cstr("src"), dd_string_cstr("src"), 0, 0, 0, RT_WORKSPACE_ENTRY_FOLDER, 1},
	    {dd_string_cstr("src/a.cpp"), dd_string_cstr("a.cpp"), 120, 1765324800, 0, 0, 0},
	    {dd_string_cstr("docs"), dd_string_cstr("docs"), 0, 0, RT_WORKSPACE_NO_REPO,
	     RT_WORKSPACE_ENTRY_FOLDER | RT_WORKSPACE_ENTRY_LAZY, 0},
	};
	const dd_block* listing = NULL;
	rt_test_expect_true(run, rt_workspace_pack_listing(entries, 3, &listing) == DD_OK, dd_string_cstr("the listing packs"));
	size_t count = 0;
	const rt_workspace_file* files = rt_workspace_files_in(listing, &count);
	rt_test_expect_equal_size(run, 3, count, dd_string_cstr("three entries are read back"));
	if (count == 3)
	{
		rt_test_expect_equal_string(run, dd_string_cstr("src/a.cpp"), dd_block_string(listing, files[1].path),
		                            dd_string_cstr("a path resolves"));
		rt_test_expect_equal_size(run, 1, files[0].below, dd_string_cstr("a folder counts the entries below it"));
		rt_test_expect_true(run, (files[2].flags & RT_WORKSPACE_ENTRY_LAZY) != 0,
		                    dd_string_cstr("a lazy folder keeps its flag"));
		rt_test_expect_equal_size(run, 120, (size_t)files[1].size, dd_string_cstr("a file keeps its size"));
	}
	rt_block_free(listing);
}

static void should_unquote_paths_as_git_quotes_them_case(dd_test* t)
{
	rt_test_case(t, should_unquote_paths_as_git_quotes_them);
}

static void should_read_a_repository_status_and_its_folder_totals_case(dd_test* t)
{
	rt_test_case(t, should_read_a_repository_status_and_its_folder_totals);
}

static void should_not_read_a_status_when_git_does_not_start_case(dd_test* t)
{
	rt_test_case(t, should_not_read_a_status_when_git_does_not_start);
}

static void should_pack_the_listing_in_tree_order_case(dd_test* t)
{
	rt_test_case(t, should_pack_the_listing_in_tree_order);
}

static void should_keep_git_diagnostics_without_partial_status_case(dd_test* t)
{
	rt_test_case(t, should_keep_git_diagnostics_without_partial_status);
}

static void should_discover_git_checkouts_below_a_cmake_root_case(dd_test* t)
{
	rt_test_case(t, should_discover_git_checkouts_below_a_cmake_root);
}

static void should_refresh_new_repositories_from_search_case(dd_test* t)
{
	rt_test_case(t, should_refresh_new_repositories_from_search);
}

static const dd_test_case cases[] = {
	{"should_unquote_paths_as_git_quotes_them", should_unquote_paths_as_git_quotes_them_case},
	{"should_read_a_repository_status_and_its_folder_totals", should_read_a_repository_status_and_its_folder_totals_case},
	{"should_not_read_a_status_when_git_does_not_start", should_not_read_a_status_when_git_does_not_start_case},
	{"should_keep_git_diagnostics_without_partial_status", should_keep_git_diagnostics_without_partial_status_case},
	{"should_discover_git_checkouts_below_a_cmake_root", should_discover_git_checkouts_below_a_cmake_root_case},
	{"should_refresh_new_repositories_from_search", should_refresh_new_repositories_from_search_case},
	{"should_pack_the_listing_in_tree_order", should_pack_the_listing_in_tree_order_case},
};

const dd_test_suite rt_workspace_suite = {"workspace", cases, sizeof cases / sizeof cases[0]};
