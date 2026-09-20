// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The git module's cases: the argument lists, byte for byte as git_history.cpp, workspace.cpp and trends.cpp write
// them, the WSL drive rule, the cat-file --batch header, and a git log read into a history.

#include "rt_git.h"

#include "rt_test_support.h"

#include "rt_code.h"
#include "rt_seams.h"

#include <string.h>

// The argument list joined with single spaces, in arena: the form the cases compare.
static dd_string join_args(const dd_slice_string args, dd_arena* arena)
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

static void should_build_the_argument_lists_byte_for_byte(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string repo = dd_string_cstr("C:\\code\\apps\\rethinkify");
	dd_slice_string args;
	dd_slice_string* out = &args;

	rt_test_expect_true(run, rt_git_status_arguments(repo, arena, out) == DD_OK, dd_string_cstr("the status list builds"));
	rt_test_expect_equal_string(
		run,
		dd_string_cstr(
			"--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c status.renames=false status "
			"--porcelain=v2 --branch --untracked-files=all"),
		join_args(args, arena), dd_string_cstr("the status run, as workspace.cpp's status_arguments writes it"));

	rt_test_expect_true(run, rt_git_numstat_arguments(repo, arena, out) == DD_OK, dd_string_cstr("the numstat list builds"));
	rt_test_expect_equal_string(
	    run,
	    dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false diff HEAD --numstat --no-renames "
	                   "--no-ext-diff --no-textconv --no-color"),
	    join_args(args, arena), dd_string_cstr("the numstat run, as workspace.cpp's numstat_arguments writes it"));

	rt_test_expect_true(run, rt_git_show_arguments(repo, dd_string_cstr("src/a.cpp"), dd_string_cstr("HEAD"), arena, out) == DD_OK,
	                    dd_string_cstr("the show list builds"));
	rt_test_expect_equal_string(
	    run,
	    dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false cat-file -p HEAD:src/a.cpp"),
	    join_args(args, arena), dd_string_cstr("the show run, as workspace.cpp's show_arguments writes it"));

	rt_test_expect_true(run, rt_git_log_arguments(repo, arena, out) == DD_OK, dd_string_cstr("the log list builds"));
	rt_test_expect_equal_string(
	    run,
	    dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c diff.renames=false -C "
	                   "C:\\code\\apps\\rethinkify log --no-merges --max-count=500 --numstat "
	                   "--format=@%H%x09%ct%x09%an%x09%s"),
	    join_args(args, arena), dd_string_cstr("the log run, as git_history.cpp writes it"));

	rt_test_expect_true(run, rt_git_log_since_arguments(repo, 500, dd_string_cstr("2025-01-01"), arena, out) == DD_OK,
	                    dd_string_cstr("the log since list builds"));
	rt_test_expect_equal_string(
	    run,
	    dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c diff.renames=false -C "
	                   "C:\\code\\apps\\rethinkify log --no-merges --max-count=500 --numstat "
	                   "--format=@%H%x09%ct%x09%an%x09%s --since=2025-01-01"),
	    join_args(args, arena), dd_string_cstr("a log since a date adds --since last, as git_history.cpp does"));

	rt_test_expect_true(run, rt_git_batch_arguments(repo, arena, out) == DD_OK, dd_string_cstr("the batch list builds"));
	rt_test_expect_equal_string(
	    run, dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false cat-file --batch"),
	    join_args(args, arena), dd_string_cstr("the batch reader, as trends.cpp writes it"));

	// The audit's two reads take the read-only prefix too: no lock, no monitor, and the paths in UTF-8.
	rt_test_expect_true(run, rt_git_root_commits_arguments(repo, arena, out) == DD_OK,
	                    dd_string_cstr("the root commits list builds"));
	rt_test_expect_equal_string(
	    run,
	    dd_string_cstr(
	        "--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false rev-list --max-parents=0 HEAD"),
	    join_args(args, arena), dd_string_cstr("the audit's root commits run"));
	rt_test_expect_true(run, rt_git_files_arguments(repo, arena, out) == DD_OK,
	                    dd_string_cstr("the files list builds"));
	rt_test_expect_equal_string(
	    run, dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false ls-files"),
	    join_args(args, arena), dd_string_cstr("the audit's tracked files run"));
}

