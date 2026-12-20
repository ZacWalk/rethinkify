// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The command table of rd-app-cmds.md section 1 and its handlers: the seventy-six rows of make_commands, each with
// its id, menu text, keys, chord, check flag, icon and agent tier; the state byte rt_cmd_refresh works out for each row; the
// reason a row is dimmed, which answers UI_Q_WHY; and the handler each row runs, which calls the module that owns the work.

#include "rt_cmd.h"

#include "rt_address.h"
#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_code.h"
#include "rt_menu.h"
#include "rt_path.h"
#include "rt_projview.h"
#include "rt_queue.h"
#include "rt_refs.h"
#include "rt_searchview.h"

#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/ui/agent.h"

#include <stdio.h>

// The browser's Back and Forward keys, by their virtual-key codes, which the keys of the table are.
enum
{
	RT_CMD_KEY_BROWSER_BACK = 0xA6,
	RT_CMD_KEY_BROWSER_FORWARD = 0xA7,
};

// The rows, in make_commands order. A row names itself (name, the id), its menu text with the & before the letter that opens
// it, its keys (a second one is an alternative), its chord (the key pressed first, of a two-key chord), its check flag where
// a row has a check predicate, its icon and the tier the agent needs to run it. A row's state is rt_cmd_refresh's to write.
// Two rows differ by platform, and rt_cmd_rows_ready sets them once: App Menu's Alt+F, where Alt opens the menu bar (every
// platform but macOS, app_commands.cpp:319), and Reveal's text (platform_common.cpp reveal_in_file_browser_label).
static ui_command rt_cmd_rows[RT_CMD_COUNT] =
	{
		[RT_CMD_FILE_NEW] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_NEW,
				.name = DD_STR("file_new"),
				.text = DD_STR("&New File"),
				.keys = {UI_MOD_CTRL | 'N'},
				.icon = RT_ICON_NEW_FILE,
			},
		[RT_CMD_FILE_OPEN] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_OPEN,
				.name = DD_STR("file_open"),
				.text = DD_STR("&Open File..."),
				.keys = {UI_MOD_CTRL | 'O'},
				.icon = RT_ICON_OPEN_FILE,
			},
		[RT_CMD_FILE_OPEN_FOLDER] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_OPEN_FOLDER,
				.name = DD_STR("file_open_folder"),
				.text = DD_STR("Open &Folder..."),
				.keys = {UI_MOD_CTRL | 'O'},
				.chord = UI_MOD_CTRL | 'K',
				.icon = RT_ICON_OPEN_FOLDER,
			},
		[RT_CMD_FILE_SAVE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_SAVE,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("file_save"),
				.text = DD_STR("&Save"),
				.keys = {UI_MOD_CTRL | 'S'},
				.icon = RT_ICON_SAVE,
			},
		[RT_CMD_FILE_SAVE_AS] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_SAVE_AS,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("file_save_as"),
				.text = DD_STR("Save &As..."),
				.icon = RT_ICON_SAVE_AS,
			},
		[RT_CMD_FILE_SAVE_ALL] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_SAVE_ALL,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("file_save_all"),
				.text = DD_STR("Save A&ll"),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'S'},
				.icon = RT_ICON_SAVE_ALL,
			},
		[RT_CMD_FILE_COMPARE_DISK] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_COMPARE_DISK,
				.name = DD_STR("file_compare_disk"),
				.text = DD_STR("Compare with &Disk"),
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_CHANGES,
			},
		[RT_CMD_FILE_RELOAD] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_RELOAD,
				.name = DD_STR("file_reload"),
				.text = DD_STR("Re&load from Disk"),
				.icon = RT_ICON_REFRESH,
			},
		[RT_CMD_APP_EXIT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_APP_EXIT,
				.tier = UI_AGENT_TIER_REFUSED,
				.role = UI_COMMAND_ROLE_QUIT,
				.name = DD_STR("app_exit"),
				.text = DD_STR("E&xit"),
				.icon = RT_ICON_EXIT,
			},
		[RT_CMD_APP_MENU] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_APP_MENU,
				.name = DD_STR("app_menu"),
				.text = DD_STR("Settings and More"),
				.icon = RT_ICON_MORE,
			},
		[RT_CMD_EDIT_UNDO] =
			{
				.id = UI_CMD_UNDO,
				.name = DD_STR("edit_undo"),
				.text = DD_STR("&Undo"),
				.keys = {UI_MOD_CTRL | 'Z', UI_MOD_ALT | UI_KEY_BACKSPACE},
				.icon = RT_ICON_UNDO,
			},
		[RT_CMD_EDIT_REDO] =
			{
				.id = UI_CMD_REDO,
				.name = DD_STR("edit_redo"),
				.text = DD_STR("&Redo"),
				.keys = {UI_MOD_CTRL | 'Y'},
				.icon = RT_ICON_REDO,
			},
		[RT_CMD_EDIT_CUT] =
			{
				.id = UI_CMD_CUT,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("edit_cut"),
				.text = DD_STR("Cu&t"),
				.keys = {UI_MOD_CTRL | 'X', UI_MOD_SHIFT | (int)UI_KEY_DELETE},
				.icon = RT_ICON_CUT,
			},
		[RT_CMD_EDIT_COPY] =
			{
				.id = UI_CMD_COPY,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("edit_copy"),
				.text = DD_STR("&Copy"),
				.keys = {UI_MOD_CTRL | 'C', UI_MOD_CTRL | UI_KEY_INSERT},
				.icon = RT_ICON_COPY,
			},
		[RT_CMD_EDIT_PASTE] =
			{
				.id = UI_CMD_PASTE,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("edit_paste"),
				.text = DD_STR("&Paste"),
				.keys = {UI_MOD_CTRL | 'V', UI_MOD_SHIFT | (int)UI_KEY_INSERT},
				.icon = RT_ICON_PASTE,
			},
		[RT_CMD_EDIT_DELETE] =
			{
				.id = UI_CMD_DELETE,
				.name = DD_STR("edit_delete"),
				.text = DD_STR("&Delete"),
				.keys = {UI_KEY_DELETE},
				.icon = RT_ICON_ERASE,
			},
		[RT_CMD_EDIT_SEARCH_FILES] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_EDIT_SEARCH_FILES,
				.name = DD_STR("edit_search_files"),
				.text = DD_STR("Find &in Files"),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'F'},
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_SEARCH,
			},
		[RT_CMD_EDIT_FIND] =
			{
				.id = UI_CMD_FIND,
				.name = DD_STR("edit_find"),
				.text = DD_STR("&Find..."),
				.keys = {UI_MOD_CTRL | 'F'},
				.icon = RT_ICON_FIND,
			},
		[RT_CMD_EDIT_SELECT_ALL] =
			{
				.id = UI_CMD_SELECT_ALL,
				.name = DD_STR("edit_select_all"),
				.text = DD_STR("Select &All"),
				.keys = {UI_MOD_CTRL | 'A'},
				.icon = RT_ICON_SELECT_ALL,
			},
		[RT_CMD_EDIT_FORMAT_DOCUMENT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_EDIT_FORMAT_DOCUMENT,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("edit_format_document"),
				.text = DD_STR("For&mat Document"),
				.keys = {UI_MOD_ALT | UI_MOD_SHIFT | 'F'},
				.icon = RT_ICON_FORMAT_CODE,
			},
		[RT_CMD_EDIT_REFORMAT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_EDIT_REFORMAT,
				.name = DD_STR("edit_reformat"),
				.text = DD_STR("&Reformat JSON"),
				.keys = {UI_MOD_CTRL | 'R'},
				.icon = RT_ICON_REFORMAT,
			},
		[RT_CMD_EDIT_SORT_REMOVE_DUPLICATES] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_EDIT_SORT_REMOVE_DUPLICATES,
				.name = DD_STR("edit_sort_remove_duplicates"),
				.text = DD_STR("Sort && Remove Duplicates"),
				.icon = RT_ICON_SORT,
			},
		[RT_CMD_EDIT_CALC_SELECTION] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_EDIT_CALC_SELECTION,
				.name = DD_STR("edit_calc_selection"),
				.text = DD_STR("&Calculate Selection"),
				.keys = {UI_MOD_CTRL | 'E'},
				.icon = RT_ICON_CALCULATE,
			},
		[RT_CMD_EDIT_SPELL_CHECK] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_EDIT_SPELL_CHECK,
				.name = DD_STR("edit_spell_check"),
				.text = DD_STR("&Spell Check"),
				.keys = {UI_MOD_SHIFT | ((int)UI_KEY_F1 + 6)},
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_SPELLING,
			},
		[RT_CMD_VIEW_WORD_WRAP] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_WORD_WRAP,
				.name = DD_STR("view_word_wrap"),
				.text = DD_STR("&Word Wrap"),
				.keys = {UI_MOD_ALT | 'Z'},
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_WORD_WRAP,
			},
		[RT_CMD_VIEW_NAVIGATE_MODE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_NAVIGATE_MODE,
				.name = DD_STR("view_navigate_mode"),
				.text = DD_STR("&Navigate Mode"),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'E'},
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_NAVIGATE,
			},
		[RT_CMD_VIEW_REFRESH_FOLDER] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_REFRESH_FOLDER,
				.name = DD_STR("view_refresh_folder"),
				.text = DD_STR("&Refresh"),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'R'},
				.icon = RT_ICON_REFRESH,
			},
		[RT_CMD_VIEW_NEXT_RESULT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_NEXT_RESULT,
				.name = DD_STR("view_next_result"),
				.text = DD_STR("Find &Next"),
				.keys = {UI_KEY_F1 + 2},
				.icon = RT_ICON_NEXT,
			},
		[RT_CMD_VIEW_PREV_RESULT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_PREV_RESULT,
				.name = DD_STR("view_prev_result"),
				.text = DD_STR("Find Pre&vious"),
				.keys = {UI_MOD_SHIFT | ((int)UI_KEY_F1 + 2)},
				.icon = RT_ICON_PREVIOUS,
			},
		[RT_CMD_VIEW_TOGGLE_CHANGES] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_TOGGLE_CHANGES,
				.name = DD_STR("view_toggle_changes"),
				.text = DD_STR("&Review"),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'G'},
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_FLAG,
			},
		[RT_CMD_VIEW_EXPLORE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_EXPLORE,
				.name = DD_STR("view_explore"),
				.text = DD_STR("&Explore"),
				.keys = {UI_KEY_F1 + 3},
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_HISTORY,
			},
		[RT_CMD_VIEW_SIDEBAR_OVERVIEW] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_SIDEBAR_OVERVIEW,
				.name = DD_STR("view_sidebar_overview"),
				.text = DD_STR("Sidebar &Overview"),
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_REFORMAT,
			},
		[RT_CMD_VIEW_ZOOM_OUT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_ZOOM_OUT,
				.name = DD_STR("view_zoom_out"),
				.text = DD_STR("Zoom Out"),
				.icon = RT_ICON_ZOOM_OUT,
			},
		[RT_CMD_VIEW_ZOOM_IN] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_ZOOM_IN,
				.name = DD_STR("view_zoom_in"),
				.text = DD_STR("Zoom In"),
				.icon = RT_ICON_ZOOM_IN,
			},
		[RT_CMD_VIEW_ZOOM_RESET] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_ZOOM_RESET,
				.name = DD_STR("view_zoom_reset"),
				.text = DD_STR("Reset Zoom"),
			},
		[RT_CMD_VIEW_FULL_SCREEN] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_VIEW_FULL_SCREEN,
				.name = DD_STR("view_full_screen"),
				.text = DD_STR("Full Screen"),
				.keys = {UI_KEY_F1 + 10},
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_FULL_SCREEN,
			},
		[RT_CMD_HELP_CHECK_UPDATES] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_HELP_CHECK_UPDATES,
				.tier = UI_AGENT_TIER_NETWORK,
				.name = DD_STR("help_check_updates"),
				.text = DD_STR("Check for &Updates"),
				.icon = RT_ICON_LIGHTBULB,
			},
		[RT_CMD_HELP_NEW_VERSION] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_HELP_NEW_VERSION,
				.tier = UI_AGENT_TIER_LAUNCH,
				.name = DD_STR("help_new_version"),
				.text = DD_STR("Open Update Downloads"),
				.icon = RT_ICON_LIGHTBULB,
			},
		[RT_CMD_HELP_SEND_CRASH_REPORTS] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_HELP_SEND_CRASH_REPORTS,
				.tier = UI_AGENT_TIER_NETWORK,
				.name = DD_STR("help_send_crash_reports"),
				.text = DD_STR("Send &Crash Reports"),
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_DEBUG,
			},
		[RT_CMD_HELP_RUN_TESTS] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_HELP_RUN_TESTS,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("help_run_tests"),
				.text = DD_STR("Run &Tests"),
				.icon = RT_ICON_TEST,
			},
		[RT_CMD_APP_ABOUT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_APP_ABOUT,
				.role = UI_COMMAND_ROLE_ABOUT,
				.name = DD_STR("app_about"),
				.text = DD_STR("&About Rethinkify"),
				.keys = {UI_KEY_F1},
				.icon = RT_ICON_ABOUT,
			},
		[RT_CMD_REVIEW_CHECKPOINT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_CHECKPOINT,
				.name = DD_STR("review_checkpoint"),
				.text = DD_STR("Set &Checkpoint"),
				.icon = RT_ICON_CHECKPOINT,
			},
		[RT_CMD_REVIEW_CLEAR_CHECKPOINT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_CLEAR_CHECKPOINT,
				.name = DD_STR("review_clear_checkpoint"),
				.text = DD_STR("C&lear Checkpoint"),
				.icon = RT_ICON_ERASE,
			},
		[RT_CMD_REVIEW_NEXT_FINDING] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_NEXT_FINDING,
				.name = DD_STR("review_next_finding"),
				.text = DD_STR("Next &Finding"),
				.keys = {UI_KEY_F1 + 7},
				.icon = RT_ICON_NEXT,
			},
		[RT_CMD_REVIEW_PREVIOUS_FINDING] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_PREVIOUS_FINDING,
				.name = DD_STR("review_previous_finding"),
				.text = DD_STR("Previous F&inding"),
				.keys = {UI_MOD_SHIFT | ((int)UI_KEY_F1 + 7)},
				.icon = RT_ICON_PREVIOUS,
			},
		[RT_CMD_REVIEW_MARK_REVIEWED] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_MARK_REVIEWED,
				.name = DD_STR("review_mark_reviewed"),
				.text = DD_STR("&Mark Reviewed and Next"),
				.icon = RT_ICON_REVIEWED,
			},
		[RT_CMD_REVIEW_ADD_NOTE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_ADD_NOTE,
				.name = DD_STR("review_add_note"),
				.text = DD_STR("Add &Note..."),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'N'},
				.icon = RT_ICON_NOTE,
			},
		[RT_CMD_REVIEW_COPY_PROMPT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_COPY_PROMPT,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("review_copy_prompt"),
				.text = DD_STR("Copy as &Prompt"),
				.icon = RT_ICON_PROMPT,
			},
		[RT_CMD_REVIEW_CHECK_DEPENDENCIES_ONLINE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_REVIEW_CHECK_DEPENDENCIES_ONLINE,
				.tier = UI_AGENT_TIER_NETWORK,
				.name = DD_STR("review_check_dependencies_online"),
				.text = DD_STR("Check New Dependencies &Online"),
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_DEPENDENCY,
			},
		[RT_CMD_PROJECT_RUN] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_PROJECT_RUN,
				.tier = UI_AGENT_TIER_LAUNCH,
				.name = DD_STR("project_run"),
				.text = DD_STR("&Run Project"),
				.icon = RT_ICON_RUN,
			},
		[RT_CMD_PROJECT_BUILD] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_PROJECT_BUILD,
				.tier = UI_AGENT_TIER_LAUNCH,
				.name = DD_STR("project_build"),
				.text = DD_STR("&Build Project"),
				.icon = RT_ICON_BUILD,
			},
		[RT_CMD_PROJECT_TEST] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_PROJECT_TEST,
				.tier = UI_AGENT_TIER_LAUNCH,
				.name = DD_STR("project_test"),
				.text = DD_STR("&Test Project"),
				.icon = RT_ICON_TEST,
			},
		[RT_CMD_PROJECT_CONSOLE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_PROJECT_CONSOLE,
				.tier = UI_AGENT_TIER_LAUNCH,
				.name = DD_STR("project_console"),
				.text = DD_STR("Open &Console"),
				.icon = RT_ICON_CONSOLE,
			},
		[RT_CMD_NAV_GO_TO_DEFINITION] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_GO_TO_DEFINITION,
				.name = DD_STR("nav_go_to_definition"),
				.text = DD_STR("Go to &Definition"),
				.keys = {UI_KEY_F1 + 11},
				.icon = RT_ICON_CODE,
			},
		[RT_CMD_NAV_FIND_REFERENCES] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_FIND_REFERENCES,
				.name = DD_STR("nav_find_references"),
				.text = DD_STR("Find &References"),
				.keys = {UI_MOD_SHIFT | ((int)UI_KEY_F1 + 11)},
				.icon = RT_ICON_TEXT_SEARCH,
			},
		[RT_CMD_NAV_SWITCH_HEADER_SOURCE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_SWITCH_HEADER_SOURCE,
				.name = DD_STR("nav_switch_header_source"),
				.text = DD_STR("Switch &Header/Source"),
				.keys = {UI_MOD_CTRL | (UI_KEY_F1 + 11)},
				.icon = RT_ICON_SWITCH_FILE,
			},
		[RT_CMD_NAV_GO_TO_TEST] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_GO_TO_TEST,
				.name = DD_STR("nav_go_to_test"),
				.text = DD_STR("Go to &Test"),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | (UI_KEY_F1 + 11)},
				.icon = RT_ICON_TEST,
			},
		[RT_CMD_NAV_BACK] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_BACK,
				.name = DD_STR("nav_back"),
				.text = DD_STR("&Back"),
				.keys = {UI_MOD_ALT | UI_KEY_LEFT, RT_CMD_KEY_BROWSER_BACK},
				.icon = RT_ICON_BACK,
			},
		[RT_CMD_NAV_FORWARD] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_FORWARD,
				.name = DD_STR("nav_forward"),
				.text = DD_STR("&Forward"),
				.keys = {UI_MOD_ALT | UI_KEY_RIGHT, RT_CMD_KEY_BROWSER_FORWARD},
				.icon = RT_ICON_FORWARD,
			},
		[RT_CMD_GIT_SHOW_CHANGES] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_GIT_SHOW_CHANGES,
				.name = DD_STR("git_show_changes"),
				.text = DD_STR("Show &Changes"),
				.keys = {UI_MOD_CTRL | 'D'},
				.chord = UI_MOD_CTRL | 'K',
				.flags = UI_COMMAND_CHECKABLE,
				.icon = RT_ICON_CHANGES,
			},
		[RT_CMD_GIT_NEXT_CHANGE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_GIT_NEXT_CHANGE,
				.name = DD_STR("git_next_change"),
				.text = DD_STR("&Next Change"),
				.keys = {UI_MOD_ALT | (UI_KEY_F1 + 4)},
				.icon = RT_ICON_NEXT,
			},
		[RT_CMD_GIT_PREVIOUS_CHANGE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_GIT_PREVIOUS_CHANGE,
				.name = DD_STR("git_previous_change"),
				.text = DD_STR("&Previous Change"),
				.keys = {UI_MOD_ALT | UI_MOD_SHIFT | (UI_KEY_F1 + 4)},
				.icon = RT_ICON_PREVIOUS,
			},
		[RT_CMD_GIT_NEXT_CHANGED_FILE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_GIT_NEXT_CHANGED_FILE,
				.name = DD_STR("git_next_changed_file"),
				.text = DD_STR("Next Changed &File"),
				.keys = {UI_MOD_ALT | (UI_KEY_F1 + 5)},
				.icon = RT_ICON_NEXT,
			},
		[RT_CMD_GIT_PREVIOUS_CHANGED_FILE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_GIT_PREVIOUS_CHANGED_FILE,
				.name = DD_STR("git_previous_changed_file"),
				.text = DD_STR("Previous Chan&ged File"),
				.keys = {UI_MOD_ALT | UI_MOD_SHIFT | (UI_KEY_F1 + 5)},
				.icon = RT_ICON_PREVIOUS,
			},
		[RT_CMD_GIT_REFRESH] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_GIT_REFRESH,
				.name = DD_STR("git_refresh"),
				.text = DD_STR("Refresh &Git Status"),
				.icon = RT_ICON_BRANCH,
			},
		[RT_CMD_FILE_RENAME] =
			{
				.id = UI_CMD_RENAME,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("file_rename"),
				.text = DD_STR("Re&name..."),
				.keys = {UI_KEY_F1 + 1},
				.icon = RT_ICON_RENAME,
			},
		[RT_CMD_FILE_NEW_FOLDER] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_NEW_FOLDER,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("file_new_folder"),
				.text = DD_STR("New F&older"),
				.icon = RT_ICON_NEW_FOLDER,
			},
		[RT_CMD_FILE_REVEAL] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_REVEAL,
				.tier = UI_AGENT_TIER_LAUNCH,
				.name = DD_STR("file_reveal"),
				.text = DD_STR("Open Containing &Folder"),
				.keys = {UI_MOD_ALT | UI_MOD_SHIFT | 'R'},
				.icon = RT_ICON_REVEAL,
			},
		[RT_CMD_FILE_COPY_PATH] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_COPY_PATH,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("file_copy_path"),
				.text = DD_STR("Copy &Path"),
				.keys = {UI_MOD_ALT | UI_MOD_SHIFT | 'C'},
				.icon = RT_ICON_COPY_PATH,
			},
		[RT_CMD_FILE_COPY_RELATIVE_PATH] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_COPY_RELATIVE_PATH,
				.tier = UI_AGENT_TIER_WRITE,
				.name = DD_STR("file_copy_relative_path"),
				.text = DD_STR("Copy Relati&ve Path"),
				.keys = {UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_SHIFT | 'C'},
				.icon = RT_ICON_COPY_PATH,
			},
		[RT_CMD_NAV_QUICK_OPEN] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_QUICK_OPEN,
				.name = DD_STR("nav_quick_open"),
				.text = DD_STR("Go to &File..."),
				.keys = {UI_MOD_CTRL | 'P'},
				.icon = RT_ICON_DOCUMENT,
			},
		[RT_CMD_NAV_COMMAND_PALETTE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_COMMAND_PALETTE,
				.name = DD_STR("nav_command_palette"),
				.text = DD_STR("&Command Palette..."),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'P'},
				.icon = RT_ICON_COMMAND,
			},
		[RT_CMD_NAV_GO_TO_LINE] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_GO_TO_LINE,
				.name = DD_STR("nav_go_to_line"),
				.text = DD_STR("Go to &Line..."),
				.keys = {UI_MOD_CTRL | 'G'},
				.icon = RT_ICON_GO_TO_LINE,
			},
		[RT_CMD_NAV_GO_TO_SYMBOL] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_GO_TO_SYMBOL,
				.name = DD_STR("nav_go_to_symbol"),
				.text = DD_STR("Go to &Symbol in File..."),
				.keys = {UI_MOD_CTRL | UI_MOD_SHIFT | 'O'},
				.icon = RT_ICON_SYMBOL,
			},
		[RT_CMD_NAV_GO_TO_WORKSPACE_SYMBOL] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_NAV_GO_TO_WORKSPACE_SYMBOL,
				.name = DD_STR("nav_go_to_workspace_symbol"),
				.text = DD_STR("Go to Symbol in &Workspace..."),
				.keys = {UI_MOD_CTRL | 'T'},
				.icon = RT_ICON_WORKSPACE_SYMBOL,
			},
		[RT_CMD_FILE_OPEN_RECENT] =
			{
				.id = RT_CMD_ID_BASE + RT_CMD_FILE_OPEN_RECENT,
				.name = DD_STR("file_open_recent"),
				.text = DD_STR("Open &Recent..."),
				.icon = RT_ICON_HISTORY,
			},
};

