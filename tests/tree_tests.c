// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Files tab's cases: the rows of a listing with its folders shut and open, the sidebar's category and day filters,
// events sent to rt_tree_event, the names a file may take, and the moves a drop may make.

#include "rt_tree.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_sidebar.h"
#include "rt_test_support.h"
#include "rt_workspace.h"

#include "libdesktop/text/date.h"
#include "libdesktop/sys/path.h"

#include <stdint.h>
#include <string.h>

#define TREE_TEST_DAY_TICKS (TXT_DATE_OFFSET_1970 + UINT64_C(31536000) * TXT_DATE_INTERVALS_PER_SECOND)

static bool listing_set(rt_test_run* run)
{
	const rt_workspace_entry entries[] = {
		{.path = DD_STR("docs"),
	     .name = DD_STR("docs"),
	     .repo = RT_WORKSPACE_NO_REPO,
	     .flags = RT_WORKSPACE_ENTRY_FOLDER,
	     .below = 3},
		{.path = DD_STR("docs/a.md"), .name = DD_STR("a.md"), .repo = RT_WORKSPACE_NO_REPO},
		{.path = DD_STR("docs/sub"),
	     .name = DD_STR("sub"),
	     .repo = RT_WORKSPACE_NO_REPO,
	     .flags = RT_WORKSPACE_ENTRY_FOLDER,
	     .below = 1},
		{.path = DD_STR("docs/sub/c.cpp"), .name = DD_STR("c.cpp"), .repo = RT_WORKSPACE_NO_REPO},
		{.path = DD_STR("lazy"),
	     .name = DD_STR("lazy"),
	     .repo = RT_WORKSPACE_NO_REPO,
	     .flags = RT_WORKSPACE_ENTRY_FOLDER | RT_WORKSPACE_ENTRY_LAZY},
		{.path = DD_STR("main.cpp"),
	     .name = DD_STR("main.cpp"),
	     .repo = RT_WORKSPACE_NO_REPO,
	     .modified = (int64_t)TREE_TEST_DAY_TICKS},
		{.path = DD_STR("README.md"), .name = DD_STR("README.md"), .repo = RT_WORKSPACE_NO_REPO},
	};
	const dd_block* block = NULL;
	const dd_status status = rt_workspace_pack_listing(entries, sizeof entries / sizeof entries[0], &block);
	if (!rt_test_expect_true(run, status == DD_OK && block != NULL, dd_string_cstr("the listing packs"))) return false;
	rt_workspace_set_files(block);

	rt_tree_state* t = &rt_state()->tree;
	t->cursor = 0;
	t->expanded_count = 0;
	t->rename_key = 0;
	t->asking = false;
	rt_state()->sidebar.filter_category = RT_CODE_COUNT;
	rt_state()->sidebar.filter_day = 0;
	return true;
}

static void listing_clear(void)
{
	rt_tree_state* t = &rt_state()->tree;
	if (t->ready)
	{
		dd_arena_free(&t->text);
		dd_arena_free(&t->build);
		dd_arena_free(&t->call);
	}
	memset(t, 0, sizeof *t);
	rt_workspace_set_files(NULL);
}

static size_t rows_now(void)
{
	(void)rt_tree_populate();
	return rt_tree_row_count();
}

static bool row_is(size_t index, dd_string name, uint32_t depth, bool folder)
{
	rt_tree_row_view row;
	return rt_tree_row_at(index, &row) && row.name.len == name.len && memcmp(row.name.p, name.p, name.len) == 0 &&
	       row.depth == depth && row.folder == folder;
}

static void send_open(uint64_t key)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_OPEN;
	e.id = RT_SIDE_FILES;
	e.item = key;
	(void)rt_tree_event(NULL, &e, NULL);
}

static void send_expand(uint64_t key, bool expand)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)(expand ? UI_EV_EXPAND : UI_EV_COLLAPSE);
	e.id = RT_SIDE_FILES;
	e.item = key;
	(void)rt_tree_event(NULL, &e, NULL);
}

static void send_select(uint64_t focus, uint64_t anchor, uint32_t count)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_SELECT;
	e.id = RT_SIDE_FILES;
	e.item = focus;
	e.in.selection.focus = focus;
	e.in.selection.anchor = anchor;
	e.in.selection.count = count;
	(void)rt_tree_event(NULL, &e, NULL);
}

static uint64_t key_at(size_t index)
{
	rt_tree_row_view row;
	return rt_tree_row_at(index, &row) ? row.key : 0;
}