// Under WSL on a Windows drive the status and numstat runs take core.autocrlf=true; the log run does not (git_history.cpp).
static void should_compare_line_endings_only_for_a_windows_drive_under_wsl(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string repo = dd_string_cstr("/mnt/c/code/rethinkify");
	dd_slice_string args;
	rt_test_expect_true(run, rt_git_on_windows_drive(repo), dd_string_cstr("a folder on a drive under /mnt is one"));
	rt_test_expect_true(run, rt_git_status_arguments(repo, arena, &args) == DD_OK, dd_string_cstr("the status list builds"));
	rt_test_expect_equal_string(
		run,
		dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c core.autocrlf=true "
	                   "-c status.renames=false status --porcelain=v2 --branch --untracked-files=all"),
		join_args(args, arena), dd_string_cstr("the status run takes core.autocrlf=true on a drive"));
	rt_test_expect_true(run, rt_git_log_arguments(repo, arena, &args) == DD_OK, dd_string_cstr("the log list builds"));
	rt_test_expect_equal_string(
	    run,
	    dd_string_cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c diff.renames=false -C "
	                   "/mnt/c/code/rethinkify log --no-merges --max-count=500 --numstat "
	                   "--format=@%H%x09%ct%x09%an%x09%s"),
	    join_args(args, arena), dd_string_cstr("the log run takes no autocrlf, as git_history.cpp has it"));
	rt_test_expect_true(run, !rt_git_on_windows_drive(dd_string_cstr("/mnt/cc/x")), dd_string_cstr("a longer name is no drive"));
	rt_test_expect_true(run, !rt_git_on_windows_drive(dd_string_cstr("/home/c")), dd_string_cstr("a folder off /mnt is no drive"));
}

static void should_read_a_cat_file_batch_header(rt_test_run* run)
{
	rt_git_batch_header header;
	memset(&header, 0, sizeof header);
	rt_test_expect_true(run, rt_git_parse_batch_header(dd_string_cstr("a1b2c3 blob 42"), &header),
	                    dd_string_cstr("an object line parses"));
	rt_test_expect_equal_string(run, dd_string_cstr("blob"), header.type, dd_string_cstr("its type"));
	rt_test_expect_equal_i64(run, 42, (int64_t)header.size, dd_string_cstr("its size"));
	rt_test_expect_true(run, !header.missing, dd_string_cstr("an object is not missing"));

	rt_test_expect_true(run, rt_git_parse_batch_header(dd_string_cstr("HEAD:none missing"), &header),
	                    dd_string_cstr("a missing object parses"));
	rt_test_expect_true(run, header.missing, dd_string_cstr("git says it is missing"));
	rt_test_expect_true(run, !rt_git_parse_batch_header(dd_string_cstr("not a header"), &header),
	                    dd_string_cstr("a line of no form is refused"));
}

static void should_read_a_git_log_into_a_history(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string path = dd_string_cstr("C:\\code\\apps\\rethinkify");
	rt_git_parser* parser = NULL;
	rt_test_expect_true(run, rt_git_parser_init(&parser, arena, dd_string_cstr("rethinkify"), path) == DD_OK,
	                    dd_string_cstr("a parser starts"));
	rt_git_parse_line(parser, dd_string_cstr("@0123456789abcdef0123456789abcdef01234567\t1765324800\tZac\tfirst commit"));
	rt_git_parse_line(parser, dd_string_cstr("3\t1\tsrc/a.cpp"));
	rt_git_parse_line(parser, dd_string_cstr("-\t-\tdocs/image.png"));
	rt_test_expect_true(run, rt_git_parser_finish(parser, RT_HISTORY_COMMITS_MAX, rt_code_unix_to_day(1765324800) + 1) == DD_OK,
	                    dd_string_cstr("the parse finishes"));

	const dd_block* histories = NULL;
	rt_git_parser* parsers[1] = {parser};
	rt_test_expect_true(run, rt_git_pack(parsers, 1, &histories) == DD_OK, dd_string_cstr("the histories pack"));
	const rt_git_repo_info* repo = rt_git_repo_named(histories, path);
	rt_test_expect_true(run, repo != NULL, dd_string_cstr("the repository is found by its path"));
	if (repo != NULL)
	{
		size_t commits = 0;
		const rt_git_commit* list = rt_git_commits(histories, repo, &commits);
		rt_test_expect_equal_size(run, 1, commits, dd_string_cstr("one commit is read"));
		if (commits == 1)
		{
			rt_test_expect_equal_string(run, dd_string_cstr("0123456789ab"), dd_block_string(histories, list[0].hash),
			                            dd_string_cstr("the hash is kept to 12 characters"));
			rt_test_expect_equal_size(run, 2, list[0].touch_count, dd_string_cstr("two files were touched"));
			rt_test_expect_equal_i64(run, 3, list[0].total_added, dd_string_cstr("three lines were added"));
			rt_test_expect_equal_i64(run, 1, list[0].total_removed, dd_string_cstr("one line was removed"));
		}
		const rt_git_churn* churn = rt_git_churn_of(histories, repo, dd_string_cstr("src/a.cpp"));
		rt_test_expect_true(run, churn != NULL && churn->commits == 1 && churn->added == 3,
		                    dd_string_cstr("the file's churn is its lines in the one commit"));
	}
	rt_block_free(histories);
}