// The active document, or null (C++ doc()).
static rt_doc* active_doc(void)
{
	return rt_docs_active(&rt_state()->docs);
}

// The active document's path, empty when none is open.
static dd_string active_path(void)
{
	rt_doc* doc = active_doc();
	return doc ? rt_doc_path(doc) : (dd_string){0};
}

// A path that names a saved file or folder (C++ is_save_valid).
static bool saved_path(dd_string path)
{
	return path.len > 0 && rt_path_is_usable(path);
}

// The editor shows the text, not a view of files (C++ is_edit_text).
static bool edit_text_mode(void)
{
	return rt_state()->flow.mode.content == RT_VIEW_EDIT_TEXT;
}

// The keyboard is in the file list or the address box: the text commands leave the editor alone (C++ inline_edit_has_focus).
static bool inline_edit_focus(void)
{
	const rt_view_focus focus = rt_state()->flow.focus;
	return focus == RT_FOCUS_LIST || focus == RT_FOCUS_ADDRESS;
}

// The file or folder the file commands act on (C++ target_item): the browser's selected row while the list has the focus,
// else the active document, when its path is saved.
static bool target_of(dd_string* path, bool* folder)
{
	dd_string selected = {0};
	bool selected_folder = false;
	if (rt_state()->flow.focus == RT_FOCUS_LIST && rt_tree_target(&selected, &selected_folder) && selected.len > 0)
	{
		*path = selected;
		*folder = selected_folder;
		return true;
	}
	*path = active_path();
	*folder = false;
	return saved_path(*path);
}

