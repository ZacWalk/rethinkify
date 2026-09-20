// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The command-line cases: the words the arguments make, the path a window opens on, the agent sessions the arguments
// name, the audit options and the lines /spell prints. Each reads its arguments only, and no case runs a console mode.

#include "rt_cli.h"

#include "rt_path.h"
#include "rt_test_support.h"

#include <stdbool.h>
#include <stddef.h>

static void should_keep_the_spaces_of_a_quoted_word(rt_test_run* run)
{
	const dd_string args[] = {dd_string_cstr("rethinkify"), dd_string_cstr("/since:last week")};
	const rt_cli_audit_options options = rt_cli_audit_options_of(dd_view_string_make(args, 2));
	rt_test_expect_equal_string(run, dd_string_cstr("last week"), options.since,
	                            dd_string_cstr("the since date keeps its spaces"));
}

static void should_read_commits_and_default_to_thirty(rt_test_run* run)
{
	const dd_string args[] = {dd_string_cstr("rethinkify"), dd_string_cstr("/audit"), dd_string_cstr("/commits:5"),
	                          dd_string_cstr("--since:2024-06-01")};
	const rt_cli_audit_options read = rt_cli_audit_options_of(dd_view_string_make(args, 4));
	if (!rt_test_expect_equal_size(run, 5, read.commits, dd_string_cstr("the commits read")))
	{
		return;
	}
	if (!rt_test_expect_equal_string(run, dd_string_cstr("2024-06-01"), read.since,
	                                 dd_string_cstr("the since date read")))
	{
		return;
	}

	const dd_string none[] = {dd_string_cstr("rethinkify"), dd_string_cstr("/commits:0"),
	                          dd_string_cstr("/commits:many")};
	const rt_cli_audit_options defaults = rt_cli_audit_options_of(dd_view_string_make(none, 3));
	rt_test_expect_equal_size(run, 30, defaults.commits,
	                          dd_string_cstr("thirty commits when none is a number above zero"));
}

static void should_take_the_last_plain_argument_as_the_path(rt_test_run* run)
{
	const dd_string args[] = {dd_string_cstr("rethinkify"), dd_string_cstr("first-folder"),
	                          dd_string_cstr("second-folder")};
	dd_string path = {NULL, 0};
	if (!rt_test_expect_true(run, rt_cli_path_argument(dd_view_string_make(args, 3), &path),
	                         dd_string_cstr("a plain argument is the path")))
	{
		return;
	}
	if (!rt_test_expect_equal_string(run, dd_string_cstr("second-folder"), rt_path_leaf(path),
	                                 dd_string_cstr("the last plain argument is the path")))
	{
		return;
	}
	rt_test_expect_true(run, rt_path_is_absolute(path), dd_string_cstr("a relative path is made absolute"));
	rt_cli_free();
}

static void should_read_dot_as_the_current_folder(rt_test_run* run)
{
	const dd_string args[] = {dd_string_cstr("rethinkify"), dd_string_cstr(".")};
	dd_string path = {NULL, 0};
	if (!rt_test_expect_true(run, rt_cli_path_argument(dd_view_string_make(args, 2), &path),
	                         dd_string_cstr("a dot is a path")))
	{
		rt_cli_free();
		return;
	}
	rt_test_expect_true(run, rt_path_is_absolute(path) && !dd_string_eq(rt_path_leaf(path), dd_string_cstr(".")),
	                    dd_string_cstr("a dot is the current folder, absolute"));
	rt_cli_free();
}