typedef struct browser_fake
{
	rt_test_run* run;
	size_t calls;
	bool cancel;
} browser_fake;

static bool has_arg(const rt_proc_request* request, const char* text)
{
	for (size_t i = 0; i < request->args.len; ++i)
		if (dd_string_eq(request->args.p[i], dd_string_cstr(text))) return true;
	return false;
}

static bool read_cancelled(void* ctx)
{
	const browser_fake* fake = ctx;
	return fake->cancel;
}

static dd_status browser_process(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* code,
                                 dd_error* error)
{
	(void)scratch;
	(void)error;
	browser_fake* fake = ctx;
	++fake->calls;
	*code = 0;
	rt_test_expect_true(fake->run, has_arg(request, "--no-optional-locks") && has_arg(request, "core.fsmonitor=false"),
	                    dd_string_cstr("History uses the read-only prefix"));
	if (has_arg(request, "log"))
	{
		rt_test_expect_true(fake->run, !has_arg(request, "--no-merges") && has_arg(request, "--max-count=3"),
		                    dd_string_cstr("includes merges and reads one extra for paging"));
		static const dd_string first = DD_STR("0123456789abcdef0123456789abcdef01234567\0" "30\0Ann\0one\tcommit");
		static const dd_string second = DD_STR("1111111111111111111111111111111111111111\0" "20\0Ben\0merge");
		static const dd_string third = DD_STR("2222222222222222222222222222222222222222\0" "10\0Ann\0root");
		if (dd_string_eq(request->folder, dd_string_cstr("repo-a")))
		{
			request->on_line(request->ctx, first);
			request->on_line(request->ctx, third);
		}
		else request->on_line(request->ctx, second);
		return DD_OK;
	}
	rt_test_expect_true(fake->run, has_arg(request, "show") && has_arg(request, "--root") &&
	                                  has_arg(request, "--diff-merges=first-parent") && has_arg(request, "--no-ext-diff") &&
	                                  has_arg(request, "--no-textconv") && has_arg(request, "--literal-pathspecs"),
	                    dd_string_cstr("compares root and merge commits without helpers or pathspec expansion"));
	if (has_arg(request, "--name-status"))
	{
		request->on_line(request->ctx, dd_string_cstr("R098\t\"old\\tfile\"\t-*.c"));
		request->on_line(request->ctx, dd_string_cstr("D\tsrc/deleted.c"));
		request->on_line(request->ctx, dd_string_cstr("A\t../outside"));
	}
	else
	{
		const dd_view_string args = request->args;
		rt_test_expect_true(fake->run, has_arg(request, "--patch") && args.len >= 3 &&
		                                  dd_string_eq(args.p[args.len - 3], dd_string_cstr("--")) &&
		                                  dd_string_eq(args.p[args.len - 2], dd_string_cstr("old\tfile")) &&
		                                  dd_string_eq(args.p[args.len - 1], dd_string_cstr("-*.c")),
		                    dd_string_cstr("both literal rename paths follow the option terminator"));
		request->on_line(request->ctx, dd_string_cstr("-old"));
		request->on_line(request->ctx, dd_string_cstr("+new"));
	}
	return DD_OK;
}

static void should_merge_repository_timelines(rt_test_run* run)
{
	browser_fake fake = {.run = run};
	const rt_seams saved = *rt_seams_get();
	rt_seams seams = saved;
	seams.ctx = &fake;
	seams.run_process = browser_process;
	rt_seams_set(&seams);
	const rt_git_reader reader = {DD_STR("git"), read_cancelled, &fake};
	const rt_git_source repos[] = {{DD_STR("A"), DD_STR("repo-a")}, {DD_STR("B"), DD_STR("repo-b")}};
	const dd_block* result = NULL;
	rt_test_expect_true(run, rt_git_timeline(&reader, repos, 2, 2, &result) == DD_OK && rt_git_more(result),
	                    dd_string_cstr("merged prefix has another page"));
	size_t count = 0;
	const rt_git_entry* rows = rt_git_entries(result, &count);
	if (rt_test_expect_equal_size(run, 2, count, dd_string_cstr("limit applies across repositories")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("one\tcommit"), dd_block_string(result, rows[0].subject),
		                            dd_string_cstr("subject retains tabs"));
		rt_test_expect_equal_size(run, 40, rows[0].hash.len, dd_string_cstr("full hash for the next read"));
		rt_test_expect_equal_i64(run, 20, rows[1].timestamp, dd_string_cstr("second repository interleaved by time"));
		rt_test_expect_equal_string(run, dd_string_cstr("repo-b"), dd_block_string(result, rows[1].repo),
		                            dd_string_cstr("repository path accompanies the commit"));
		rt_test_expect_equal_string(run, dd_string_cstr("Ben"), dd_block_string(result, rows[1].author),
		                            dd_string_cstr("commit author"));
	}
	rt_block_free(result);
	fake.cancel = true;
	rt_test_expect_true(run, rt_git_timeline(&reader, repos, 2, 2, &result) == DD_CANCELLED && result == NULL &&
	                            fake.calls == 2, dd_string_cstr("superseded read starts no process"));
	rt_seams_set(&saved);
}