// C++ can_find_in_document: the active document is shown as text, with no changes in its place.
static bool can_find_in_document(const rt_doc* doc)
{
	return doc && edit_text_mode() && !rt_state()->changes.shown;
}

// C++ can_navigate_cpp: the editor has the keyboard on a C or C++ source that is text.
static bool can_navigate_cpp(const rt_doc* doc)
{
	return doc && rt_state()->flow.focus == RT_FOCUS_TEXT && edit_text_mode() &&
	       rt_doc_encoding(doc) != RT_ENC_BINARY && rt_code_language_of(rt_doc_path(doc)) == RT_LANG_CPP;
}

// C++ can_copy_current_focus: the text view's selection, or the browser's row.
static bool can_copy_focus(void)
{
	dd_string path = {0};
	bool folder = false;
	switch (rt_state()->flow.focus)
	{
	case RT_FOCUS_TEXT: return rt_docview_can_copy();
	case RT_FOCUS_LIST: return rt_tree_target(&path, &folder);
	case RT_FOCUS_ADDRESS:
	case RT_FOCUS_DIFF:
	case RT_FOCUS_EXPLORE: return false;
	}
	return false;
}

// C++ can_delete_current_focus: the text view's selection, or the browser's row that is not the workspace folder.
static bool can_delete_focus(void)
{
	dd_string path = {0};
	bool folder = false;
	switch (rt_state()->flow.focus)
	{
	case RT_FOCUS_TEXT: return rt_docview_can_delete();
	case RT_FOCUS_LIST: return rt_tree_target(&path, &folder) && rt_path_compare(path, rt_flow_root()) != 0;
	case RT_FOCUS_ADDRESS:
	case RT_FOCUS_DIFF:
	case RT_FOCUS_EXPLORE: return false;
	}
	return false;
}