static void should_name_an_agent_session_for_mcp_and_tool_only(rt_test_run* run)
{
	const dd_string mcp[] = {dd_string_cstr("rethinkify"), dd_string_cstr("-mcp")};
	const dd_string tool[] = {dd_string_cstr("rethinkify"), dd_string_cstr("-tool:status")};
	const dd_string test[] = {dd_string_cstr("rethinkify"), dd_string_cstr("/test")};
	if (!rt_test_expect_true(run, rt_cli_is_agent(dd_view_string_make(mcp, 2)),
	                         dd_string_cstr("-mcp names a session")))
	{
		return;
	}
	if (!rt_test_expect_true(run, rt_cli_is_agent(dd_view_string_make(tool, 2)),
	                         dd_string_cstr("-tool: names a call")))
	{
		return;
	}
	rt_test_expect_true(run, !rt_cli_is_agent(dd_view_string_make(test, 2)),
	                    dd_string_cstr("/test names no agent session"));
}

static void should_not_take_a_switch_as_the_path(rt_test_run* run)
{
	const dd_string args[] = {dd_string_cstr("rethinkify"), dd_string_cstr("-mcp"), dd_string_cstr("/test"),
	                          dd_string_cstr("--spell:word"), dd_string_cstr("/commits:5")};
	dd_string path = {NULL, 0};
	rt_test_expect_true(run, !rt_cli_path_argument(dd_view_string_make(args, 5), &path),
	                    dd_string_cstr("switches and modes name no path"));
}

static void should_not_take_a_path_from_a_tool_call(rt_test_run* run)
{
	const dd_string args[] = {dd_string_cstr("rethinkify"), dd_string_cstr("-tool:status"),
	                          dd_string_cstr("some-folder")};
	dd_string path = {NULL, 0};
	rt_test_expect_true(run, !rt_cli_path_argument(dd_view_string_make(args, 3), &path),
	                    dd_string_cstr("a tool call opens no window and takes no path"));
}

static void should_leave_the_window_to_a_plain_path_and_an_agent_session(rt_test_run* run)
{
	const dd_string path_args[] = {dd_string_cstr("rethinkify"), dd_string_cstr("some-folder")};
	if (!rt_test_expect_equal_i64(run, -1, rt_cli_run(dd_view_string_make(path_args, 2)),
	                              dd_string_cstr("a plain path opens the window")))
	{
		return;
	}
	const dd_string mcp_args[] = {dd_string_cstr("rethinkify"), dd_string_cstr("-mcp")};
	rt_test_expect_equal_i64(run, -1, rt_cli_run(dd_view_string_make(mcp_args, 2)),
	                         dd_string_cstr("an agent session is served by libdesktop"));
}

static void should_list_the_suggestions_of_a_word_the_checker_rejects(rt_test_run* run)
{
	static const dd_string words[] = {DD_STR("color"), DD_STR("cooler")};
	const dd_string diagnostics = dd_string_cstr("Spell checker created for en-US.");
	const rt_cli_spell_result with_sug = {
		.available = true,
		.valid = false,
		.suggestions = dd_view_string_make(words, 2),
		.diagnostics = diagnostics,
	};
	dd_string text = {NULL, 0};
	if (!rt_test_expect_true(run,
	                         rt_cli_spell_report(dd_string_cstr("colr"), &with_sug, rt_test_arena(run), &text) == DD_OK,
	                         dd_string_cstr("the report is written")))
	{
		return;
	}
	if (!rt_test_expect_equal_string(
			run,
			dd_string_cstr("Word: colr\nAvailable: yes\nDiagnostics: Spell checker created for en-US.\nValid: no\n"
	                       "Suggestions:\n- color\n- cooler\n"),
			text, dd_string_cstr("the lines of a rejected word with suggestions")))
	{
		return;
	}

	const rt_cli_spell_result no_sug = {
		.available = true,
		.valid = false,
		.suggestions = dd_view_string_make(NULL, 0),
		.diagnostics = diagnostics,
	};
	if (!rt_test_expect_true(run,
	                         rt_cli_spell_report(dd_string_cstr("colr"), &no_sug, rt_test_arena(run), &text) == DD_OK,
	                         dd_string_cstr("the report without suggestions is written")))
	{
		return;
	}
	rt_test_expect_equal_string(
		run,
		dd_string_cstr("Word: colr\nAvailable: yes\nDiagnostics: Spell checker created for en-US.\nValid: no\n"
	                   "Suggestions: (none)\n"),
		text, dd_string_cstr("the lines of a rejected word without suggestions"));
}

