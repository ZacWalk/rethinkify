// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_history.h"

#include "rt_app.h"
#include "rt_git.h"
#include "rt_job.h"
#include "rt_main.h"
#include "rt_palette.h"
#include "rt_quick.h"
#include "rt_path.h"
#include "rt_seams.h"
#include "rt_test_support.h"
#include "rt_workspace.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/text/buffer.h"

#include <string.h>

typedef struct history_fake
{
	dd_status patch_status;
	bool steps; // a second commit, and a second change in every patch
	uint32_t posts;
} history_fake;

static bool has_arg(const rt_proc_request* req, const char* text)
{
	const dd_string wanted = dd_string_cstr(text);
	for (size_t i = 0; i < req->args.len; ++i)
	{
		if (dd_string_eq(req->args.p[i], wanted)) return true;
	}
	return false;
}

static dd_status fake_post(void* ctx, uint64_t token, int64_t value)
{
	(void)token;
	(void)value;
	history_fake* fake = ctx;
	++fake->posts;
	return DD_OK;
}

static dd_status fake_run_process(void* ctx, const rt_proc_request* req, dd_arena* scratch, int32_t* code,
                                  dd_error* error)
{
	(void)scratch;
	(void)error;
	history_fake* fake = ctx;
	*code = 0;
	if (has_arg(req, "log"))
	{
		static const dd_string commit = DD_STR("0123456789abcdef0123456789abcdef01234567\0"
		                                       "1735689600\0"
		                                       "Zac\0"
		                                       "Simplify History");
		req->on_line(req->ctx, commit);
		static const dd_string older = DD_STR("1111111111111111111111111111111111111111\0"
		                                      "1735603200\0"
		                                      "Ann\0"
		                                      "Tune the parser");
		if (fake->steps) req->on_line(req->ctx, older);
		return DD_OK;
	}
	if (has_arg(req, "--name-status"))
	{
		req->on_line(req->ctx, dd_string_cstr("R095\tsrc/old.c\tsrc/new.c"));
		req->on_line(req->ctx, dd_string_cstr("M\tsrc/app.c"));
		return DD_OK;
	}
	if (fake->patch_status != DD_OK) return fake->patch_status;
	req->on_line(req->ctx, dd_string_cstr("diff --git a/src/old.c b/src/new.c"));
	req->on_line(req->ctx, dd_string_cstr("index 1111111..2222222 100644"));
	req->on_line(req->ctx, dd_string_cstr("--- a/src/old.c"));
	req->on_line(req->ctx, dd_string_cstr("+++ b/src/new.c"));
	req->on_line(req->ctx, dd_string_cstr("@@ -1,2 +1,3 @@"));
	req->on_line(req->ctx, dd_string_cstr(" int x = 1;"));
	req->on_line(req->ctx, dd_string_cstr("-int y = 2;"));
	req->on_line(req->ctx, dd_string_cstr("+int y = 3;"));
	req->on_line(req->ctx, dd_string_cstr("+int z = 4;"));
	if (!fake->steps) return DD_OK;
	req->on_line(req->ctx, dd_string_cstr("@@ -40,1 +41,1 @@"));
	req->on_line(req->ctx, dd_string_cstr("-int a;"));
	req->on_line(req->ctx, dd_string_cstr("+int b;"));
	return DD_OK;
}

static void drain_timeline(rt_app* app)
{
	for (int spin = 0; spin < 400 && app->timeline.running != RT_HISTORY_IDLE; ++spin)
	{
		rt_on_job_done(RT_JOB_TIMELINE);
		if (app->timeline.running != RT_HISTORY_IDLE) sys_sleep_ms(5);
	}
}