// C++ can_show_changes: the target is a file that a git repository holds.
static bool can_show_changes(void)
{
	dd_string path = {0};
	bool folder = false;
	rt_repo repo = {0};
	return target_of(&path, &folder) && !folder && rt_workspace_repo_of(path, &repo) && repo.git;
}

// True when the workspace holds a repository with git (C++ the repositories' git flags).
static bool any_git_repo(void)
{
	for (size_t i = 0; i < rt_state()->workspace.repo_count; ++i)
	{
		rt_repo repo = {0};
		if (rt_workspace_repo_at(i, &repo) && repo.git) return true;
	}
	return false;
}

// The project the active document is in, or -1 (C++ document_project).
static int32_t document_project(void)
{
	const dd_string path = active_path();
	return path.len > 0 ? rt_projects_of_path(path) : -1;
}

// C++ can_run_project: the document's project has a command for the action.
static bool can_run_project(rt_project_action action)
{
	const int32_t index = document_project();
	rt_project project = {0};
	return index >= 0 && rt_projects_at((size_t)index, &project) && project.commands[action].len > 0;
}

// The enable predicate of each row (app_commands.cpp, the enabled argument of each command_def).
static bool command_enabled(uint32_t index)
{
	rt_doc* doc = active_doc();
	const bool editing = rt_docview_editable();
	const bool changes = rt_state()->changes.shown;
	const bool against_disk = rt_state()->changes.against_disk;
	const bool search = rt_state()->flow.mode.search;
	switch (index)
	{
	case RT_CMD_FILE_SAVE:
	case RT_CMD_FILE_SAVE_AS: return doc && !txt_buffer_is_read_only(rt_doc_buffer(doc));
	case RT_CMD_FILE_COMPARE_DISK:
		return (changes && against_disk) || (doc && rt_doc_disk_time(doc) > 1 && saved_path(rt_doc_path(doc)) &&
		                                     rt_doc_encoding(doc) != RT_ENC_BINARY);
	case RT_CMD_FILE_RELOAD: return doc && rt_doc_disk_time(doc) > 1 && saved_path(rt_doc_path(doc));
	case RT_CMD_EDIT_UNDO: return editing && doc && txt_buffer_can_undo(rt_doc_buffer(doc));
	case RT_CMD_EDIT_REDO: return editing && doc && txt_buffer_can_redo(rt_doc_buffer(doc));
	case RT_CMD_EDIT_CUT: return rt_docview_can_cut();
	case RT_CMD_EDIT_COPY: return can_copy_focus();
	case RT_CMD_EDIT_PASTE: return rt_docview_can_paste();
	case RT_CMD_EDIT_DELETE: return can_delete_focus();
	case RT_CMD_EDIT_FIND: return can_find_in_document(doc);
	case RT_CMD_EDIT_FORMAT_DOCUMENT:
		return editing && doc && rt_code_language_of(rt_doc_path(doc)) == RT_LANG_CPP &&
		       !rt_job_running(&rt_state()->jobs, RT_JOB_FORMAT);
	case RT_CMD_EDIT_REFORMAT:
	case RT_CMD_EDIT_SORT_REMOVE_DUPLICATES: return editing;
	case RT_CMD_EDIT_CALC_SELECTION: return editing && doc && txt_buffer_has_selection(rt_doc_buffer(doc));
	case RT_CMD_EDIT_SPELL_CHECK: return !inline_edit_focus() && edit_text_mode();
	case RT_CMD_VIEW_WORD_WRAP: return edit_text_mode();
	case RT_CMD_VIEW_NAVIGATE_MODE: return !rt_explore_shown();
	case RT_CMD_VIEW_NEXT_RESULT:
	case RT_CMD_VIEW_PREV_RESULT: return search || (rt_find_text().len > 0 && can_find_in_document(doc));
	case RT_CMD_VIEW_ZOOM_OUT: return rt_flow_zoom_can(RT_ZOOM_TEXT, -1);
	case RT_CMD_VIEW_ZOOM_IN: return rt_flow_zoom_can(RT_ZOOM_TEXT, 1);
	case RT_CMD_HELP_CHECK_UPDATES: return !rt_state()->updates.checking || !rt_state()->updates.manual;
	case RT_CMD_HELP_NEW_VERSION: return rt_updates_available_version().len > 0;
	case RT_CMD_HELP_RUN_TESTS: return false;
	case RT_CMD_REVIEW_CHECKPOINT:
	case RT_CMD_GIT_REFRESH: return any_git_repo();
	case RT_CMD_REVIEW_CLEAR_CHECKPOINT: return rt_review_has_checkpoint();
	case RT_CMD_REVIEW_NEXT_FINDING:
	case RT_CMD_REVIEW_PREVIOUS_FINDING: return search || rt_review_has_findings();
	case RT_CMD_REVIEW_MARK_REVIEWED: return rt_queue_has_target();
	case RT_CMD_REVIEW_ADD_NOTE: return saved_path(active_path());
	case RT_CMD_REVIEW_COPY_PROMPT: return rt_state()->notes.count > 0 || rt_review_has_findings();
	case RT_CMD_PROJECT_RUN: return can_run_project(RT_PROJECT_RUN);
	case RT_CMD_PROJECT_BUILD: return can_run_project(RT_PROJECT_BUILD);
	case RT_CMD_PROJECT_TEST: return can_run_project(RT_PROJECT_TEST);
	case RT_CMD_PROJECT_CONSOLE: return document_project() >= 0;
	case RT_CMD_NAV_GO_TO_DEFINITION:
	case RT_CMD_NAV_FIND_REFERENCES:
	case RT_CMD_NAV_SWITCH_HEADER_SOURCE: return can_navigate_cpp(doc);
	case RT_CMD_NAV_GO_TO_TEST: return saved_path(active_path());
	case RT_CMD_NAV_BACK: return rt_flow_can_back();
	case RT_CMD_NAV_FORWARD: return rt_flow_can_forward();
	case RT_CMD_GIT_SHOW_CHANGES: return (changes && !against_disk) || can_show_changes();
	case RT_CMD_GIT_NEXT_CHANGE:
	case RT_CMD_GIT_PREVIOUS_CHANGE: return changes && rt_diff_change_count(rt_state()->diff.rows) > 0;
	case RT_CMD_GIT_NEXT_CHANGED_FILE:
	case RT_CMD_GIT_PREVIOUS_CHANGED_FILE: return rt_state()->review.entry_count > 0;
	case RT_CMD_FILE_RENAME:
	{
		dd_string path = {0};
		bool folder = false;
		return target_of(&path, &folder) && rt_path_compare(path, rt_flow_root()) != 0;
	}
	case RT_CMD_FILE_REVEAL:
	case RT_CMD_FILE_COPY_PATH:
	case RT_CMD_FILE_COPY_RELATIVE_PATH:
	{
		dd_string path = {0};
		bool folder = false;
		return target_of(&path, &folder);
	}
	default: return true;
	}
}

