// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The menus' tests: the palette lists the enabled commands of the menus, each once, under the submenu they are in, and not
// Command Palette itself.

#include "rt_menu.h"

#include "rt_app.h"
#include "rt_cmd.h"
#include "rt_test_support.h"

static void should_list_the_enabled_menu_commands_in_the_palette(rt_test_run* run)
{
	rt_cmd_state* cmd = &rt_state()->cmd;
	const uint8_t saved_undo = cmd->states[RT_CMD_EDIT_UNDO];
	const uint8_t saved_palette = cmd->states[RT_CMD_NAV_COMMAND_PALETTE];
	cmd->states[RT_CMD_EDIT_UNDO] = 0;
	cmd->states[RT_CMD_NAV_COMMAND_PALETTE] = 0;
	rt_menu_palette_row rows[RT_CMD_COUNT];
	const size_t count = rt_menu_palette(rows, RT_CMD_COUNT, rt_test_arena(run));
	bool undo = false;
	bool palette = false;
	for (size_t i = 0; i < count; ++i)
	{
		if (rows[i].command == RT_CMD_EDIT_UNDO)
		{
			undo = true;
			rt_test_expect_equal_string(run, dd_string_cstr("Edit: Undo"), rows[i].text,
			                            dd_string_cstr("the submenu's name before the command"));
		}
		if (rows[i].command == RT_CMD_NAV_COMMAND_PALETTE) palette = true;
	}
	cmd->states[RT_CMD_EDIT_UNDO] = saved_undo;
	cmd->states[RT_CMD_NAV_COMMAND_PALETTE] = saved_palette;
	rt_test_expect_true(run, undo, dd_string_cstr("an enabled menu command is listed"));
	rt_test_expect_true(run, !palette, dd_string_cstr("Command Palette is not listed in itself"));
}

static void should_leave_out_a_disabled_menu_command(rt_test_run* run)
{
	rt_cmd_state* cmd = &rt_state()->cmd;
	const uint8_t saved_redo = cmd->states[RT_CMD_EDIT_REDO];
	cmd->states[RT_CMD_EDIT_REDO] = UI_COMMAND_DISABLED;
	rt_menu_palette_row rows[RT_CMD_COUNT];
	const size_t count = rt_menu_palette(rows, RT_CMD_COUNT, rt_test_arena(run));
	cmd->states[RT_CMD_EDIT_REDO] = saved_redo;
	for (size_t i = 0; i < count; ++i)
	{
		if (rows[i].command == RT_CMD_EDIT_REDO)
		{
			rt_test_expect_true(run, false, dd_string_cstr("a dimmed command is not listed"));
			return;
		}
	}
	rt_test_expect_true(run, true, dd_string_cstr("a dimmed command is not listed"));
}

static void should_list_the_enabled_menu_commands_in_the_palette_case(dd_test* t)
{
	rt_test_case(t, should_list_the_enabled_menu_commands_in_the_palette);
}

static void should_leave_out_a_disabled_menu_command_case(dd_test* t)
{
	rt_test_case(t, should_leave_out_a_disabled_menu_command);
}

static const dd_test_case cases[] = {
	{"should_list_the_enabled_menu_commands_in_the_palette",
	 should_list_the_enabled_menu_commands_in_the_palette_case},
	{"should_leave_out_a_disabled_menu_command", should_leave_out_a_disabled_menu_command_case},
};

const dd_test_suite rt_menu_suite = {"menu", cases, sizeof cases / sizeof cases[0]};
