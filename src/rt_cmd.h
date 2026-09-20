// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.2). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the command table. Its seventy-six commands are the rows of make_commands (rd-app-cmds.md section 1), each with
// its id, menu text, keys, chords, icon, agent tier and handler; its state (disabled, checked) is a byte of the array the
// application's tables hold, written by rt_cmd_refresh, and why a row is dimmed answers UI_Q_WHY. A command's id is
// RT_CMD_ID_BASE + its index, or ui's own UI_CMD_* for the edit commands a focused control runs itself (Cut, Copy, Paste,
// Delete, Select All, Undo, Redo, Find, Rename): the menus, the keys, the bars' buttons and the agent's run_command are all
// the one UI_EV_COMMAND, which every view hands to rt_cmd_run_id through rt_ui_common where no control took it.

#ifndef RT_CMD_H
#define RT_CMD_H

#include "rt_base.h"

#include "rt_icons.h"

#include "libdesktop/ui/command.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The rows of the command table (rd-app-cmds.md section 1: make_commands, app_commands.cpp:250-875), in that order: the
// command at index i is row i of rt_cmd_table. Menus, handlers and the address box name a command by these.
typedef enum rt_cmd_index
{
	RT_CMD_FILE_NEW = 0,
	RT_CMD_FILE_OPEN,
	RT_CMD_FILE_OPEN_FOLDER,
	RT_CMD_FILE_SAVE,
	RT_CMD_FILE_SAVE_AS,
	RT_CMD_FILE_SAVE_ALL,
	RT_CMD_FILE_COMPARE_DISK,
	RT_CMD_FILE_RELOAD,
	RT_CMD_APP_EXIT,
	RT_CMD_APP_MENU,
	RT_CMD_EDIT_UNDO,
	RT_CMD_EDIT_REDO,
	RT_CMD_EDIT_CUT,
	RT_CMD_EDIT_COPY,
	RT_CMD_EDIT_PASTE,
	RT_CMD_EDIT_DELETE,
	RT_CMD_EDIT_SEARCH_FILES,
	RT_CMD_EDIT_FIND,
	RT_CMD_EDIT_SELECT_ALL,
	RT_CMD_EDIT_FORMAT_DOCUMENT,
	RT_CMD_EDIT_REFORMAT,
	RT_CMD_EDIT_SORT_REMOVE_DUPLICATES,
	RT_CMD_EDIT_CALC_SELECTION,
	RT_CMD_EDIT_SPELL_CHECK,
	RT_CMD_VIEW_WORD_WRAP,
	RT_CMD_VIEW_NAVIGATE_MODE,
	RT_CMD_VIEW_REFRESH_FOLDER,
	RT_CMD_VIEW_NEXT_RESULT,
	RT_CMD_VIEW_PREV_RESULT,
	RT_CMD_VIEW_TOGGLE_CHANGES,
	RT_CMD_VIEW_EXPLORE,
	RT_CMD_VIEW_SIDEBAR_OVERVIEW,
	RT_CMD_VIEW_ZOOM_OUT,
	RT_CMD_VIEW_ZOOM_IN,
	RT_CMD_VIEW_ZOOM_RESET,
	RT_CMD_VIEW_FULL_SCREEN,
	RT_CMD_HELP_CHECK_UPDATES,
	RT_CMD_HELP_NEW_VERSION,
	RT_CMD_HELP_SEND_CRASH_REPORTS,
	RT_CMD_HELP_RUN_TESTS,
	RT_CMD_APP_ABOUT,
	RT_CMD_REVIEW_CHECKPOINT,
	RT_CMD_REVIEW_CLEAR_CHECKPOINT,
	RT_CMD_REVIEW_NEXT_FINDING,
	RT_CMD_REVIEW_PREVIOUS_FINDING,
	RT_CMD_REVIEW_MARK_REVIEWED,
	RT_CMD_REVIEW_ADD_NOTE,
	RT_CMD_REVIEW_COPY_PROMPT,
	RT_CMD_REVIEW_CHECK_DEPENDENCIES_ONLINE,
	RT_CMD_PROJECT_RUN,
	RT_CMD_PROJECT_BUILD,
	RT_CMD_PROJECT_TEST,
	RT_CMD_PROJECT_CONSOLE,
	RT_CMD_NAV_GO_TO_DEFINITION,
	RT_CMD_NAV_FIND_REFERENCES,
	RT_CMD_NAV_SWITCH_HEADER_SOURCE,
	RT_CMD_NAV_GO_TO_TEST,
	RT_CMD_NAV_BACK,
	RT_CMD_NAV_FORWARD,
	RT_CMD_GIT_SHOW_CHANGES,
	RT_CMD_GIT_NEXT_CHANGE,
	RT_CMD_GIT_PREVIOUS_CHANGE,
	RT_CMD_GIT_NEXT_CHANGED_FILE,
	RT_CMD_GIT_PREVIOUS_CHANGED_FILE,
	RT_CMD_GIT_REFRESH,
	RT_CMD_FILE_RENAME,
	RT_CMD_FILE_NEW_FOLDER,
	RT_CMD_FILE_REVEAL,
	RT_CMD_FILE_COPY_PATH,
	RT_CMD_FILE_COPY_RELATIVE_PATH,
	RT_CMD_NAV_QUICK_OPEN,
	RT_CMD_NAV_COMMAND_PALETTE,
	RT_CMD_NAV_GO_TO_LINE,
	RT_CMD_NAV_GO_TO_SYMBOL,
	RT_CMD_NAV_GO_TO_WORKSPACE_SYMBOL,
	RT_CMD_FILE_OPEN_RECENT,
} rt_cmd_index;

