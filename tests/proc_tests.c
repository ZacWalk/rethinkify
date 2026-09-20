// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The process runner's cases: a child's lines in their order, its standard error, its exit code, its timeout, a program
// that is not there, and a line longer than the limit.

#include "rt_proc.h"

#include "rt_test_support.h"

#include "rt_util.h"

#include "libdesktop/base/view.h"

#include <string.h>

typedef struct line_sink
{
	ld_string_buf out;
} line_sink;

static void collect(void* ctx, dd_string line)
{
	line_sink* sink = ctx;
	ld_string_buf_add(&sink->out, line);
	ld_string_buf_add(&sink->out, dd_string_cstr("\n"));
}

// Runs program with args, collecting its lines into sink. The platform's own shell runs the command text.
static dd_status run(rt_test_run* run_, dd_string program, const dd_string* args, size_t count, uint32_t timeout_ms,
                     line_sink* sink, int32_t* code)
{
	const rt_proc_request request = {
		.program = program,
		.args = ld_view_string_make(args, count),
		.folder = ld_string_make(NULL, 0),
		.on_line = collect,
		.ctx = sink,
		.timeout_ms = timeout_ms,
	};
	dd_error error;
	memset(&error, 0, sizeof error);
	return rt_proc_run(&request, rt_test_arena(run_), code, &error);
}

static dd_status run_shell(rt_test_run* run_, const char* command, uint32_t timeout_ms, line_sink* sink, int32_t* code)
{
	const bool windows = rt_host_is_windows();
	const dd_string program = windows ? dd_string_cstr("cmd.exe") : dd_string_cstr("/bin/sh");
	const dd_string args[] = {dd_string_cstr("/d"), windows ? dd_string_cstr("/c") : dd_string_cstr("-c"),
	                          dd_string_cstr(command)};
	const size_t first = windows ? 0 : 1;
	return run(run_, program, args + first, sizeof args / sizeof args[0] - first, timeout_ms, sink, code);
}

static bool new_sink(rt_test_run* run_, line_sink* sink)
{
	uint8_t* storage = dd_arena_alloc_uninit(rt_test_arena(run_), 64 * 1024, 1);
	if (storage == NULL) return false;
	sink->out = ld_string_buf_make(ld_slice_u8_make(storage, 64 * 1024));
	return true;
}

static void should_run_a_child_and_hand_over_its_lines_in_order(rt_test_run* run_)
{
	line_sink sink;
	if (!new_sink(run_, &sink))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	int32_t code = -1;
	const char* command = rt_host_is_windows() ? "echo one&echo two&echo three" : "printf 'one\\ntwo\\nthree\\n'";
	const dd_status status = run_shell(run_, command, 0, &sink, &code);
	rt_test_expect_true(run_, status == DD_OK, dd_string_cstr("the child ran to its end"));
	rt_test_expect_equal_string(run_, dd_string_cstr("one\ntwo\nthree\n"), ld_string_buf_text(&sink.out),
	                            dd_string_cstr("the lines, in order"));
	rt_test_expect_equal_i64(run_, 0, code, dd_string_cstr("the exit code"));
}

static void should_drop_a_child_standard_error(rt_test_run* run_)
{
	line_sink sink;
	if (!new_sink(run_, &sink))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	int32_t code = -1;
	const char* command = rt_host_is_windows() ? "echo bad 1>&2&echo ok" : "echo bad 1>&2; echo ok";
	rt_test_expect_true(run_, run_shell(run_, command, 0, &sink, &code) == DD_OK, dd_string_cstr("the child ran"));
	rt_test_expect_equal_string(run_, dd_string_cstr("ok\n"), ld_string_buf_text(&sink.out),
	                            dd_string_cstr("only the output"));
}

static void should_return_a_child_exit_code(rt_test_run* run_)
{
	line_sink sink;
	if (!new_sink(run_, &sink))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	int32_t code = -1;
	rt_test_expect_true(run_, run_shell(run_, "exit 3", 0, &sink, &code) == DD_OK,
	                    dd_string_cstr("a non-zero exit is still a run"));
	rt_test_expect_equal_i64(run_, 3, code, dd_string_cstr("the exit code"));
}

static void should_kill_a_child_that_runs_past_its_timeout(rt_test_run* run_)
{
	line_sink sink;
	if (!new_sink(run_, &sink))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	int32_t code = 0;
	const char* command = rt_host_is_windows() ? "ping -n 8 127.0.0.1 > nul" : "sleep 8";
	const dd_status status = run_shell(run_, command, 300, &sink, &code);
	rt_test_expect_true(run_, status == DD_TIMEOUT, dd_string_cstr("the timeout"));
	rt_test_expect_equal_i64(run_, -1, code, dd_string_cstr("a killed child has no exit code"));
}