// The check predicate of each row: the rows with one are the ones a menu shows a check on (app_commands.cpp, checked).
static bool command_checked(uint32_t index)
{
	rt_doc* doc = active_doc();
	const bool changes = rt_state()->changes.shown;
	const bool against_disk = rt_state()->changes.against_disk;
	switch (index)
	{
	case RT_CMD_FILE_COMPARE_DISK: return changes && against_disk;
	case RT_CMD_EDIT_SEARCH_FILES: return rt_state()->flow.mode.search;
	case RT_CMD_EDIT_SPELL_CHECK: return doc && txt_buffer_spell_check(rt_doc_buffer(doc));
	case RT_CMD_VIEW_WORD_WRAP: return rt_state()->settings.word_wrap;
	case RT_CMD_VIEW_NAVIGATE_MODE: return rt_state()->settings.navigate;
	case RT_CMD_VIEW_TOGGLE_CHANGES: return rt_queue_shown() && !rt_state()->flow.mode.search;
	case RT_CMD_VIEW_EXPLORE: return rt_explore_shown();
	case RT_CMD_VIEW_SIDEBAR_OVERVIEW: return rt_state()->sidebar.overview;
	case RT_CMD_VIEW_FULL_SCREEN: return rt_state()->flow.full_screen;
	case RT_CMD_HELP_SEND_CRASH_REPORTS: return rt_state()->settings.send_crash_reports;
	case RT_CMD_REVIEW_CHECK_DEPENDENCIES_ONLINE: return rt_state()->settings.check_dependencies_online;
	case RT_CMD_GIT_SHOW_CHANGES: return changes && !against_disk;
	default: return false;
	}
}

// Why a dimmed row is dimmed (app_commands.cpp disabled_reason). Most say what would make it run; the rest say what is missing.
static dd_string disabled_reason_of(uint32_t index)
{
	rt_doc* doc = active_doc();
	const rt_view_focus focus = rt_state()->flow.focus;
	const bool read_only = doc && txt_buffer_is_read_only(rt_doc_buffer(doc));
	const bool not_editing = inline_edit_focus() || !edit_text_mode();
	if (rt_state()->settings.navigate && !not_editing && !read_only)
	{
		switch (index)
		{
		case RT_CMD_EDIT_UNDO:
		case RT_CMD_EDIT_REDO:
		case RT_CMD_EDIT_CUT:
		case RT_CMD_EDIT_PASTE:
		case RT_CMD_EDIT_FORMAT_DOCUMENT:
		case RT_CMD_EDIT_REFORMAT:
		case RT_CMD_EDIT_SORT_REMOVE_DUPLICATES:
		case RT_CMD_EDIT_CALC_SELECTION:
			return dd_string_cstr("Navigating: choose Edit in the status bar to change the text");
		default: break;
		}
	}
	switch (index)
	{
	case RT_CMD_FILE_SAVE:
	case RT_CMD_FILE_SAVE_AS: return dd_string_cstr(read_only ? "The document is read-only" : "No document is open");
	case RT_CMD_EDIT_UNDO:
		return dd_string_cstr(not_editing || read_only ? "Only in the text editor" : "Nothing to undo");
	case RT_CMD_EDIT_REDO:
		return dd_string_cstr(not_editing || read_only ? "Only in the text editor" : "Nothing to redo");
	case RT_CMD_EDIT_CUT:
	case RT_CMD_EDIT_COPY:
	case RT_CMD_EDIT_DELETE: return dd_string_cstr("Nothing is selected");
	case RT_CMD_EDIT_PASTE:
		return dd_string_cstr(focus == RT_FOCUS_TEXT && rt_docview_editable() ? "The clipboard holds no text"
		                                                                      : "Nothing here takes text");
	case RT_CMD_EDIT_CALC_SELECTION:
		return dd_string_cstr(not_editing || read_only ? "Only in the text editor" : "Select an expression first");
	case RT_CMD_EDIT_FORMAT_DOCUMENT:
		if (rt_job_running(&rt_state()->jobs, RT_JOB_FORMAT)) return dd_string_cstr("clang-format is running");
		return dd_string_cstr(not_editing || read_only ? "Only in the text editor" : "Only in a C or C++ source");
	case RT_CMD_EDIT_REFORMAT:
	case RT_CMD_EDIT_SORT_REMOVE_DUPLICATES:
	case RT_CMD_EDIT_SPELL_CHECK:
	case RT_CMD_VIEW_WORD_WRAP:
		return dd_string_cstr(read_only ? "The document is read-only" : "Only in the text editor");
	case RT_CMD_VIEW_NAVIGATE_MODE: return dd_string_cstr("Not while Explore shows");
	case RT_CMD_VIEW_NEXT_RESULT:
	case RT_CMD_VIEW_PREV_RESULT: return dd_string_cstr("Find something first, or search in files");
	case RT_CMD_EDIT_FIND: return dd_string_cstr("Only in the text editor");
	case RT_CMD_GIT_SHOW_CHANGES: return dd_string_cstr("Only a saved file in a git repository");
	case RT_CMD_GIT_NEXT_CHANGE:
	case RT_CMD_GIT_PREVIOUS_CHANGE:
		return dd_string_cstr(rt_state()->changes.shown ? "No changes against the baseline"
		                                                : "Only while changes show");
	case RT_CMD_GIT_NEXT_CHANGED_FILE:
	case RT_CMD_GIT_PREVIOUS_CHANGED_FILE:
		return dd_string_cstr(rt_review_has_checkpoint() ? "Nothing changed since the checkpoint"
		                                                 : "Nothing has changed");
	case RT_CMD_GIT_REFRESH:
	case RT_CMD_REVIEW_CHECKPOINT: return dd_string_cstr("This folder holds no git repository");
	case RT_CMD_FILE_RENAME:
	case RT_CMD_FILE_REVEAL:
	case RT_CMD_FILE_COPY_PATH:
	case RT_CMD_FILE_COPY_RELATIVE_PATH: return dd_string_cstr("Only a saved file or a folder");
	case RT_CMD_FILE_COMPARE_DISK: return dd_string_cstr("Only a text document read from a file");
	case RT_CMD_FILE_RELOAD: return dd_string_cstr("Only a document read from a file still on disk");
	case RT_CMD_REVIEW_CLEAR_CHECKPOINT: return dd_string_cstr("No checkpoint is set");
	case RT_CMD_REVIEW_NEXT_FINDING:
	case RT_CMD_REVIEW_PREVIOUS_FINDING: return dd_string_cstr("The review found nothing to look at");
	case RT_CMD_REVIEW_MARK_REVIEWED: return dd_string_cstr("Only for a changed file");
	case RT_CMD_REVIEW_ADD_NOTE: return dd_string_cstr("Only in a saved file");
	case RT_CMD_REVIEW_COPY_PROMPT: return dd_string_cstr("No notes or findings to copy");
	case RT_CMD_PROJECT_RUN:
	case RT_CMD_PROJECT_BUILD:
	case RT_CMD_PROJECT_TEST:
		return dd_string_cstr(document_project() < 0 ? "The document is in no project the folder holds"
		                                             : "The project has no such command");
	case RT_CMD_PROJECT_CONSOLE: return dd_string_cstr("The document is in no project the folder holds");
	case RT_CMD_NAV_GO_TO_DEFINITION:
	case RT_CMD_NAV_FIND_REFERENCES:
	case RT_CMD_NAV_SWITCH_HEADER_SOURCE:
		// With a C or C++ source on screen, what is missing is the keyboard in the editor
		return dd_string_cstr(focus != RT_FOCUS_TEXT && doc && rt_code_language_of(rt_doc_path(doc)) == RT_LANG_CPP
		                          ? "Only in the text editor"
		                          : "Only in a C or C++ source");
	case RT_CMD_NAV_GO_TO_TEST: return dd_string_cstr("Only for a saved file in a workspace");
	case RT_CMD_NAV_BACK: return dd_string_cstr("Nowhere to go back to");
	case RT_CMD_NAV_FORWARD: return dd_string_cstr("Nowhere to go forward to");
	case RT_CMD_VIEW_ZOOM_IN: return dd_string_cstr("The text is as large as it goes");
	case RT_CMD_VIEW_ZOOM_OUT: return dd_string_cstr("The text is as small as it goes");
	case RT_CMD_HELP_RUN_TESTS: return dd_string_cstr("Tests run via rethinkify_tests");
	default: return dd_string_cstr("Not available now");
	}
}