static void should_load_history_strip_preamble_and_report_stats(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_seams saved_seams = *rt_seams_get();
	history_fake fake = {.patch_status = DD_OK};
	rt_seams seams = saved_seams;
	seams.ctx = &fake;
	seams.post = fake_post;
	seams.run_process = fake_run_process;
	rt_seams_set(&seams);

	dd_error err = {0};
	const dd_status started = rt_jobs_start(&app->jobs, 1, &err);
	rt_test_expect_true(run, started == DD_OK, dd_string_cstr("jobs start"));
	rt_test_expect_true(run, rt_git_set_executable(dd_string_cstr("git")) == DD_OK, dd_string_cstr("git exe set"));

	dd_string git_dir = {0};
	dd_string marker = {0};
	if (rt_test_file(run, dd_string_cstr(".git"), &marker) &&
	    rt_test_write_file(run, marker, dd_string_bytes(dd_string_cstr("gitdir: .git\n"))))
	{
		git_dir = rt_path_parent(marker);
		rt_test_expect_true(run, rt_workspace_scan(git_dir) == DD_OK, dd_string_cstr("workspace scanned"));

		rt_history_show(true);
		drain_timeline(app);

		const rt_history_state* s = &app->timeline;
		rt_test_expect_equal_string(run, dd_string_cstr("Commits"), dd_string_cstr(s->commits.title),
		                            dd_string_cstr("commits heading"));
		rt_test_expect_equal_string(run, dd_string_cstr("1"), dd_string_cstr(s->commits.count_text),
		                            dd_string_cstr("commits count badge"));
		rt_test_expect_equal_string(run, dd_string_cstr("2"), dd_string_cstr(s->files.count_text),
		                            dd_string_cstr("changed files count badge"));
		rt_test_expect_equal_string(run, dd_string_cstr("Simplify History"), dd_string_cstr(s->patch.comment),
		                            dd_string_cstr("commit subject"));
		rt_test_expect_equal_string(run, dd_string_cstr("0123456789"), dd_string_cstr(s->patch.hash_text),
		                            dd_string_cstr("short commit hash"));
		rt_test_expect_true(run, s->patch.hash_label.color == rt_palette_current()->accent,
		                    dd_string_cstr("hash uses accent color"));
		rt_test_expect_equal_string(run, dd_string_cstr("src/new.c"), dd_string_cstr(s->patch.title),
		                            dd_string_cstr("selected file path"));
		rt_test_expect_equal_string(run, dd_string_cstr("+2"), dd_string_cstr(s->patch.added_text),
		                            dd_string_cstr("added line count"));
		rt_test_expect_equal_string(run,
		                            dd_string_cstr("\xE2\x88\x92"
		                                           "1"),
		                            dd_string_cstr(s->patch.removed_text), dd_string_cstr("removed line count"));
		if (rt_test_expect_true(run, s->patch.text != NULL && txt_buffer_line_count(s->patch.text) >= 1,
		                        dd_string_cstr("patch buffer populated")))
		{
			rt_test_expect_equal_string(run, dd_string_cstr("@@ -1,2 +1,3 @@"), txt_buffer_line(s->patch.text, 0),
			                            dd_string_cstr("diff header preamble stripped before first hunk"));
		}

		// Oversized diff reports the 8 MB limit rather than asking the user to retry.
		fake.patch_status = DD_LIMIT;
		rt_history_refresh();
		drain_timeline(app);
		rt_test_expect_equal_string(run, dd_string_cstr("Diff exceeds the 8 MB display limit."),
		                            dd_string_cstr(s->message), dd_string_cstr("limit error message"));

		rt_history_reset_workspace();
		rt_test_expect_equal_string(run, dd_string_cstr(""), dd_string_cstr(s->message),
		                            dd_string_cstr("workspace reset clears status message"));
	}

	rt_history_show(false);
	rt_jobs_stop(&app->jobs);
	rt_history_free();
	rt_workspace_reset();
	dd_arena_free(&app->git.text);
	app->git.path = (dd_string){0};
	app->git.located = false;
	rt_seams_set(&saved_seams);
}

// Where History stands: the commit, the file and the line of its patch, in one number a case can name.
static int32_t place(int32_t commit, int32_t file, int32_t line)
{
	return commit * 10000 + file * 100 + line;
}

static int32_t history_place(void)
{
	const rt_history_state* s = &rt_state()->timeline;
	return place((int32_t)s->commits.selected, (int32_t)s->files.selected,
	             s->patch.text != NULL ? (int32_t)txt_buffer_cursor(s->patch.text).y : -1);
}

