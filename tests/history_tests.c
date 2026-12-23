// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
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
#include "rt_path.h"
#include "rt_seams.h"
#include "rt_test_support.h"
#include "rt_workspace.h"

#include "libdesktop/sys/thread.h"
#include "libdesktop/text/buffer.h"

#include <string.h>

typedef struct history_fake
{
	dd_status patch_status;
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
	rt_git_reset();
	dd_arena_free(&app->history.text);
	app->history.git = (dd_string){0};
	app->history.located = false;
	rt_seams_set(&saved_seams);
}

static void should_load_history_strip_preamble_and_report_stats_case(dd_test* t)
{
	rt_test_case(t, should_load_history_strip_preamble_and_report_stats);
}

static const dd_test_case cases[] = {
	{"should_load_history_strip_preamble_and_report_stats", should_load_history_strip_preamble_and_report_stats_case},
};

const dd_test_suite rt_history_suite = {"history", cases, sizeof cases / sizeof cases[0]};