// Undo or Redo (C++ edit_undo, edit_redo): the step is taken and the document invalidated; with no step, the message says so.
static void step_edit(rt_doc* doc, bool undo)
{
	if (!doc || (undo ? !txt_buffer_can_undo(rt_doc_buffer(doc)) : !txt_buffer_can_redo(rt_doc_buffer(doc))))
	{
		rt_chrome_set_message(dd_string_cstr(undo ? "Nothing to undo." : "Nothing to redo."));
		return;
	}
	txt_location at = {0};
	if (undo) (void)txt_buffer_undo(rt_doc_buffer(doc), &at);
	else (void)txt_buffer_redo(rt_doc_buffer(doc), &at);
	rt_flow_invalidate(RT_INVALID_DOCUMENT);
}

// Show Changes (C++ toggle_changes): the target's changes against HEAD replace the document, or go back to it.
static void toggle_changes(void)
{
	dd_string path = {0};
	bool folder = false;
	const bool target = target_of(&path, &folder);
	const bool back_to_editor = rt_state()->flow.focus != RT_FOCUS_LIST ||
	                            (target && rt_path_compare(path, active_path()) == 0);
	if (rt_state()->changes.shown && !rt_state()->changes.against_disk && back_to_editor)
	{
		rt_flow_record();
		rt_changes_close();
	}
	else if (target && !folder)
	{
		rt_flow_record();
		(void)rt_changes_show(path, false);
	}
}

// Add Note (C++ add_note): the note goes on the line the cursor is on, in a saved document, and the address box asks for its text.
static void add_note(void)
{
	rt_doc* doc = active_doc();
	if (!doc || !saved_path(rt_doc_path(doc)))
	{
		rt_chrome_set_message(dd_string_cstr("A note goes on a line of a saved file."));
		return;
	}
	const txt_location caret = txt_buffer_cursor(rt_doc_buffer(doc));
	(void)rt_address_open_entry(RT_ENTRY_NOTE, rt_doc_path(doc), (dd_string){0}, caret.y, 0, (dd_string){0});
}

// Copy as Prompt (C++ copy_prompt): the notes and the review's findings go to the clipboard as the prompt for the agent.
static void copy_prompt(void)
{
	if (rt_state()->notes.count == 0 && !rt_review_has_findings()) return;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	dd_string prompt = {0};
	if (rt_review_prompt(&arena, &prompt) == DD_OK)
	{
		pf_clip_data data = {.text = prompt};
		if (pf_clipboard_set(&data) == DD_OK)
		{
			char text[128];
			(void)snprintf(text, sizeof text, "Copied a prompt with %zu notes for the agent.", rt_state()->notes.count);
			rt_chrome_set_message(dd_string_cstr(text));
		}
	}
	dd_arena_free(&arena);
}

// Help > Send Crash Reports (C++ set_send_crash_reports): the setting is kept and saved, and the message says what follows.
static void set_send_crash_reports(bool on)
{
	rt_state()->settings.send_crash_reports = on;
	rt_chrome_set_message(
		on ? dd_string_cstr("A crash will be reported to diffractor.com by the start after it, so it can be fixed.")
		   : dd_string_cstr("Crash reports are no longer sent."));
}

// Check New Dependencies Online (C++ set_check_dependencies_online): the registries are asked, or not, and the message says so.
static void set_check_dependencies_online(bool on)
{
	rt_state()->settings.check_dependencies_online = on;
	rt_chrome_set_message(
		on ? dd_string_cstr("New dependencies will be checked with their registries: crates.io, npm, PyPI and NuGet.")
		   : dd_string_cstr("New dependencies are no longer checked online."));
}

// The workspace's files as absolute paths, written into arena: the list rt_refs takes to find a counterpart (C++
// collect_all_file_paths). A file whose path cannot be joined is left out.
static dd_status all_files_of(dd_arena* arena, dd_view_string* out)
{
	size_t count = 0;
	const dd_block* files = rt_workspace_files();
	const rt_workspace_file* records = rt_workspace_files_in(files, &count);
	const dd_string root = rt_flow_root();
	dd_string* paths = dd_arena_alloc(arena, sizeof(dd_string) * (count > 0 ? count : 1), sizeof(void*));
	if (!paths) return DD_LIMIT;
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		dd_string absolute = {0};
		const dd_string relative = dd_block_string(files, records[i].path);
		if (rt_path_join(arena, root, relative, &absolute) == DD_OK) paths[n++] = absolute;
	}
	out->p = paths;
	out->len = n;
	return DD_OK;
}

// Go to Test (C++ go_to_test): the test or implementation counterpart opens, or the message says none was found.
static void go_to_test(const rt_doc* doc)
{
	if (!doc || !saved_path(rt_doc_path(doc))) return;
	const dd_string path = rt_doc_path(doc);
	const dd_string name = rt_path_leaf(path);
	dd_string test = {0};
	char text[512];
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	dd_view_string all = {0};
	const bool found = all_files_of(&arena, &all) == DD_OK && rt_refs_test_of(path, all, &test);
	if (found)
	{
		const dd_string test_name = rt_path_leaf(test);
		(void)snprintf(text, sizeof text, "Switched to %.*s", (int)test_name.len, (const char*)test_name.p);
		rt_chrome_set_message(dd_string_cstr(text));
		(void)rt_flow_open_path(test, 0, 0);
		dd_arena_free(&arena);
		return;
	}
	dd_arena_free(&arena);
	(void)snprintf(text, sizeof text, "No matching test/implementation file found for %.*s.", (int)name.len,
	               (const char*)name.p);
	rt_chrome_set_message(dd_string_cstr(text));
}

// Switch Header/Source (C++ switch_header_source): the counterpart of a C or C++ source opens, when the workspace has one.
static void switch_header_source(const rt_doc* doc)
{
	dd_string counterpart = {0};
	if (!can_navigate_cpp(doc)) return;
	const dd_string path = rt_doc_path(doc);
	const dd_string name = rt_path_leaf(path);
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	dd_view_string all = {0};
	dd_view_string names = {0};
	if (all_files_of(&arena, &all) == DD_OK && rt_refs_counterpart_names(name, &arena, &names) == DD_OK)
	{
		const dd_string folder = rt_path_parent(path);
		for (int sibling = 1; sibling >= 0 && counterpart.len == 0; --sibling)
			for (size_t n = 0; n < names.len && counterpart.len == 0; ++n)
				for (size_t i = 0; i < all.len && counterpart.len == 0; ++i)
				{
					const dd_string candidate = all.p[i];
					if (!dd_string_eq(rt_path_leaf(candidate), names.p[n])) continue;
					if (sibling && !dd_string_eq(rt_path_parent(candidate), folder)) continue;
					counterpart = candidate;
				}
	}
	if (counterpart.len > 0) (void)rt_flow_open_path(counterpart, 0, 0);
	dd_arena_free(&arena);
}