enum
{
	RT_CMD_COUNT = 76,
	// The id of the command at index i is RT_CMD_ID_BASE + i, unless it is one of ui's own (rt_cmd_id).
	RT_CMD_ID_BASE = 1,
};

// The command state the state holds (rt_app.cmd): the byte of each row the tables give ui (UI_COMMAND_DISABLED,
// UI_COMMAND_CHECKED), by index, as rt_cmd_refresh last wrote it.
typedef struct rt_cmd_state
{
	uint8_t states[RT_CMD_COUNT];
} rt_cmd_state;

// The table, in make_commands order, and its length. Static data: it outlives the window.
const ui_command* rt_cmd_table(size_t* count);

// The command's id, as command_name gives it (for example "file_open_folder"), or empty when index is out of range.
dd_string rt_cmd_name(uint32_t index);

// The icon the command's button and menu row show.
rt_icon rt_cmd_icon(uint32_t index);

// The id the command at index runs by (UI_EV_COMMAND's id), or 0 when index is out of range.
uint32_t rt_cmd_id(uint32_t index);

// The index of the command with id, through *index. False for an id that is none of the table's.
bool rt_cmd_index_of(uint32_t id, uint32_t* index);

// Whether the command at index is enabled, and checked, as the last rt_cmd_refresh wrote it.
bool rt_cmd_enabled(uint32_t index);
bool rt_cmd_checked(uint32_t index);

// The state array the tables give ui (ui_app_def.command_states): RT_CMD_COUNT bytes, in the table's order.
uint8_t* rt_cmd_states(void);

// Works every row's state out from the application's state and writes it to the array. True when a byte changed: the
// caller then announces it with ui_commands_changed.
bool rt_cmd_refresh(void);

// The sentence a dimmed command shows as the pointer rests on it. False, with reason empty, when it is not dimmed.
bool rt_cmd_disabled_reason(uint32_t index, dd_string* reason);

// Runs the command at index, as a key, a menu row or an agent's run_command would. False when index is out of range.
bool rt_cmd_run(uint32_t index);

// Runs the command whose id is id (UI_EV_COMMAND), as rt_cmd_run. False when id is none of the table's.
bool rt_cmd_run_id(uint32_t id);

// Why the agent needs the tier the command's row names, or empty for a command any session may run.
dd_string rt_cmd_tier_reason(uint32_t index);

#endif