static void should_list_the_top_level_and_hide_the_entries_of_a_shut_folder(rt_test_run* run)
{
	if (!listing_set(run)) return;
	rt_test_expect_equal_size(run, 4, rows_now(),
	                          dd_string_cstr("docs, lazy, main.cpp and README.md are the top level"));
	rt_tree_row_view row;
	rt_test_expect_true(run, rt_tree_row_at(0, &row) && row.folder && !row.expanded,
	                    dd_string_cstr("docs is a folder shut"));
	rt_test_expect_true(run, rt_tree_row_at(1, &row) && row.folder && row.lazy,
	                    dd_string_cstr("lazy is a folder whose entries are not read yet"));
	rt_test_expect_true(run, row_is(2, dd_string_cstr("main.cpp"), 0, false),
	                    dd_string_cstr("main.cpp is a file at the top"));
	rt_test_expect_true(run, row_is(3, dd_string_cstr("README.md"), 0, false), dd_string_cstr("README.md is last"));
	listing_clear();
}

static void should_show_the_entries_of_an_open_folder_at_their_depth(rt_test_run* run)
{
	if (!listing_set(run)) return;
	(void)rows_now();
	send_open(key_at(0));
	rt_test_expect_equal_size(run, 6, rows_now(),
	                          dd_string_cstr("docs opened shows a.md and sub, and sub is still shut"));
	rt_test_expect_true(run, row_is(1, dd_string_cstr("a.md"), 1, false), dd_string_cstr("a.md is one deep"));
	rt_test_expect_true(run, row_is(2, dd_string_cstr("sub"), 1, true), dd_string_cstr("sub is a folder one deep"));
	send_expand(key_at(2), true);
	rt_test_expect_equal_size(run, 7, rows_now(), dd_string_cstr("sub opened shows c.cpp two deep"));
	rt_test_expect_true(run, row_is(3, dd_string_cstr("c.cpp"), 2, false), dd_string_cstr("c.cpp is two deep"));
	send_expand(key_at(0), false);
	rt_test_expect_equal_size(run, 4, rows_now(), dd_string_cstr("docs shut again hides everything below it"));
	listing_clear();
}

static void should_show_only_what_a_category_filter_matches_and_the_folders_holding_it(rt_test_run* run)
{
	if (!listing_set(run)) return;
	rt_state()->sidebar.filter_category = RT_CODE_CPP_SOURCE;
	rt_test_expect_equal_size(run, 4, rows_now(), dd_string_cstr("the C++ sources, with the folders that hold them"));
	rt_test_expect_true(run, row_is(0, dd_string_cstr("docs"), 0, true), dd_string_cstr("docs holds c.cpp"));
	rt_test_expect_true(run, row_is(1, dd_string_cstr("sub"), 1, true), dd_string_cstr("sub holds c.cpp"));
	rt_test_expect_true(run, row_is(2, dd_string_cstr("c.cpp"), 2, false), dd_string_cstr("c.cpp is shown below sub"));
	rt_test_expect_true(run, row_is(3, dd_string_cstr("main.cpp"), 0, false),
	                    dd_string_cstr("main.cpp is shown at the top"));
	listing_clear();
}

static void should_show_only_the_files_modified_on_the_filtered_day(rt_test_run* run)
{
	if (!listing_set(run)) return;
	const int32_t day = rt_code_ticks_to_day(TREE_TEST_DAY_TICKS);
	rt_test_expect_true(run, day != 0, dd_string_cstr("the day of main.cpp is a day"));
	rt_state()->sidebar.filter_day = day;
	rt_test_expect_equal_size(run, 1, rows_now(), dd_string_cstr("one day shows main.cpp and no folder"));
	rt_test_expect_true(run, row_is(0, dd_string_cstr("main.cpp"), 0, false),
	                    dd_string_cstr("main.cpp is the day's file"));
	listing_clear();
}

static void should_move_the_cursor_on_select_without_opening_folders(rt_test_run* run)
{
	if (!listing_set(run)) return;
	(void)rows_now();
	const uint64_t docs = key_at(0);
	const uint64_t lazy = key_at(1);
	send_select(docs, docs, 1);
	rt_test_expect_true(run, rt_state()->tree.cursor == docs, dd_string_cstr("select moves the cursor to docs"));
	send_select(lazy, lazy, 1);
	rt_test_expect_true(run, rt_state()->tree.cursor == lazy, dd_string_cstr("select moves the cursor to lazy"));
	rt_test_expect_equal_size(run, 4, rows_now(), dd_string_cstr("select opens no folder"));
	listing_clear();
}