// Run, Build, Test and Open Console (C++ run_project): the document's project runs the action in a console window.
static void run_project(rt_project_action action)
{
	const int32_t index = document_project();
	if (index >= 0) (void)rt_projview_run((size_t)index, action);
}

// Runs the handler of the row at index. Each handler calls the module that owns the work; the rows that show a menu or
// choose between two paths (the search panel, a finding, a find) choose by the state they read.
static void run_command(uint32_t index)
{
	rt_doc* doc = active_doc();
	const rt_view_focus focus = rt_state()->flow.focus;
	const bool search = rt_state()->flow.mode.search;
	const bool changes = rt_state()->changes.shown;
	const bool against_disk = rt_state()->changes.against_disk;
	switch (index)
	{
	case RT_CMD_FILE_NEW: (void)rt_flow_new_document(); break;
	case RT_CMD_FILE_OPEN: rt_flow_show_open_file(); break;
	case RT_CMD_FILE_OPEN_FOLDER: rt_flow_show_open_folder(); break;
	case RT_CMD_FILE_SAVE:
		if (doc && rt_doc_path(doc).len == 0) rt_flow_show_save_as();
		else if (doc) (void)rt_flow_save_active((dd_string){0});
		break;
	case RT_CMD_FILE_SAVE_AS: rt_flow_show_save_as(); break;
	case RT_CMD_FILE_SAVE_ALL: (void)rt_flow_save_all(); break;
	case RT_CMD_FILE_COMPARE_DISK:
		if (changes && against_disk) rt_changes_close();
		else if (doc) (void)rt_changes_show(rt_doc_path(doc), true);
		break;
	case RT_CMD_FILE_RELOAD: (void)rt_flow_reload_active(); break;
	case RT_CMD_APP_EXIT:
		if (!rt_flow_request_save(RT_AFTER_CLOSE)) rt_flow_run_after(RT_AFTER_CLOSE);
		break;
	case RT_CMD_APP_MENU: rt_menu_open_main(); break;
	case RT_CMD_EDIT_UNDO: step_edit(doc, true); break;
	case RT_CMD_EDIT_REDO: step_edit(doc, false); break;
	case RT_CMD_EDIT_CUT:
		if (rt_docview_cut()) rt_flow_invalidate(RT_INVALID_DOCUMENT);
		break;
	case RT_CMD_EDIT_COPY:
		if (focus == RT_FOCUS_TEXT) (void)rt_docview_copy();
		else if (focus == RT_FOCUS_LIST) (void)rt_tree_copy_target_path(false);
		break;
	case RT_CMD_EDIT_PASTE:
		if (rt_docview_paste()) rt_flow_invalidate(RT_INVALID_DOCUMENT);
		break;
	case RT_CMD_EDIT_DELETE:
		if (focus == RT_FOCUS_TEXT)
		{
			if (rt_docview_delete()) rt_flow_invalidate(RT_INVALID_DOCUMENT);
		}
		else if (focus == RT_FOCUS_LIST)
		{
			(void)rt_tree_delete_target();
			rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_DOCUMENT);
		}
		break;
	case RT_CMD_EDIT_SEARCH_FILES: rt_flow_set_search(!search); break;
	case RT_CMD_EDIT_FIND: rt_address_open_find(); break;
	case RT_CMD_EDIT_SELECT_ALL:
		rt_docview_select_all();
		rt_flow_invalidate(RT_INVALID_DOCUMENT);
		break;
	case RT_CMD_EDIT_FORMAT_DOCUMENT: (void)rt_edit_run(RT_EDIT_FORMAT_DOCUMENT); break;
	case RT_CMD_EDIT_REFORMAT: (void)rt_edit_run(RT_EDIT_REFORMAT_JSON); break;
	case RT_CMD_EDIT_SORT_REMOVE_DUPLICATES:
		(void)rt_edit_run(RT_EDIT_SORT_REMOVE_DUPLICATES);
		rt_chrome_set_message(dd_string_cstr("Sorted and removed duplicates."));
		break;
	case RT_CMD_EDIT_CALC_SELECTION: (void)rt_edit_run(RT_EDIT_CALCULATE_SELECTION); break;
	case RT_CMD_EDIT_SPELL_CHECK: (void)rt_edit_run(RT_EDIT_SPELL_CHECK); break;
	case RT_CMD_VIEW_WORD_WRAP: rt_docview_toggle_word_wrap(); break;
	case RT_CMD_VIEW_NAVIGATE_MODE: rt_flow_set_navigating(!rt_state()->settings.navigate); break;
	case RT_CMD_VIEW_REFRESH_FOLDER: rt_flow_refresh_focused(); break;
	case RT_CMD_VIEW_NEXT_RESULT:
		if (search) (void)rt_searchview_step(true);
		else (void)rt_find_next(false);
		break;
	case RT_CMD_VIEW_PREV_RESULT:
		if (search) (void)rt_searchview_step(false);
		else (void)rt_find_next(true);
		break;
	case RT_CMD_VIEW_TOGGLE_CHANGES: rt_queue_toggle(); break;
	case RT_CMD_VIEW_EXPLORE: rt_explore_toggle(); break;
	case RT_CMD_VIEW_SIDEBAR_OVERVIEW: rt_sidebar_set_overview(!rt_state()->sidebar.overview); break;
	case RT_CMD_VIEW_ZOOM_OUT: rt_flow_zoom_step(RT_ZOOM_TEXT, -1); break;
	case RT_CMD_VIEW_ZOOM_IN: rt_flow_zoom_step(RT_ZOOM_TEXT, 1); break;
	case RT_CMD_VIEW_ZOOM_RESET: rt_flow_zoom_reset(RT_ZOOM_TEXT); break;
	case RT_CMD_VIEW_FULL_SCREEN: rt_flow_set_full_screen(!rt_state()->flow.full_screen); break;
	case RT_CMD_HELP_CHECK_UPDATES: (void)rt_updates_check_now(true); break;
	case RT_CMD_HELP_NEW_VERSION: (void)rt_updates_open_downloads(); break;
	case RT_CMD_HELP_SEND_CRASH_REPORTS: set_send_crash_reports(!rt_state()->settings.send_crash_reports); break;
	case RT_CMD_HELP_RUN_TESTS: rt_chrome_set_message(dd_string_cstr("Tests run via rethinkify_tests.")); break;
	case RT_CMD_APP_ABOUT: rt_main_show_about(); break;
	case RT_CMD_REVIEW_CHECKPOINT: (void)rt_review_checkpoint_save(); break;
	case RT_CMD_REVIEW_CLEAR_CHECKPOINT: (void)rt_review_checkpoint_clear(); break;
	case RT_CMD_REVIEW_NEXT_FINDING:
		if (search) (void)rt_searchview_step(true);
		else (void)rt_queue_step_finding(true);
		break;
	case RT_CMD_REVIEW_PREVIOUS_FINDING:
		if (search) (void)rt_searchview_step(false);
		else (void)rt_queue_step_finding(false);
		break;
	case RT_CMD_REVIEW_MARK_REVIEWED: (void)rt_queue_mark_reviewed_next(); break;
	case RT_CMD_REVIEW_ADD_NOTE: add_note(); break;
	case RT_CMD_REVIEW_COPY_PROMPT: copy_prompt(); break;
	case RT_CMD_REVIEW_CHECK_DEPENDENCIES_ONLINE:
		set_check_dependencies_online(!rt_state()->settings.check_dependencies_online);
		break;
	case RT_CMD_PROJECT_RUN: run_project(RT_PROJECT_RUN); break;
	case RT_CMD_PROJECT_BUILD: run_project(RT_PROJECT_BUILD); break;
	case RT_CMD_PROJECT_TEST: run_project(RT_PROJECT_TEST); break;
	case RT_CMD_PROJECT_CONSOLE: run_project(RT_PROJECT_CONSOLE); break;
	case RT_CMD_NAV_GO_TO_DEFINITION: (void)rt_resolve_definition_at_caret(); break;
	case RT_CMD_NAV_FIND_REFERENCES:
	{
		dd_string name = {0};
		if (rt_docview_name_at_caret(&name)) (void)rt_refs_find(name);
		break;
	}
	case RT_CMD_NAV_SWITCH_HEADER_SOURCE: switch_header_source(doc); break;
	case RT_CMD_NAV_GO_TO_TEST: go_to_test(doc); break;
	case RT_CMD_NAV_BACK: (void)rt_flow_back(); break;
	case RT_CMD_NAV_FORWARD: (void)rt_flow_forward(); break;
	case RT_CMD_GIT_SHOW_CHANGES: toggle_changes(); break;
	case RT_CMD_GIT_NEXT_CHANGE: (void)rt_changes_step(true); break;
	case RT_CMD_GIT_PREVIOUS_CHANGE: (void)rt_changes_step(false); break;
	case RT_CMD_GIT_NEXT_CHANGED_FILE: (void)rt_queue_step_changed_file(true); break;
	case RT_CMD_GIT_PREVIOUS_CHANGED_FILE: (void)rt_queue_step_changed_file(false); break;
	case RT_CMD_GIT_REFRESH: (void)rt_workspace_status(); break;
	case RT_CMD_FILE_RENAME: (void)rt_tree_rename_target(); break;
	case RT_CMD_FILE_NEW_FOLDER: (void)rt_tree_new_folder(); break;
	case RT_CMD_FILE_REVEAL: (void)rt_tree_reveal_target(); break;
	case RT_CMD_FILE_COPY_PATH: (void)rt_tree_copy_target_path(false); break;
	case RT_CMD_FILE_COPY_RELATIVE_PATH: (void)rt_tree_copy_target_path(true); break;
	case RT_CMD_NAV_QUICK_OPEN: rt_address_open(RT_PREFIX_FILE); break;
	case RT_CMD_NAV_COMMAND_PALETTE: rt_address_open(RT_PREFIX_COMMAND); break;
	case RT_CMD_NAV_GO_TO_LINE: rt_address_open(RT_PREFIX_LINE); break;
	case RT_CMD_NAV_GO_TO_SYMBOL: rt_address_open(RT_PREFIX_SYMBOL); break;
	case RT_CMD_NAV_GO_TO_WORKSPACE_SYMBOL: rt_address_open(RT_PREFIX_WORKSPACE_SYMBOL); break;
	case RT_CMD_FILE_OPEN_RECENT: rt_address_open_recent(); break;
	default: break;
	}
}