static void should_say_there_is_no_checker_instance_without_a_table(rt_test_run* run)
{
	const rt_cli_spell_result unavailable = {
		.available = false,
		.diagnostics = dd_string_cstr("No checker instance."),
	};
	dd_string text = {NULL, 0};
	if (!rt_test_expect_true(
			run, rt_cli_spell_report(dd_string_cstr("colour"), &unavailable, rt_test_arena(run), &text) == DD_OK,
			dd_string_cstr("the report is written")))
	{
		return;
	}
	rt_test_expect_equal_string(run, dd_string_cstr("Word: colour\nAvailable: no\nDiagnostics: No checker instance.\n"),
	                            text, dd_string_cstr("the lines of an unavailable checker"));
}

static void should_keep_the_spaces_of_a_quoted_word_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_spaces_of_a_quoted_word);
}

static void should_read_commits_and_default_to_thirty_case(dd_test* t)
{
	rt_test_case(t, should_read_commits_and_default_to_thirty);
}

static void should_take_the_last_plain_argument_as_the_path_case(dd_test* t)
{
	rt_test_case(t, should_take_the_last_plain_argument_as_the_path);
}

static void should_read_dot_as_the_current_folder_case(dd_test* t)
{
	rt_test_case(t, should_read_dot_as_the_current_folder);
}

static void should_name_an_agent_session_for_mcp_and_tool_only_case(dd_test* t)
{
	rt_test_case(t, should_name_an_agent_session_for_mcp_and_tool_only);
}

static void should_not_take_a_switch_as_the_path_case(dd_test* t)
{
	rt_test_case(t, should_not_take_a_switch_as_the_path);
}

static void should_not_take_a_path_from_a_tool_call_case(dd_test* t)
{
	rt_test_case(t, should_not_take_a_path_from_a_tool_call);
}

static void should_leave_the_window_to_a_plain_path_and_an_agent_session_case(dd_test* t)
{
	rt_test_case(t, should_leave_the_window_to_a_plain_path_and_an_agent_session);
}

static void should_list_the_suggestions_of_a_word_the_checker_rejects_case(dd_test* t)
{
	rt_test_case(t, should_list_the_suggestions_of_a_word_the_checker_rejects);
}

static void should_say_there_is_no_checker_instance_without_a_table_case(dd_test* t)
{
	rt_test_case(t, should_say_there_is_no_checker_instance_without_a_table);
}

static const dd_test_case cases[] = {
	{"should_keep_the_spaces_of_a_quoted_word", should_keep_the_spaces_of_a_quoted_word_case},
	{"should_read_commits_and_default_to_thirty", should_read_commits_and_default_to_thirty_case},
	{"should_take_the_last_plain_argument_as_the_path", should_take_the_last_plain_argument_as_the_path_case},
	{"should_read_dot_as_the_current_folder", should_read_dot_as_the_current_folder_case},
	{"should_name_an_agent_session_for_mcp_and_tool_only", should_name_an_agent_session_for_mcp_and_tool_only_case},
	{"should_not_take_a_switch_as_the_path", should_not_take_a_switch_as_the_path_case},
	{"should_not_take_a_path_from_a_tool_call", should_not_take_a_path_from_a_tool_call_case},
	{"should_leave_the_window_to_a_plain_path_and_an_agent_session",
	 should_leave_the_window_to_a_plain_path_and_an_agent_session_case},
	{"should_list_the_suggestions_of_a_word_the_checker_rejects",
	 should_list_the_suggestions_of_a_word_the_checker_rejects_case},
	{"should_say_there_is_no_checker_instance_without_a_table",
	 should_say_there_is_no_checker_instance_without_a_table_case},
};

const dd_test_suite rt_cli_suite = {"cli", cases, sizeof cases / sizeof cases[0]};