static void should_collapse_every_open_folder(rt_test_run* run)
{
	if (!listing_set(run)) return;
	(void)rows_now();
	send_expand(key_at(0), true);
	rt_test_expect_equal_size(run, 6, rows_now(), dd_string_cstr("docs opened shows its children"));
	rt_tree_collapse_all();
	rt_test_expect_equal_size(run, 4, rows_now(), dd_string_cstr("collapse all shuts every folder"));
	listing_clear();
}

static void should_key_each_row_by_its_path(rt_test_run* run)
{
	if (!listing_set(run)) return;
	(void)rows_now();
	rt_tree_row_view row;
	rt_test_expect_true(run, rt_tree_row_at(0, &row) && row.key == rt_path_key(dd_string_cstr("docs")),
	                    dd_string_cstr("the row of docs is keyed by its path"));
	rt_test_expect_true(run, rt_tree_row_at(1, &row) && row.lazy && row.path.len == 4,
	                    dd_string_cstr("lazy is the folder at the path lazy"));
	listing_clear();
}

static void should_mark_project_folders_without_duplicating_the_hierarchy(rt_test_run* run)
{
	dd_test* t = rt_test_of(run);
	dd_string pkg;
	dd_string nested;
	if (!rt_test_file(run, dd_string_cstr("package.json"), &pkg) ||
	    !rt_test_file(run, dd_string_cstr("docs/sub/package.json"), &nested))
		return;
	const dd_string root = rt_path_parent(pkg);
	const dd_string project_folder = rt_path_parent(nested);
	if (!DD_EXPECT_OK(t, sys_dir_create_chain(project_folder, NULL)) ||
	    !rt_test_write_file(run, pkg, dd_string_bytes(dd_string_cstr("{\"name\":\"workspace\"}"))) ||
	    !rt_test_write_file(run, nested,
	                        dd_string_bytes(
								dd_string_cstr("{\"name\":\"nested\",\"scripts\":{\"start\":\"node index.js\"}}"))) ||
	    !listing_set(run))
		return;
	const rt_projects_root from = {.path = root, .name = DD_STR("workspace")};
	const dd_string manifests[] = {pkg, nested};
	const dd_block* block = rt_projects_detect_block(&from, 1, manifests, 2, false, dd_string_cstr("Linux"),
	                                                 (dd_string){0}, true);
	rt_app* app = rt_state();
	if (DD_EXPECT(t, block != NULL && ((const rt_projects_block*)block)->project_count == 2))
	{
		const dd_block* saved_projects = app->projects.block;
		const size_t saved_count = app->projects.count;
		const uint32_t saved_job_generation = app->jobs.generation[RT_JOB_PROJECTS];
		const uint32_t saved_project_generation = app->projects.generation;
		const uint32_t saved_invalid = app->flow.invalid;
		const dd_string saved_root = app->flow.root;
		app->projects.block = NULL;
		app->projects.count = 0;
		app->flow.root = root;
		app->flow.invalid = 0;
		DD_EXPECT_EQ_U64(t, 4, rows_now());
		const rt_ticket ticket = {RT_JOB_PROJECTS, 1};
		app->jobs.generation[RT_JOB_PROJECTS] = ticket.generation;
		app->projects.generation = ticket.generation;
		rt_projects_job_done(ticket, block);
		DD_EXPECT(t, (app->flow.invalid & RT_INVALID_LISTS) != 0);

		DD_EXPECT_EQ_U64(t, 5, rows_now());
		const uint64_t project_root = key_at(0);
		DD_EXPECT(t, row_is(0, dd_string_cstr("workspace"), 0, true));
		DD_EXPECT(t, row_is(1, dd_string_cstr("docs"), 1, true));
		size_t project_index = 0;
		DD_EXPECT(t, !rt_tree_project_of(key_at(1), &project_index));
		send_expand(project_root, false);
		DD_EXPECT_EQ_U64(t, 1, rows_now());

		rt_tree_select_path(project_folder);
		DD_EXPECT_EQ_U64(t, 7, rows_now());
		DD_EXPECT(t, row_is(2, dd_string_cstr("a.md"), 2, false));
		DD_EXPECT(t, row_is(3, dd_string_cstr("sub"), 2, true));
		const uint64_t child = key_at(3);
		DD_EXPECT_EQ_U64(t, child, app->tree.cursor);
		rt_project project = {0};
		DD_EXPECT(t, rt_tree_project_of(child, &project_index) && rt_projects_at(project_index, &project));
		rt_test_expect_equal_string(run, dd_string_cstr("nested"), project.name, dd_string_cstr("manifest name"));
		rt_test_expect_equal_string(run, project_folder, rt_tree_path_of(child), dd_string_cstr("project folder"));
		send_expand(child, true);
		DD_EXPECT_EQ_U64(t, 8, rows_now());
		DD_EXPECT(t, row_is(4, dd_string_cstr("c.cpp"), 3, false));
		DD_EXPECT(t, !rt_tree_project_of(key_at(4), &project_index));

		rt_tree_collapse_all();
		DD_EXPECT_EQ_U64(t, 5, rows_now());
		app->sidebar.filter_category = RT_CODE_CPP_SOURCE;
		DD_EXPECT_EQ_U64(t, 5, rows_now());
		DD_EXPECT(t, row_is(3, dd_string_cstr("c.cpp"), 3, false));
		app->sidebar.filter_category = RT_CODE_COUNT;

		rt_tree_select_path(root);
		send_expand(project_root, false);
		DD_EXPECT_EQ_U64(t, 1, rows_now());
		const dd_string saved_workspace_root = app->workspace.root;
		app->workspace.root = (dd_string){0};
		DD_EXPECT_OK(t, rt_tree_new_folder());
		app->workspace.root = saved_workspace_root;
		dd_string new_folder;
		if (rt_test_file(run, dd_string_cstr("new-folder"), &new_folder))
		{
			sys_file_info info = {0};
			DD_EXPECT_OK(t, sys_path_info(new_folder, &info, NULL));
			DD_EXPECT_EQ_U64(t, SYS_KIND_DIRECTORY, info.kind);
		}
		DD_EXPECT_EQ_U64(t, 5, rows_now());
		app->projects.block = saved_projects;
		app->projects.count = saved_count;
		app->jobs.generation[RT_JOB_PROJECTS] = saved_job_generation;
		app->projects.generation = saved_project_generation;
		app->flow.invalid = saved_invalid;
		app->flow.root = saved_root;
		DD_EXPECT(t, !rt_tree_project_of(project_root, &project_index));
	}
	rt_block_free(block);
	listing_clear();
}