static void check_steps(rt_test_run* run)
{
	rt_app* app = rt_state();
	dd_test* t = rt_test_of(run);
	size_t at = 0;
	size_t count = 0;
	// The changes begin on lines 0 and 5 of every patch; the reader starts on the first.
	const int32_t forward[] = {place(0, 0, 5), place(0, 1, 0), place(0, 1, 5), place(1, 0, 0),
	                           place(1, 0, 5), place(1, 1, 0), place(1, 1, 5)};
	const size_t steps = sizeof forward / sizeof forward[0];
	DD_EXPECT(t, rt_history_can_step());
	DD_EXPECT_EQ_I64(t, place(0, 0, 0), history_place());
	for (size_t i = 0; i < steps; ++i)
	{
		DD_EXPECT(t, rt_history_step_change(true));
		drain_timeline(app);
		DD_EXPECT_EQ_I64(t, forward[i], history_place());
	}
	rt_history_position(&at, &count);
	DD_EXPECT(t, at == 2 && count == 2);
	DD_EXPECT(t, !rt_history_step_change(true));
	DD_EXPECT_EQ_I64(t, forward[steps - 1], history_place());
	rt_test_expect_equal_string(run, dd_string_cstr("That is the oldest change"), dd_string_cstr(app->timeline.message),
	                            dd_string_cstr("the end says so"));
	for (size_t i = steps - 1; i-- > 0;)
	{
		DD_EXPECT(t, rt_history_step_change(false));
		drain_timeline(app);
		DD_EXPECT_EQ_I64(t, forward[i], history_place());
	}

	// A step by file goes to the first change of the next, in the older commit past the last.
	DD_EXPECT(t, rt_history_step_file(true));
	drain_timeline(app);
	DD_EXPECT(t, rt_history_step_file(true));
	drain_timeline(app);
	DD_EXPECT_EQ_I64(t, place(1, 0, 0), history_place());

	rt_history_select_commit(0);
	drain_timeline(app);
	DD_EXPECT_EQ_I64(t, place(0, 0, 0), history_place());

	// The box finds a commit by its subject, its author or its hash.
	const char* const queries[] = {"parser", "Ann", "1111", "1111111111111111111111111111111111111111"};
	for (size_t i = 0; i < sizeof queries / sizeof queries[0]; ++i)
	{
		DD_EXPECT_OK(t, rt_quick_query(RT_PREFIX_HISTORY, dd_string_cstr(queries[i]), (uint32_t)i + 1));
		const rt_quick_row* rows = rt_quick_rows(&count);
		if (DD_EXPECT(t, count == 1)) DD_EXPECT(t, rows[0].kind == RT_QUICK_COMMIT && rows[0].target == 1);
	}
	// These letters are all in the newest commit's hash, but not at its start.
	DD_EXPECT_OK(t, rt_quick_query(RT_PREFIX_HISTORY, dd_string_cstr("89abc"), 9));
	const rt_quick_row* rows = rt_quick_rows(&count);
	DD_EXPECT(t, count == 0 || rows[0].kind == RT_QUICK_MESSAGE);
	rt_quick_free();
}

static void should_step_through_changes_files_and_commits(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_seams saved_seams = *rt_seams_get();
	history_fake fake = {.patch_status = DD_OK, .steps = true};
	rt_seams seams = saved_seams;
	seams.ctx = &fake;
	seams.post = fake_post;
	seams.run_process = fake_run_process;
	rt_seams_set(&seams);
	dd_test* t = rt_test_of(run);
	dd_string marker = {0};
	DD_EXPECT(t, !rt_history_can_step());
	if (DD_EXPECT_OK(t, rt_jobs_start(&app->jobs, 1, NULL)))
	{
		// A folder of its own: the case's has a random name, whose digits a search for a hash can match.
		if (DD_EXPECT_OK(t, rt_git_set_executable(dd_string_cstr("git"))) &&
		    rt_test_file(run, dd_string_cstr("repo/.git"), &marker) &&
		    DD_EXPECT_OK(t, sys_dir_create_chain(rt_path_parent(marker), NULL)) &&
		    rt_test_write_file(run, marker, dd_string_bytes(dd_string_cstr("gitdir: .git\n"))) &&
		    DD_EXPECT_OK(t, rt_workspace_scan(rt_path_parent(marker))))
		{
			rt_history_show(true);
			drain_timeline(app);
			check_steps(run);
			rt_history_reset_workspace();
			rt_history_show(false);
		}
		rt_jobs_stop(&app->jobs);
	}
	rt_history_free();
	rt_workspace_reset();
	dd_arena_free(&app->git.text);
	app->git.path = (dd_string){0};
	app->git.located = false;
	rt_seams_set(&saved_seams);
}

static void should_step_through_changes_files_and_commits_case(dd_test* t)
{
	rt_test_case(t, should_step_through_changes_files_and_commits);
}

static void should_load_history_strip_preamble_and_report_stats_case(dd_test* t)
{
	rt_test_case(t, should_load_history_strip_preamble_and_report_stats);
}

static const dd_test_case cases[] = {
	{"should_load_history_strip_preamble_and_report_stats", should_load_history_strip_preamble_and_report_stats_case},
	{"should_step_through_changes_files_and_commits", should_step_through_changes_files_and_commits_case},
};

const dd_test_suite rt_history_suite = {"history", cases, sizeof cases / sizeof cases[0]};