// Sets the rows that differ by platform, once (rt_cmd_rows' comment).
static const ui_command* rt_cmd_rows_ready(void)
{
	static bool ready = false;
	if (!ready)
	{
		const uint8_t family = sys_environment_facts_now().family;
		if (family != SYS_FAMILY_MAC)
		{
			rt_cmd_rows[RT_CMD_APP_MENU].keys[0] = UI_MOD_ALT | 'F';
		}
		if (family == SYS_FAMILY_WINDOWS)
		{
			rt_cmd_rows[RT_CMD_FILE_REVEAL].text = dd_string_cstr("Reveal in File &Explorer");
		}
		else if (family == SYS_FAMILY_MAC)
		{
			rt_cmd_rows[RT_CMD_FILE_REVEAL].text = dd_string_cstr("Reveal in &Finder");
		}
		ready = true;
	}
	return rt_cmd_rows;
}

const ui_command* rt_cmd_table(size_t* count)
{
	*count = RT_CMD_COUNT;
	return rt_cmd_rows_ready();
}

dd_string rt_cmd_name(uint32_t index)
{
	return index < RT_CMD_COUNT ? rt_cmd_rows_ready()[index].name : (dd_string){0};
}

rt_icon rt_cmd_icon(uint32_t index)
{
	return index < RT_CMD_COUNT ? (rt_icon)rt_cmd_rows[index].icon : RT_ICON_NONE;
}

uint32_t rt_cmd_id(uint32_t index)
{
	return index < RT_CMD_COUNT ? rt_cmd_rows[index].id : 0;
}

bool rt_cmd_index_of(uint32_t id, uint32_t* index)
{
	if (id >= RT_CMD_ID_BASE && id < RT_CMD_ID_BASE + RT_CMD_COUNT && rt_cmd_rows[id - RT_CMD_ID_BASE].id == id)
	{
		*index = id - RT_CMD_ID_BASE;
		return true;
	}
	for (uint32_t i = 0; i < RT_CMD_COUNT; ++i)
	{
		if (rt_cmd_rows[i].id == id)
		{
			*index = i;
			return true;
		}
	}
	return false;
}

bool rt_cmd_enabled(uint32_t index)
{
	return index < RT_CMD_COUNT && (rt_state()->cmd.states[index] & UI_COMMAND_DISABLED) == 0;
}

bool rt_cmd_checked(uint32_t index)
{
	return index < RT_CMD_COUNT && (rt_state()->cmd.states[index] & UI_COMMAND_CHECKED) != 0;
}

uint8_t* rt_cmd_states(void)
{
	return rt_state()->cmd.states;
}

bool rt_cmd_refresh(void)
{
	rt_cmd_state* state = &rt_state()->cmd;
	bool changed = false;
	for (uint32_t index = 0; index < RT_CMD_COUNT; ++index)
	{
		uint8_t byte = 0;
		if (!command_enabled(index))
		{
			byte |= UI_COMMAND_DISABLED;
		}
		if (command_checked(index))
		{
			byte |= UI_COMMAND_CHECKED;
		}
		// Help's row for a new version shows only once one is known (compose_help of the C++).
		if (index == RT_CMD_HELP_NEW_VERSION && rt_updates_available_version().len == 0)
		{
			byte |= UI_COMMAND_HIDDEN;
		}
		if (state->states[index] != byte)
		{
			state->states[index] = byte;
			changed = true;
		}
	}
	return changed;
}

bool rt_cmd_disabled_reason(uint32_t index, dd_string* reason)
{
	if (index >= RT_CMD_COUNT || command_enabled(index))
	{
		*reason = (dd_string){0};
		return false;
	}
	*reason = disabled_reason_of(index);
	return true;
}

bool rt_cmd_run(uint32_t index)
{
	if (index >= RT_CMD_COUNT)
	{
		return false;
	}
	run_command(index);
	return true;
}

bool rt_cmd_run_id(uint32_t id)
{
	uint32_t index = 0;
	return rt_cmd_index_of(id, &index) && rt_cmd_run(index);
}

dd_string rt_cmd_tier_reason(uint32_t index)
{
	switch (index)
	{
	case RT_CMD_FILE_SAVE:
	case RT_CMD_FILE_SAVE_AS:
	case RT_CMD_FILE_SAVE_ALL:
	case RT_CMD_EDIT_FORMAT_DOCUMENT:
	case RT_CMD_FILE_RENAME:
	case RT_CMD_FILE_NEW_FOLDER: return dd_string_cstr("changes files");
	case RT_CMD_HELP_RUN_TESTS:
		return dd_string_cstr("runs the tests, which write their files to a folder of their own");
	case RT_CMD_EDIT_CUT:
	case RT_CMD_EDIT_COPY:
	case RT_CMD_EDIT_PASTE:
	case RT_CMD_FILE_COPY_PATH:
	case RT_CMD_FILE_COPY_RELATIVE_PATH:
	case RT_CMD_REVIEW_COPY_PROMPT: return dd_string_cstr("uses the clipboard");
	case RT_CMD_REVIEW_CHECK_DEPENDENCIES_ONLINE:
		return dd_string_cstr("asks package registries about new dependencies");
	case RT_CMD_HELP_CHECK_UPDATES: return dd_string_cstr("asks GitHub about a newer release");
	case RT_CMD_HELP_SEND_CRASH_REPORTS: return dd_string_cstr("decides whether crash reports go to diffractor.com");
	case RT_CMD_HELP_NEW_VERSION: return dd_string_cstr("opens the update downloads in the system browser");
	case RT_CMD_FILE_REVEAL: return dd_string_cstr("opens the system's file browser");
	case RT_CMD_PROJECT_RUN:
	case RT_CMD_PROJECT_BUILD:
	case RT_CMD_PROJECT_TEST:
	case RT_CMD_PROJECT_CONSOLE: return dd_string_cstr("opens a console window that runs the project's command");
	case RT_CMD_APP_EXIT: return dd_string_cstr("ends the session");
	default: return (dd_string){0};
	}
}
