// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The command table's tests: each binding is one command's, every row has a name of its own, and an id outside the table
// is not the table's.

#include "rt_cmd.h"

#include "rt_app.h"
#include "rt_test_support.h"

static bool binds(const ui_command* rows, uint32_t index, uint32_t key)
{
	for (size_t k = 0; k < UI_COMMAND_KEYS; ++k)
	{
		if (rows[index].keys[k] == key) return true;
	}
	return false;
}

static void should_keep_every_binding_unique(rt_test_run* run)
{
	size_t count = 0;
	const ui_command* rows = rt_cmd_table(&count);
	if (!rt_test_expect_equal_size(run, RT_CMD_COUNT, count, dd_string_cstr("the rows of the table")))
	{
		return;
	}
	bool unique = true;
	bool alone = true;
	for (size_t i = 0; i < count; ++i)
	{
		for (size_t k = 0; k < UI_COMMAND_KEYS && rows[i].keys[k] != 0; ++k)
		{
			for (size_t j = 0; j < count; ++j)
			{
				for (size_t m = 0; m < UI_COMMAND_KEYS && rows[j].keys[m] != 0; ++m)
				{
					if ((i != j || k != m) && rows[i].keys[k] == rows[j].keys[m] && rows[i].chord == rows[j].chord)
					{
						unique = false;
					}
				}
			}
		}
		if (rows[i].chord == 0) continue;
		for (size_t j = 0; j < count; ++j)
		{
			if (rows[j].chord == 0 && binds(rows, (uint32_t)j, rows[i].chord)) alone = false;
		}
	}
	rt_test_expect_true(run, unique, dd_string_cstr("each binding names one command"));
	rt_test_expect_true(run, alone, dd_string_cstr("a chord's first key starts that chord and nothing else"));

	static const struct
	{
		uint32_t index;
		uint32_t key;
	} named[] = {
		{RT_CMD_REVIEW_NEXT_FINDING, UI_KEY_F1 + 7},
		{RT_CMD_REVIEW_PREVIOUS_FINDING, UI_MOD_SHIFT | ((uint32_t)UI_KEY_F1 + 7u)},
		{RT_CMD_REVIEW_ADD_NOTE, UI_MOD_CTRL | UI_MOD_SHIFT | 'N'},
		{RT_CMD_VIEW_NEXT_RESULT, UI_KEY_F1 + 2},
		{RT_CMD_VIEW_TOGGLE_CHANGES, UI_MOD_CTRL | UI_MOD_SHIFT | 'G'},
		{RT_CMD_VIEW_REFRESH_FOLDER, UI_MOD_CTRL | UI_MOD_SHIFT | 'R'},
		{RT_CMD_EDIT_FORMAT_DOCUMENT, UI_MOD_ALT | UI_MOD_SHIFT | 'F'},
		{RT_CMD_NAV_QUICK_OPEN, UI_MOD_CTRL | 'P'},
		{RT_CMD_NAV_COMMAND_PALETTE, UI_MOD_CTRL | UI_MOD_SHIFT | 'P'},
		{RT_CMD_NAV_GO_TO_LINE, UI_MOD_CTRL | 'G'},
		{RT_CMD_NAV_GO_TO_SYMBOL, UI_MOD_CTRL | UI_MOD_SHIFT | 'O'},
		{RT_CMD_NAV_GO_TO_WORKSPACE_SYMBOL, UI_MOD_CTRL | 'T'},
		{RT_CMD_EDIT_SPELL_CHECK, UI_MOD_SHIFT | ((uint32_t)UI_KEY_F1 + 6u)},
	};
	bool bound = true;
	for (size_t i = 0; i < sizeof named / sizeof named[0]; ++i)
	{
		if (!binds(rows, named[i].index, named[i].key)) bound = false;
	}
	rt_test_expect_true(run, bound, dd_string_cstr("the keys the tests name are bound to their commands"));

	const uint32_t bare[] = {RT_CMD_HELP_RUN_TESTS, RT_CMD_PROJECT_RUN, RT_CMD_PROJECT_BUILD, RT_CMD_PROJECT_TEST,
	                         RT_CMD_PROJECT_CONSOLE};
	bool keyless = true;
	for (size_t i = 0; i < sizeof bare / sizeof bare[0]; ++i)
	{
		if (rows[bare[i]].keys[0] != 0) keyless = false;
	}
	rt_test_expect_true(run, keyless, dd_string_cstr("Run Tests and a project's commands have no key"));
}

static void should_name_every_row_uniquely(rt_test_run* run)
{
	bool unique = true;
	for (uint32_t i = 0; i < RT_CMD_COUNT; ++i)
	{
		const dd_string name = rt_cmd_name(i);
		if (name.len == 0) unique = false;
		for (uint32_t j = i + 1; j < RT_CMD_COUNT; ++j)
		{
			if (dd_string_eq(name, rt_cmd_name(j))) unique = false;
		}
	}
	rt_test_expect_true(run, unique, dd_string_cstr("every row has its own name"));
	rt_test_expect_true(run, dd_string_eq(rt_cmd_name(RT_CMD_FILE_OPEN_RECENT), dd_string_cstr("file_open_recent")),
	                    dd_string_cstr("the last row is file_open_recent"));
}

static void should_leave_an_id_outside_the_table_alone(rt_test_run* run)
{
	uint32_t index = 0;
	rt_test_expect_true(run, !rt_cmd_index_of(RT_CMD_ID_BASE + RT_CMD_COUNT, &index),
	                    dd_string_cstr("an id past the table is not a command"));
	rt_test_expect_true(run, !rt_cmd_run_id(UI_CMD_MORE), dd_string_cstr("an unowned built-in id is not run"));
}

static void should_keep_every_binding_unique_case(dd_test* t)
{
	rt_test_case(t, should_keep_every_binding_unique);
}

static void should_name_every_row_uniquely_case(dd_test* t)
{
	rt_test_case(t, should_name_every_row_uniquely);
}

static void should_leave_an_id_outside_the_table_alone_case(dd_test* t)
{
	rt_test_case(t, should_leave_an_id_outside_the_table_alone);
}

static const dd_test_case cases[] = {
	{"should_keep_every_binding_unique", should_keep_every_binding_unique_case},
	{"should_name_every_row_uniquely", should_name_every_row_uniquely_case},
	{"should_leave_an_id_outside_the_table_alone", should_leave_an_id_outside_the_table_alone_case},
};

const dd_test_suite rt_cmd_suite = {"cmd", cases, sizeof cases / sizeof cases[0]};
