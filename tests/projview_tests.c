// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_cmd.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_seams.h"
#include "rt_test_support.h"
#include "rt_tree.h"
#include "rt_util.h"

#include <string.h>

typedef struct terminal_spy
{
	uint32_t calls;
	char folder[512];
	char command[512];
	char title[128];
	dd_status answer;
} terminal_spy;

static void copy_field(char* dst, const size_t cap, const dd_string s)
{
	const size_t n = s.len < cap - 1 ? s.len : cap - 1;
	if (n != 0) memcpy(dst, s.p, n);
	dst[n] = '\0';
}

static dd_status fake_open_terminal(void* ctx, dd_string folder, dd_string command, dd_string title, dd_error* error)
{
	terminal_spy* spy = ctx;
	++spy->calls;
	copy_field(spy->folder, sizeof spy->folder, folder);
	copy_field(spy->command, sizeof spy->command, command);
	copy_field(spy->title, sizeof spy->title, title);
	if (spy->answer != DD_OK && error != NULL)
	{
		error->status = spy->answer;
		copy_field(error->text, sizeof error->text, dd_string_cstr("launch blocked"));
	}
	return spy->answer;
}

static const dd_block* install_node_project(rt_test_run* run, dd_string* out_folder)
{
	dd_string pkg = {0};
	const dd_string json = dd_string_cstr("{\"name\":\"demo\",\"scripts\":{\"start\":\"node index.js\"}}\n");
	if (!rt_test_file(run, dd_string_cstr("package.json"), &pkg) ||
	    !rt_test_write_file(run, pkg, dd_string_bytes(json)))
	{
		return NULL;
	}
	*out_folder = rt_path_parent(pkg);
	const rt_projects_root root = {.path = *out_folder, .name = dd_string_cstr("demo"), .is_repo = false};
	const dd_block* block = rt_projects_detect_block(&root, 1, &pkg, 1, rt_host_is_windows(), rt_host_system_name(),
	                                                 (dd_string){0}, true);
	if (block == NULL) return NULL;
	rt_app* app = rt_state();
	app->projects.block = block;
	app->projects.count = ((const rt_projects_block*)block)->project_count;
	return block;
}

static void should_open_a_blank_console_only_on_request(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_projects_state saved_projects = app->projects;
	const rt_tree_state saved_tree = app->tree;
	const dd_string saved_root = app->flow.root;
	const rt_view_focus saved_focus = app->flow.focus;
	const uint32_t saved_invalid = app->flow.invalid;
	const rt_code_category saved_category = app->sidebar.filter_category;
	const int32_t saved_day = app->sidebar.filter_day;
	memset(&app->projects, 0, sizeof app->projects);
	memset(&app->tree, 0, sizeof app->tree);
	const rt_seams saved_seams = *rt_seams_get();
	terminal_spy spy = {.answer = DD_OK};
	rt_seams installed = saved_seams;
	installed.ctx = &spy;
	installed.open_terminal = fake_open_terminal;
	rt_seams_set(&installed);

	dd_string folder = {0};
	const dd_block* block = install_node_project(run, &folder);
	if (rt_test_expect_true(run, block != NULL, dd_string_cstr("project block created")))
	{
		app->flow.root = folder;
		app->sidebar.filter_category = RT_CODE_COUNT;
		app->sidebar.filter_day = 0;
		dd_test* t = rt_test_of(run);
		DD_EXPECT_OK(t, rt_tree_populate());
		rt_tree_row_view row = {0};
		DD_EXPECT(t, rt_tree_row_at(0, &row) && row.folder);
		ui_event ev = {.type = UI_EV_SELECT, .id = RT_SIDE_FILES, .item = row.key};
		ev.in.selection.focus = row.key;
		DD_EXPECT_EQ_U64(t, UI_DONE, rt_tree_event(NULL, &ev, NULL));
		DD_EXPECT_EQ_U64(t, row.key, app->tree.cursor);
		DD_EXPECT_EQ_U64(t, 0, spy.calls);
		ev.type = UI_EV_OPEN;
		DD_EXPECT_EQ_U64(t, UI_DONE, rt_tree_event(NULL, &ev, NULL));
		DD_EXPECT_EQ_U64(t, 0, spy.calls);
		DD_EXPECT_EQ_U64(t, row.key, app->tree.collapsed_root);
		app->flow.focus = RT_FOCUS_LIST;
		DD_EXPECT(t, rt_cmd_run(RT_CMD_PROJECT_CONSOLE));
		DD_EXPECT_EQ_U64(t, 1, spy.calls);
		DD_EXPECT(t, spy.command[0] == 0);
		rt_test_expect_equal_string(run, folder, dd_string_cstr(spy.folder), dd_string_cstr("workspace root"));

		const rt_workspace_entry child = {.path = DD_STR("plain folder"), .name = DD_STR("plain folder"),
		                                  .repo = RT_WORKSPACE_NO_REPO, .flags = RT_WORKSPACE_ENTRY_FOLDER};
		const dd_block* listing = NULL;
		if (DD_EXPECT_OK(t, rt_workspace_pack_listing(&child, 1, &listing)))
		{
			rt_workspace_set_files(listing);
			DD_EXPECT_OK(t, rt_tree_populate());
			DD_EXPECT_EQ_U64(t, UI_DONE, rt_tree_event(NULL, &ev, NULL));
			DD_EXPECT_OK(t, rt_tree_populate());
			DD_EXPECT(t, rt_tree_row_at(1, &row) && row.folder);
			ev.type = UI_EV_CONTEXT;
			ev.item = row.key;
			DD_EXPECT_EQ_U64(t, UI_DONE, rt_tree_event(NULL, &ev, NULL));
			DD_EXPECT(t, rt_cmd_run(RT_CMD_PROJECT_CONSOLE));
			DD_EXPECT_EQ_U64(t, 2, spy.calls);
			DD_EXPECT(t, spy.command[0] == 0);
			DD_EXPECT(t, dd_string_eq(rt_path_leaf(dd_string_cstr(spy.folder)), child.name));
			DD_EXPECT(t, dd_string_eq(rt_path_parent(dd_string_cstr(spy.folder)), folder));
			spy.answer = DD_IO;
			DD_EXPECT(t, rt_cmd_run(RT_CMD_PROJECT_CONSOLE));
			rt_test_expect_equal_string(run, dd_string_cstr("Could not open console: launch blocked"),
			                            rt_chrome_message(), dd_string_cstr("launch failure"));
			rt_workspace_set_files(NULL);
		}
	}

	rt_tree_free();
	app->tree = saved_tree;
	app->flow.root = saved_root;
	app->flow.focus = saved_focus;
	app->flow.invalid = saved_invalid;
	app->sidebar.filter_category = saved_category;
	app->sidebar.filter_day = saved_day;
	rt_chrome_set_message((dd_string){0});
	rt_seams_set(&saved_seams);
	rt_block_free(block);
	app->projects = saved_projects;
}

static void should_open_a_blank_console_only_on_request_case(dd_test* t)
{
	rt_test_case(t, should_open_a_blank_console_only_on_request);
}

static const dd_test_case projview_cases[] = {
	{"should_open_a_blank_console_only_on_request", should_open_a_blank_console_only_on_request_case},
};

const dd_test_suite rt_projview_suite = {"projview", projview_cases, sizeof projview_cases / sizeof projview_cases[0]};