static void should_read_literal_commit_changes(rt_test_run* run)
{
	browser_fake fake = {.run = run};
	const rt_seams saved = *rt_seams_get();
	rt_seams seams = saved;
	seams.ctx = &fake;
	seams.run_process = browser_process;
	rt_seams_set(&seams);
	const rt_git_reader reader = {DD_STR("git"), NULL, NULL};
	const dd_string repo = DD_STR("repo-a");
	const dd_string hash = DD_STR("0123456789abcdef0123456789abcdef01234567");
	const dd_block* result = NULL;
	rt_test_expect_true(run, rt_git_changed_files(&reader, repo, hash, &result) == DD_OK, dd_string_cstr("files read"));
	size_t count = 0;
	const rt_git_file* files = rt_git_files(result, &count);
	if (rt_test_expect_equal_size(run, 2, count, dd_string_cstr("unsafe paths excluded")))
	{
		rt_test_expect_true(run, files[0].status == 'R' && files[1].status == 'D', dd_string_cstr("rename and deletion"));
		const dd_block* patch = NULL;
		rt_test_expect_true(run, rt_git_patch(&reader, repo, hash, dd_block_string(result, files[0].path),
		                                      dd_block_string(result, files[0].old_path), &patch) == DD_OK,
		                    dd_string_cstr("selected file diff read"));
		rt_test_expect_equal_string(run, dd_string_cstr("-old\n+new\n"), rt_git_patch_text(patch),
		                            dd_string_cstr("diff lines retain their prefixes and breaks"));
		rt_block_free(patch);
	}
	rt_block_free(result);
	rt_test_expect_true(run, rt_git_changed_files(&reader, repo, dd_string_cstr("--all"), &result) == DD_INVALID_ARGUMENT &&
	                            rt_git_patch(&reader, repo, hash, dd_string_cstr("src/../x"), (dd_string){0}, &result) ==
	                                DD_INVALID_ARGUMENT && fake.calls == 2,
	                    dd_string_cstr("rejects unsafe revisions and paths before running git"));
	rt_seams_set(&saved);
}

static void should_merge_repository_timelines_case(dd_test* t)
{
	rt_test_case(t, should_merge_repository_timelines);
}

static void should_read_literal_commit_changes_case(dd_test* t)
{
	rt_test_case(t, should_read_literal_commit_changes);
}

static void should_build_the_argument_lists_byte_for_byte_case(dd_test* t)
{
	rt_test_case(t, should_build_the_argument_lists_byte_for_byte);
}

static void should_compare_line_endings_only_for_a_windows_drive_under_wsl_case(dd_test* t)
{
	rt_test_case(t, should_compare_line_endings_only_for_a_windows_drive_under_wsl);
}

static void should_read_a_cat_file_batch_header_case(dd_test* t)
{
	rt_test_case(t, should_read_a_cat_file_batch_header);
}

static void should_read_a_git_log_into_a_history_case(dd_test* t)
{
	rt_test_case(t, should_read_a_git_log_into_a_history);
}

static const dd_test_case cases[] = {
	{"should_merge_repository_timelines", should_merge_repository_timelines_case},
	{"should_read_literal_commit_changes", should_read_literal_commit_changes_case},
	{"should_build_the_argument_lists_byte_for_byte", should_build_the_argument_lists_byte_for_byte_case},
	{"should_compare_line_endings_only_for_a_windows_drive_under_wsl", should_compare_line_endings_only_for_a_windows_drive_under_wsl_case},
	{"should_read_a_cat_file_batch_header", should_read_a_cat_file_batch_header_case},
	{"should_read_a_git_log_into_a_history", should_read_a_git_log_into_a_history_case},
};

const dd_test_suite rt_git_suite = {"git", cases, sizeof cases / sizeof cases[0]};