static void should_accept_the_names_a_file_may_take(rt_test_run* run)
{
	rt_test_expect_true(run, rt_tree_is_valid_name(dd_string_cstr("notes.md")), dd_string_cstr("a plain name"));
	rt_test_expect_true(run, rt_tree_is_valid_name(dd_string_cstr("a b")), dd_string_cstr("a name with a space"));
	rt_test_expect_true(run, rt_tree_is_valid_name(dd_string_cstr(".gitignore")),
	                    dd_string_cstr("a name that starts with a dot"));
	rt_test_expect_true(run, rt_tree_is_valid_name(dd_string_cstr("COM10")), dd_string_cstr("COM10 is no device name"));
	rt_test_expect_true(run, rt_tree_is_valid_name(dd_string_cstr("con2")), dd_string_cstr("con2 is no device name"));
}

static void should_refuse_the_names_a_file_may_not_take(rt_test_run* run)
{
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("")), dd_string_cstr("an empty name"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr(".")), dd_string_cstr("the current folder"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("..")), dd_string_cstr("the folder above"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("name.")), dd_string_cstr("a name ending in a dot"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("name ")),
	                    dd_string_cstr("a name ending in a space"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("a/b")), dd_string_cstr("a slash"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("a\\b")), dd_string_cstr("a backslash"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("a:b")), dd_string_cstr("a colon"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("a?b")), dd_string_cstr("a question mark"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("a|b")), dd_string_cstr("a bar"));
	rt_test_expect_true(run,
	                    !rt_tree_is_valid_name(dd_string_cstr("a\x01"
	                                                          "b")),
	                    dd_string_cstr("a control character"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("CON")), dd_string_cstr("CON is a device"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("nul.md")),
	                    dd_string_cstr("a device name with an extension"));
	rt_test_expect_true(run, !rt_tree_is_valid_name(dd_string_cstr("lpt9.log")), dd_string_cstr("LPT9 is a device"));
	char long_name[256];
	memset(long_name, 'a', sizeof long_name);
	rt_test_expect_true(run, !rt_tree_is_valid_name(ld_string_make((const uint8_t*)long_name, sizeof long_name)),
	                    dd_string_cstr("a name of 256 bytes is too long"));
}