static void should_refuse_a_program_that_is_not_there(rt_test_run* run_)
{
	line_sink sink;
	if (!new_sink(run_, &sink))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	int32_t code = 0;
	const dd_string args[] = {dd_string_cstr("x")};
	const dd_status status = run(run_, dd_string_cstr("rethinkify-no-such-program-xyz"), args, 1, 0, &sink, &code);
	rt_test_expect_true(run_, status == DD_NOT_FOUND || status == DD_IO, dd_string_cstr("a program that is not there"));
}

static void should_discard_a_line_longer_than_a_mebibyte(rt_test_run* run_)
{
	line_sink sink;
	if (!new_sink(run_, &sink))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	int32_t code = -1;
	const dd_status status = rt_host_is_windows()
	                             ? run(run_, dd_string_cstr("powershell.exe"),
	                                   (const dd_string[]){dd_string_cstr("-NoProfile"), dd_string_cstr("-Command"),
	                                                       dd_string_cstr(
															   "Write-Output ('a' * 1100000); Write-Output after")},
	                                   3, 0, &sink, &code)
	                             : run_shell(run_, "head -c 1100000 /dev/zero | tr '\\0' a; echo; echo after", 0, &sink,
	                                         &code);
	rt_test_expect_true(run_, status == DD_OK, dd_string_cstr("the child ran"));
	rt_test_expect_equal_string(run_, dd_string_cstr("after\n"), ld_string_buf_text(&sink.out),
	                            dd_string_cstr("the long line is not handed over, the short one is"));
}

static void should_run_a_child_and_hand_over_its_lines_in_order_case(dd_test* t)
{
	rt_test_case(t, should_run_a_child_and_hand_over_its_lines_in_order);
}

static void should_drop_a_child_standard_error_case(dd_test* t)
{
	rt_test_case(t, should_drop_a_child_standard_error);
}

static void should_return_a_child_exit_code_case(dd_test* t)
{
	rt_test_case(t, should_return_a_child_exit_code);
}

static void should_kill_a_child_that_runs_past_its_timeout_case(dd_test* t)
{
	rt_test_case(t, should_kill_a_child_that_runs_past_its_timeout);
}

static void should_refuse_a_program_that_is_not_there_case(dd_test* t)
{
	rt_test_case(t, should_refuse_a_program_that_is_not_there);
}

static void should_discard_a_line_longer_than_a_mebibyte_case(dd_test* t)
{
	rt_test_case(t, should_discard_a_line_longer_than_a_mebibyte);
}

// A partial clone's git, run through the runner, never fetches an object it lacks from its remote: the child inherits
// the environment with GIT_NO_LAZY_FETCH set.
static void should_run_a_child_that_may_not_fetch_lazily(rt_test_run* run_)
{
	line_sink sink;
	if (!new_sink(run_, &sink))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	int32_t code = -1;
	const char* command = rt_host_is_windows() ? "echo [%GIT_NO_LAZY_FETCH%]" : "echo \"[$GIT_NO_LAZY_FETCH]\"";
	rt_test_expect_true(run_, run_shell(run_, command, 0, &sink, &code) == DD_OK, dd_string_cstr("the child ran"));
	rt_test_expect_equal_string(run_, dd_string_cstr("[1]\n"), ld_string_buf_text(&sink.out),
	                            dd_string_cstr("the child's GIT_NO_LAZY_FETCH is 1"));
	const char* path = rt_host_is_windows() ? "echo [%PATH%]" : "echo \"[$PATH]\"";
	line_sink again;
	if (!new_sink(run_, &again))
	{
		rt_test_expect_true(run_, false, dd_string_cstr("the sink does not fit"));
		return;
	}
	rt_test_expect_true(run_, run_shell(run_, path, 0, &again, &code) == DD_OK, dd_string_cstr("the child ran again"));
	const dd_string text = ld_string_buf_text(&again.out);
	rt_test_expect_true(run_, text.len > 4 && text.p[1] != '%' && text.p[1] != ']',
	                    dd_string_cstr("the child still inherits the rest of the environment"));
}

static void should_run_a_child_that_may_not_fetch_lazily_case(dd_test* t)
{
	rt_test_case(t, should_run_a_child_that_may_not_fetch_lazily);
}

static const dd_test_case cases[] = {
	{"should_run_a_child_and_hand_over_its_lines_in_order", should_run_a_child_and_hand_over_its_lines_in_order_case},
	{"should_drop_a_child_standard_error", should_drop_a_child_standard_error_case},
	{"should_return_a_child_exit_code", should_return_a_child_exit_code_case},
	{"should_kill_a_child_that_runs_past_its_timeout", should_kill_a_child_that_runs_past_its_timeout_case},
	{"should_refuse_a_program_that_is_not_there", should_refuse_a_program_that_is_not_there_case},
	{"should_discard_a_line_longer_than_a_mebibyte", should_discard_a_line_longer_than_a_mebibyte_case},
	{"should_run_a_child_that_may_not_fetch_lazily", should_run_a_child_that_may_not_fetch_lazily_case},
};

const dd_test_suite rt_proc_suite = {"proc", cases, sizeof cases / sizeof cases[0]};