static void should_drop_items_only_where_they_may_go(rt_test_run* run)
{
	rt_test_expect_true(run, rt_tree_may_drop(dd_string_cstr("a.txt"), false, dd_string_cstr("docs")),
	                    dd_string_cstr("a file moves into a folder"));
	rt_test_expect_true(run, !rt_tree_may_drop(dd_string_cstr("docs"), true, dd_string_cstr("docs")),
	                    dd_string_cstr("a folder never moves into itself"));
	rt_test_expect_true(run, !rt_tree_may_drop(dd_string_cstr("docs"), true, dd_string_cstr("docs/sub")),
	                    dd_string_cstr("nor below itself"));
	rt_test_expect_true(run, !rt_tree_may_drop(dd_string_cstr("docs/sub"), true, dd_string_cstr("docs")),
	                    dd_string_cstr("nor to the folder it is in already"));
	rt_test_expect_true(run, rt_tree_may_drop(dd_string_cstr("docs/a.md"), false, dd_string_cstr("")),
	                    dd_string_cstr("a file moves to the top"));
	rt_test_expect_true(run, !rt_tree_may_drop(dd_string_cstr("a.txt"), false, dd_string_cstr("")),
	                    dd_string_cstr("a file at the top stays where it is"));
	rt_test_expect_true(run, !rt_tree_may_drop(dd_string_cstr(""), true, dd_string_cstr("docs")),
	                    dd_string_cstr("the root never moves"));
	rt_test_expect_true(run, rt_tree_may_drop(dd_string_cstr("docs"), true, dd_string_cstr("x")),
	                    dd_string_cstr("a folder moves into another"));
}

static void should_list_the_top_level_and_hide_the_entries_of_a_shut_folder_case(dd_test* t)
{
	rt_test_case(t, should_list_the_top_level_and_hide_the_entries_of_a_shut_folder);
}
static void should_show_the_entries_of_an_open_folder_at_their_depth_case(dd_test* t)
{
	rt_test_case(t, should_show_the_entries_of_an_open_folder_at_their_depth);
}
static void should_show_only_what_a_category_filter_matches_and_the_folders_holding_it_case(dd_test* t)
{
	rt_test_case(t, should_show_only_what_a_category_filter_matches_and_the_folders_holding_it);
}
static void should_show_only_the_files_modified_on_the_filtered_day_case(dd_test* t)
{
	rt_test_case(t, should_show_only_the_files_modified_on_the_filtered_day);
}
static void should_move_the_cursor_on_select_without_opening_folders_case(dd_test* t)
{
	rt_test_case(t, should_move_the_cursor_on_select_without_opening_folders);
}
static void should_collapse_every_open_folder_case(dd_test* t)
{
	rt_test_case(t, should_collapse_every_open_folder);
}
static void should_key_each_row_by_its_path_case(dd_test* t)
{
	rt_test_case(t, should_key_each_row_by_its_path);
}
static void should_mark_project_folders_without_duplicating_the_hierarchy_case(dd_test* t)
{
	rt_test_case(t, should_mark_project_folders_without_duplicating_the_hierarchy);
}
static void should_accept_the_names_a_file_may_take_case(dd_test* t)
{
	rt_test_case(t, should_accept_the_names_a_file_may_take);
}
static void should_refuse_the_names_a_file_may_not_take_case(dd_test* t)
{
	rt_test_case(t, should_refuse_the_names_a_file_may_not_take);
}
static void should_drop_items_only_where_they_may_go_case(dd_test* t)
{
	rt_test_case(t, should_drop_items_only_where_they_may_go);
}

static const dd_test_case cases[] = {
	{"should_list_the_top_level_and_hide_the_entries_of_a_shut_folder",
     should_list_the_top_level_and_hide_the_entries_of_a_shut_folder_case},
	{"should_show_the_entries_of_an_open_folder_at_their_depth",
     should_show_the_entries_of_an_open_folder_at_their_depth_case},
	{"should_show_only_what_a_category_filter_matches_and_the_folders_holding_it",
     should_show_only_what_a_category_filter_matches_and_the_folders_holding_it_case},
	{"should_show_only_the_files_modified_on_the_filtered_day",
     should_show_only_the_files_modified_on_the_filtered_day_case},
	{"should_move_the_cursor_on_select_without_opening_folders",
     should_move_the_cursor_on_select_without_opening_folders_case},
	{"should_collapse_every_open_folder", should_collapse_every_open_folder_case},
	{"should_key_each_row_by_its_path", should_key_each_row_by_its_path_case},
	{"should_mark_project_folders_without_duplicating_the_hierarchy",
     should_mark_project_folders_without_duplicating_the_hierarchy_case},
	{"should_accept_the_names_a_file_may_take", should_accept_the_names_a_file_may_take_case},
	{"should_refuse_the_names_a_file_may_not_take", should_refuse_the_names_a_file_may_not_take_case},
	{"should_drop_items_only_where_they_may_go", should_drop_items_only_where_they_may_go_case},
};

const dd_test_suite rt_tree_suite = {"tree", cases, sizeof cases / sizeof cases[0]};
