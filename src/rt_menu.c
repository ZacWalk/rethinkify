// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The menus of the window: the main menu (build_menu, Settings and More), its submenus, the bar menus and the right-click
// menu of the documents, as ui's static menu table. The rows that change with the state are dynamic sections, answered
// from UI_Q_MENU: Open Recent's folders and files, the projects, the right-click rows, the recent folders of Open Folder's
// menu and the repositories. A static row names its command, so choosing it runs the command; a dynamic row runs a
// command of the table, or one of the menus' own (RT_MENU_CMD_*), which rt_menu_command runs.

#include "rt_menu.h"

#include "rt_address.h"
#include "rt_app.h"
#include "rt_cmd.h"
#include "rt_code.h"
#include "rt_docview.h"
#include "rt_flow.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_projview.h"
#include "rt_queue.h"
#include "rt_search.h"
#include "rt_searchview.h"
#include "rt_sidebar.h"
#include "rt_tree.h"
#include "rt_ui.h"
#include "rt_workspace.h"

#include "libdesktop/platform/clipboard.h"

#include <stdio.h>
#include <string.h>

enum
{
	RT_MENU_REPOSITORIES = 64, // the repositories the repository menu lists; the rest of a huge workspace are left out
	RT_MENU_STATUS = 256,      // the most of a repository's status the menu shows
	RT_MENU_PROJECTS = 24,     // the projects the Project menu lists (app_projects.cpp: max_listed)
	RT_MENU_RECENT_ROWS = RT_RECENT_FOLDERS + RT_RECENT_FILES_SHOWN,
	RT_MENU_NAME = 512, // the longest name a row shows; a longer one is cut
	RT_MENU_KEYS = 64,
};

// The operation a project's row runs: the first four are the project actions (rt_projects.h), the others the menu's own.
enum rt_menu_project_op
{
	RT_MENU_OP_CONSOLE = RT_PROJECT_CONSOLE,
	RT_MENU_OP_RUN = RT_PROJECT_RUN,
	RT_MENU_OP_BUILD = RT_PROJECT_BUILD,
	RT_MENU_OP_TEST = RT_PROJECT_TEST,
	RT_MENU_OP_EDIT = 4,
	RT_MENU_OP_SHOW = 5,
};

// The entries name a command by its table index; rt_menu_table turns each into the command's id once (ready_entries),
// since ui's own edit commands run by UI_CMD_* ids rather than the table's.

static ui_menu_entry entries_file[] = {
	{.command = RT_CMD_FILE_RENAME},
	{.command = RT_CMD_FILE_NEW_FOLDER},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_FILE_REVEAL},
	{.command = RT_CMD_FILE_COPY_PATH},
	{.command = RT_CMD_FILE_COPY_RELATIVE_PATH},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_FILE_COMPARE_DISK},
	{.command = RT_CMD_FILE_RELOAD},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_VIEW_REFRESH_FOLDER},
};

static ui_menu_entry entries_edit[] = {
	{.command = RT_CMD_EDIT_UNDO},
	{.command = RT_CMD_EDIT_REDO},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_EDIT_FIND},
	{.command = RT_CMD_VIEW_NEXT_RESULT},
	{.command = RT_CMD_VIEW_PREV_RESULT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_EDIT_DELETE},
	{.command = RT_CMD_EDIT_SELECT_ALL},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_EDIT_FORMAT_DOCUMENT},
	{.command = RT_CMD_EDIT_REFORMAT},
	{.command = RT_CMD_EDIT_SORT_REMOVE_DUPLICATES},
	{.command = RT_CMD_EDIT_CALC_SELECTION},
	{.command = RT_CMD_EDIT_SPELL_CHECK},
};

static ui_menu_entry entries_view[] = {
	{.command = RT_CMD_VIEW_EXPLORE},       {.command = RT_CMD_VIEW_SIDEBAR_OVERVIEW}, {.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_VIEW_NAVIGATE_MODE}, {.command = RT_CMD_VIEW_WORD_WRAP},
};

static ui_menu_entry entries_go[] = {
	{.command = RT_CMD_NAV_BACK},
	{.command = RT_CMD_NAV_FORWARD},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_NAV_QUICK_OPEN},
	{.command = RT_CMD_NAV_GO_TO_SYMBOL},
	{.command = RT_CMD_NAV_GO_TO_WORKSPACE_SYMBOL},
	{.command = RT_CMD_NAV_GO_TO_LINE},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_NAV_GO_TO_DEFINITION},
	{.command = RT_CMD_NAV_FIND_REFERENCES},
	{.command = RT_CMD_NAV_SWITCH_HEADER_SOURCE},
	{.command = RT_CMD_NAV_GO_TO_TEST},
};

static ui_menu_entry entries_review[] = {
	{.command = RT_CMD_VIEW_TOGGLE_CHANGES},
	{.command = RT_CMD_GIT_SHOW_CHANGES},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_REVIEW_NEXT_FINDING},
	{.command = RT_CMD_REVIEW_PREVIOUS_FINDING},
	{.command = RT_CMD_GIT_NEXT_CHANGED_FILE},
	{.command = RT_CMD_GIT_PREVIOUS_CHANGED_FILE},
	{.command = RT_CMD_GIT_NEXT_CHANGE},
	{.command = RT_CMD_GIT_PREVIOUS_CHANGE},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_REVIEW_MARK_REVIEWED},
	{.command = RT_CMD_REVIEW_ADD_NOTE},
	{.command = RT_CMD_REVIEW_COPY_PROMPT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_REVIEW_CHECKPOINT},
	{.command = RT_CMD_REVIEW_CLEAR_CHECKPOINT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_REVIEW_CHECK_DEPENDENCIES_ONLINE},
	{.command = RT_CMD_GIT_REFRESH},
};

// Open Recent (build_recent_menu): the folders and files, then More.
static ui_menu_entry entries_recent[] = {
	{.kind = UI_MENU_DYNAMIC, .command = RT_SECTION_RECENT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_FILE_OPEN_RECENT, .text = DD_STR("&More...")},
};

// Project (app_projects.cpp project_submenu): the document's project's four commands, then each project's rows.
static ui_menu_entry entries_project[] = {
	{.command = RT_CMD_PROJECT_RUN},  {.command = RT_CMD_PROJECT_BUILD},
	{.command = RT_CMD_PROJECT_TEST}, {.command = RT_CMD_PROJECT_CONSOLE},
	{.kind = UI_MENU_SEPARATOR},      {.kind = UI_MENU_DYNAMIC, .command = RT_SECTION_PROJECTS},
};

// Help: New Version shows only while one is known (rt_cmd_refresh hides it otherwise).
static ui_menu_entry entries_help[] = {
	{.command = RT_CMD_APP_ABOUT},        {.command = RT_CMD_HELP_CHECK_UPDATES},
	{.command = RT_CMD_HELP_NEW_VERSION}, {.command = RT_CMD_HELP_SEND_CRASH_REPORTS},
	{.command = RT_CMD_HELP_RUN_TESTS},
};

// build_menu's order: opening, saving, the edit and zoom rows, the search and the palette, then the submenus and Exit. The
// C++ shows the edit and zoom rows as buttons side by side; ui's menus have no such row, so each is a row of its own.
static ui_menu_entry entries_main[] = {
	{.command = RT_CMD_FILE_NEW},
	{.command = RT_CMD_FILE_OPEN},
	{.command = RT_CMD_FILE_OPEN_FOLDER},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_RECENT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_FILE_SAVE},
	{.command = RT_CMD_FILE_SAVE_AS},
	{.command = RT_CMD_FILE_SAVE_ALL},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_EDIT_CUT},
	{.command = RT_CMD_EDIT_COPY},
	{.command = RT_CMD_EDIT_PASTE},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_VIEW_ZOOM_OUT},
	{.command = RT_CMD_VIEW_ZOOM_RESET},
	{.command = RT_CMD_VIEW_ZOOM_IN},
	{.command = RT_CMD_VIEW_FULL_SCREEN},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_EDIT_SEARCH_FILES},
	{.command = RT_CMD_NAV_COMMAND_PALETTE},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_FILE},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_EDIT},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_VIEW},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_GO},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_REVIEW},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_PROJECT},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = RT_MENU_HELP},
	{.command = RT_CMD_APP_EXIT},
};

static ui_menu_entry entries_pane[] = {
	{.kind = UI_MENU_DYNAMIC, .command = RT_SECTION_PANE},
};

static ui_menu_entry entries_side[] = {
	{.kind = UI_MENU_DYNAMIC, .command = RT_SECTION_SIDE},
};

// Open Folder's menu (app_bars.cpp build_folder_menu): Open Folder, then the recent folders and the workspace's rows.
static ui_menu_entry entries_folder[] = {
	{.command = RT_CMD_FILE_OPEN_FOLDER},
	{.kind = UI_MENU_DYNAMIC, .command = RT_SECTION_FOLDERS},
};

// The repository menu (app_bars.cpp): each repository with its status, then Show Changes and Refresh Git Status.
static ui_menu_entry entries_repository[] = {
	{.kind = UI_MENU_DYNAMIC, .command = RT_SECTION_REPOSITORIES},
	{.kind = UI_MENU_SEPARATOR},
	{.command = RT_CMD_VIEW_TOGGLE_CHANGES},
	{.command = RT_CMD_GIT_REFRESH},
};

// The zoom menu (app_bars.cpp _zoom_command's menu).
static ui_menu_entry entries_zoom[] = {
	{.command = RT_CMD_VIEW_ZOOM_IN},
	{.command = RT_CMD_VIEW_ZOOM_OUT},
	{.command = RT_CMD_VIEW_ZOOM_RESET},
};

static const ui_menu menus[] = {
	{.id = RT_MENU_MAIN,
     .text = DD_STR("Menu"),
     .entries = entries_main,
     .entry_count = (uint32_t)(sizeof entries_main / sizeof entries_main[0])},
	{.id = RT_MENU_FILE,
     .text = DD_STR("Fi&le"),
     .entries = entries_file,
     .entry_count = (uint32_t)(sizeof entries_file / sizeof entries_file[0])},
	{.id = RT_MENU_EDIT,
     .text = DD_STR("&Edit"),
     .entries = entries_edit,
     .entry_count = (uint32_t)(sizeof entries_edit / sizeof entries_edit[0])},
	{.id = RT_MENU_VIEW,
     .text = DD_STR("&View"),
     .entries = entries_view,
     .entry_count = (uint32_t)(sizeof entries_view / sizeof entries_view[0])},
	{.id = RT_MENU_GO,
     .text = DD_STR("&Go"),
     .entries = entries_go,
     .entry_count = (uint32_t)(sizeof entries_go / sizeof entries_go[0])},
	{.id = RT_MENU_REVIEW,
     .text = DD_STR("Re&view"),
     .entries = entries_review,
     .entry_count = (uint32_t)(sizeof entries_review / sizeof entries_review[0])},
	{.id = RT_MENU_RECENT,
     .text = DD_STR("Open &Recent"),
     .entries = entries_recent,
     .entry_count = (uint32_t)(sizeof entries_recent / sizeof entries_recent[0])},
	{.id = RT_MENU_PROJECT,
     .text = DD_STR("&Project"),
     .entries = entries_project,
     .entry_count = (uint32_t)(sizeof entries_project / sizeof entries_project[0])},
	{.id = RT_MENU_HELP,
     .text = DD_STR("&Help"),
     .entries = entries_help,
     .entry_count = (uint32_t)(sizeof entries_help / sizeof entries_help[0])},
	{.id = RT_MENU_PANE,
     .entries = entries_pane,
     .entry_count = (uint32_t)(sizeof entries_pane / sizeof entries_pane[0])},
	{.id = RT_MENU_FOLDER,
     .text = DD_STR("Open Folder"),
     .entries = entries_folder,
     .entry_count = (uint32_t)(sizeof entries_folder / sizeof entries_folder[0])},
	{.id = RT_MENU_REPOSITORY,
     .text = DD_STR("Repository"),
     .entries = entries_repository,
     .entry_count = (uint32_t)(sizeof entries_repository / sizeof entries_repository[0])},
	{.id = RT_MENU_ZOOM,
     .text = DD_STR("Zoom"),
     .entries = entries_zoom,
     .entry_count = (uint32_t)(sizeof entries_zoom / sizeof entries_zoom[0])},
	{.id = RT_MENU_SIDE,
     .entries = entries_side,
     .entry_count = (uint32_t)(sizeof entries_side / sizeof entries_side[0])},
};

static bool entries_ready;

// Each command entry's table index becomes the command's id, once.
static void ready_entries(void)
{
	if (entries_ready)
	{
		return;
	}
	entries_ready = true;
	static const struct
	{
		ui_menu_entry* entries;
		size_t count;
	} tables[] = {
		{entries_file, sizeof entries_file / sizeof entries_file[0]},
		{entries_edit, sizeof entries_edit / sizeof entries_edit[0]},
		{entries_view, sizeof entries_view / sizeof entries_view[0]},
		{entries_go, sizeof entries_go / sizeof entries_go[0]},
		{entries_review, sizeof entries_review / sizeof entries_review[0]},
		{entries_recent, sizeof entries_recent / sizeof entries_recent[0]},
		{entries_project, sizeof entries_project / sizeof entries_project[0]},
		{entries_help, sizeof entries_help / sizeof entries_help[0]},
		{entries_main, sizeof entries_main / sizeof entries_main[0]},
		{entries_pane, sizeof entries_pane / sizeof entries_pane[0]},
		{entries_side, sizeof entries_side / sizeof entries_side[0]},
		{entries_folder, sizeof entries_folder / sizeof entries_folder[0]},
		{entries_repository, sizeof entries_repository / sizeof entries_repository[0]},
		{entries_zoom, sizeof entries_zoom / sizeof entries_zoom[0]},
	};
	for (size_t m = 0; m < sizeof tables / sizeof tables[0]; ++m)
	{
		for (size_t i = 0; i < tables[m].count; ++i)
		{
			if (tables[m].entries[i].kind == UI_MENU_COMMAND)
			{
				tables[m].entries[i].command = rt_cmd_id(tables[m].entries[i].command);
			}
		}
	}
}

const ui_menu* rt_menu_table(uint32_t* count)
{
	ready_entries();
	*count = (uint32_t)(sizeof menus / sizeof menus[0]);
	return menus;
}

static const ui_menu* menu_of(uint32_t id)
{
	for (size_t m = 0; m < (uint32_t)(sizeof menus / sizeof menus[0]); ++m)
	{
		if (menus[m].id == id)
		{
			return &menus[m];
		}
	}
	return NULL;
}

// ---- Text ------------------------------------------------------------------------------------------------------------

static rt_doc* active_doc(void)
{
	return rt_docs_active(&rt_state()->docs);
}

static dd_string active_path(void)
{
	rt_doc* doc = active_doc();
	return doc ? rt_doc_path(doc) : (dd_string){0};
}

static bool saved_path(dd_string path)
{
	return path.len > 0 && rt_path_is_usable(path);
}

// The name with each ampersand doubled, so the menu shows it rather than taking it for a mnemonic (ui::escape_mnemonic).
static void escaped_into(char* out, size_t cap, dd_string name)
{
	size_t n = 0;
	for (size_t i = 0; i < name.len && n + 2 < cap; ++i)
	{
		if (name.p[i] == '&')
		{
			out[n++] = '&';
		}
		out[n++] = (char)name.p[i];
	}
	out[n] = '\0';
}

// The name without its mnemonic marks: each && is one &, and a lone & is none (the menu's own text rules).
static dd_string stripped(dd_arena* arena, dd_string text)
{
	uint8_t* out = dd_arena_alloc(arena, text.len + 1, 1);
	if (!out)
	{
		return (dd_string){0};
	}
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] != '&')
		{
			out[n++] = text.p[i];
		}
		else if (i + 1 < text.len && text.p[i + 1] == '&')
		{
			out[n++] = '&';
			++i;
		}
	}
	return (dd_string){out, n};
}

// "a: b" in the arena.
static dd_string joined(dd_arena* arena, dd_string a, dd_string b)
{
	uint8_t* out = dd_arena_alloc(arena, a.len + b.len + 3, 1);
	if (!out)
	{
		return (dd_string){0};
	}
	memcpy(out, a.p, a.len);
	memcpy(out + a.len, ": ", 2);
	memcpy(out + a.len + 2, b.p, b.len);
	return (dd_string){out, a.len + b.len + 2};
}

// What Open Recent shows for a file: its path from the workspace folder where it lies in one (app_commands.cpp).
static dd_string relative_to_root(dd_string root, dd_string path)
{
	if (root.len == 0 || path.len <= root.len || !rt_path_contains(root, path))
	{
		return path;
	}
	const size_t skip = root.len + (rt_path_is_separator(root.p[root.len - 1]) ? 0 : 1);
	return (dd_string){path.p + skip, path.len - skip};
}

// ---- Rows ------------------------------------------------------------------------------------------------------------

static void rule(ui_reply* reply)
{
	const ui_choice choice = {.flags = UI_CHOICE_SEPARATOR};
	(void)ui_reply_choice(reply, &choice);
}

// A row of the menus' own.
static void own(ui_reply* reply, uint32_t id, uint64_t item, dd_string text, uint32_t icon, uint32_t flags)
{
	const ui_choice choice = {.text = text, .item = item, .command = id, .icon = icon, .flags = flags};
	(void)ui_reply_choice(reply, &choice);
}

// A row that says there is nothing: never chosen.
static void nothing(ui_reply* reply, dd_string text)
{
	own(reply, 0, 0, text, 0, UI_CHOICE_DISABLED);
}

// The table's row for a command, worded, iconed and keyed as its static rows are; text, when given, rewords it.
static void command_row(ui_reply* reply, uint32_t index, dd_string text, uint32_t icon)
{
	size_t count = 0;
	const ui_command* rows = rt_cmd_table(&count);
	if (index >= count)
	{
		return;
	}
	uint8_t keys[RT_MENU_KEYS];
	ui_choice choice = {0};
	choice.text = text.len > 0 ? text : rows[index].text;
	choice.detail = ui_command_keys_text(&rows[index], (dd_slice_u8){keys, sizeof keys});
	choice.command = rows[index].id;
	choice.icon = icon != 0 ? icon : rows[index].icon;
	choice.flags = rt_cmd_enabled(index) ? 0 : UI_CHOICE_DISABLED;
	(void)ui_reply_choice(reply, &choice);
}

static void command(ui_reply* reply, uint32_t index)
{
	command_row(reply, index, (dd_string){0}, 0);
}

// ---- Open Recent -----------------------------------------------------------------------------------------------------

// The folders and files Open Recent lists, as the row that is chosen refers to them.
typedef struct rt_menu_recent
{
	dd_string path;
	bool folder;
} rt_menu_recent;

// The folders and files Open Recent lists, in its order (app_commands.cpp build_recent_menu): the folders opened before,
// without the workspace (eight at most), then the files, without the document on screen (ten at most). A chosen row reads
// the same list, so its place is the same in both.
static size_t recent_entries(rt_menu_recent* out, size_t cap)
{
	rt_session* session = &rt_state()->session;
	const dd_string root = rt_flow_root();
	const dd_string active = active_path();
	size_t count = 0;
	size_t folders = 0;
	for (size_t i = 0; i < session->recent_folders.count && folders < RT_RECENT_FOLDERS && count < cap; ++i)
	{
		const dd_string folder = rt_text_list_get(&session->recent_folders, i);
		if (folder.len == 0 || (root.len > 0 && rt_path_compare(folder, root) == 0))
		{
			continue;
		}
		out[count++] = (rt_menu_recent){folder, true};
		++folders;
	}
	size_t files = 0;
	for (size_t i = 0; i < session->recent_files.count && files < RT_RECENT_FILES_SHOWN && count < cap; ++i)
	{
		const dd_string file = rt_text_list_get(&session->recent_files, i);
		if (file.len == 0 || rt_path_compare(file, active) == 0)
		{
			continue;
		}
		out[count++] = (rt_menu_recent){file, false};
		++files;
	}
	return count;
}

// Open Recent's rows: the folders and files, a rule between them (build_recent_menu).
static void answer_recent(ui_reply* reply)
{
	rt_menu_recent entries[RT_MENU_RECENT_ROWS];
	const size_t count = recent_entries(entries, RT_MENU_RECENT_ROWS);
	const dd_string root = rt_flow_root();
	size_t folder_number = 0;
	bool wrote_folder = false;
	for (size_t i = 0; i < count; ++i)
	{
		char name[RT_MENU_NAME];
		char label[RT_MENU_NAME + 16];
		uint32_t icon = RT_ICON_DOCUMENT;
		if (entries[i].folder)
		{
			escaped_into(name, sizeof name, entries[i].path);
			(void)snprintf(label, sizeof label, "&%zu %s", ++folder_number, name);
			icon = RT_ICON_FOLDER;
			wrote_folder = true;
		}
		else
		{
			if (wrote_folder)
			{
				rule(reply);
				wrote_folder = false;
			}
			escaped_into(name, sizeof name, relative_to_root(root, entries[i].path));
			(void)snprintf(label, sizeof label, "%s", name);
		}
		own(reply, RT_MENU_CMD_RECENT, i, dd_string_cstr(label), icon, 0);
	}
	if (count == 0)
	{
		nothing(reply, (dd_string)DD_STR("(Nothing opened before)"));
	}
}

static void open_recent(uint64_t index)
{
	rt_menu_recent entries[RT_MENU_RECENT_ROWS];
	const size_t count = recent_entries(entries, RT_MENU_RECENT_ROWS);
	if (index >= count)
	{
		return;
	}
	if (entries[index].folder)
	{
		(void)rt_flow_open_folder(entries[index].path);
	}
	else
	{
		(void)rt_flow_open_path(entries[index].path, 0, 0);
	}
}

// ---- Projects --------------------------------------------------------------------------------------------------------

// One project's rows: its run, build, test and console, then editing its run command and showing it in Files.
static void project_rows(ui_reply* reply, size_t index, const rt_project* project)
{
	const uint64_t base = (uint64_t)index * RT_MENU_PROJECT_STRIDE;
	own(reply, RT_MENU_CMD_PROJECT, base + RT_MENU_OP_RUN, (dd_string)DD_STR("&Run"), RT_ICON_RUN,
	    project->commands[RT_PROJECT_RUN].len == 0 ? UI_CHOICE_DISABLED : 0);
	own(reply, RT_MENU_CMD_PROJECT, base + RT_MENU_OP_BUILD, (dd_string)DD_STR("&Build"), RT_ICON_BUILD,
	    project->commands[RT_PROJECT_BUILD].len == 0 ? UI_CHOICE_DISABLED : 0);
	own(reply, RT_MENU_CMD_PROJECT, base + RT_MENU_OP_TEST, (dd_string)DD_STR("&Test"), RT_ICON_TEST,
	    project->commands[RT_PROJECT_TEST].len == 0 ? UI_CHOICE_DISABLED : 0);
	own(reply, RT_MENU_CMD_PROJECT, base + RT_MENU_OP_CONSOLE, (dd_string)DD_STR("Open &Console"), RT_ICON_CONSOLE, 0);
	own(reply, RT_MENU_CMD_PROJECT, base + RT_MENU_OP_EDIT, (dd_string)DD_STR("&Edit Run Command..."), RT_ICON_RENAME,
	    0);
	own(reply, RT_MENU_CMD_PROJECT, base + RT_MENU_OP_SHOW, (dd_string)DD_STR("Show in &Files"), RT_ICON_FOLDER, 0);
}

// Each project the folder holds, under its heading "name (kind)", followed by its rows. The C++ gives each project a
// submenu; a dynamic section's rows cannot open one, so the project's rows follow its heading.
static void answer_projects(ui_reply* reply)
{
	const size_t count = rt_projects_count();
	if (count == 0)
	{
		nothing(reply, (dd_string)DD_STR("(No project found in this folder)"));
		return;
	}
	for (size_t i = 0; i < count && i < RT_MENU_PROJECTS; ++i)
	{
		rt_project project = {0};
		if (!rt_projects_at(i, &project))
		{
			continue;
		}
		if (i > 0)
		{
			rule(reply);
		}
		char name[RT_MENU_NAME];
		char label[RT_MENU_NAME + 64];
		escaped_into(name, sizeof name, project.name);
		const dd_string kind = rt_projects_kind_name(project.kind);
		(void)snprintf(label, sizeof label, "%s (%.*s)", name, (int)kind.len, (const char*)kind.p);
		own(reply, 0, 0, dd_string_cstr(label), RT_ICON_CONSOLE, UI_CHOICE_HEADING);
		project_rows(reply, i, &project);
	}
}

// A project's row that was chosen: the project runs its action, its run command is edited, or the Files tree shows it.
static void project_op(uint64_t item)
{
	const size_t index = (size_t)(item / RT_MENU_PROJECT_STRIDE);
	const uint32_t op = (uint32_t)(item % RT_MENU_PROJECT_STRIDE);
	rt_project project = {0};
	if (index >= rt_projects_count() || !rt_projects_at(index, &project))
	{
		return;
	}
	if (op <= RT_MENU_OP_TEST)
	{
		(void)rt_projview_run(index, (rt_project_action)op);
	}
	else if (op == RT_MENU_OP_EDIT)
	{
		(void)rt_address_open_entry(RT_ENTRY_RUN_COMMAND, project.name, project.commands[RT_PROJECT_RUN], 0, index,
		                            project.commands[RT_PROJECT_RUN]);
	}
	else if (op == RT_MENU_OP_SHOW)
	{
		if (rt_state()->flow.mode.search) rt_flow_set_search(false);
		rt_sidebar_select(RT_TAB_FILES);
		rt_tree_select_path(project.folder);
	}
}

// ---- The right-click menu --------------------------------------------------------------------------------------------

// The right-click menu of a view (app_views.cpp). A view that cannot be edited offers its copy and selection; one that is
// read with links navigating offers Navigate's rows; an edited one offers the editing rows. The name under the caret is the
// one a declaration and references are looked up for.
static void answer_pane(ui_reply* reply)
{
	const rt_view_content view = rt_state()->chrome.menu.view;
	rt_doc* doc = active_doc();
	const bool editable = rt_docview_editable();
	const bool navigating = rt_state()->settings.navigate;
	const bool saved = doc && saved_path(rt_doc_path(doc));
	const bool reading = view == RT_VIEW_MARKDOWN || view == RT_VIEW_CSV;
	const bool cpp = doc && rt_code_language_of(rt_doc_path(doc)) == RT_LANG_CPP;
	const bool changes = rt_state()->changes.shown;
	dd_string word = {0};
	const bool has_word = cpp && rt_docview_name_at_caret(&word);
	const dd_string edit_text = (dd_string)DD_STR("&Edit the Text");

	if (!doc || (!editable && !navigating))
	{
		command(reply, RT_CMD_EDIT_COPY);
		rule(reply);
		command(reply, RT_CMD_EDIT_SELECT_ALL);
		if (doc && reading)
		{
			rule(reply);
			own(reply, RT_MENU_CMD_EDIT_TEXT, 0, edit_text, RT_ICON_EDIT, 0);
		}
		return;
	}
	if (navigating)
	{
		if (cpp)
		{
			if (has_word)
			{
				command(reply, RT_CMD_NAV_GO_TO_DEFINITION);
				command_row(reply, RT_CMD_NAV_GO_TO_DEFINITION, (dd_string)DD_STR("Go to De&claration"),
				            RT_ICON_SYMBOL);
				command(reply, RT_CMD_NAV_FIND_REFERENCES);
			}
			command(reply, RT_CMD_NAV_SWITCH_HEADER_SOURCE);
			command(reply, RT_CMD_NAV_GO_TO_TEST);
			rule(reply);
		}
		command(reply, RT_CMD_EDIT_COPY);
		command(reply, RT_CMD_EDIT_SELECT_ALL);
		command(reply, RT_CMD_EDIT_FIND);
		if (saved)
		{
			command(reply, RT_CMD_REVIEW_ADD_NOTE);
			if (changes)
			{
				command(reply, RT_CMD_GIT_SHOW_CHANGES);
			}
		}
		rule(reply);
		own(reply, RT_MENU_CMD_EDIT_TEXT, 0, edit_text, RT_ICON_EDIT, 0);
		if (saved)
		{
			rule(reply);
			command(reply, RT_CMD_FILE_COPY_PATH);
			command(reply, RT_CMD_FILE_COPY_RELATIVE_PATH);
			command(reply, RT_CMD_FILE_REVEAL);
		}
		return;
	}
	command(reply, RT_CMD_EDIT_CUT);
	command(reply, RT_CMD_EDIT_COPY);
	command(reply, RT_CMD_EDIT_PASTE);
	rule(reply);
	command(reply, RT_CMD_EDIT_UNDO);
	command(reply, RT_CMD_EDIT_REDO);
	rule(reply);
	command(reply, RT_CMD_EDIT_DELETE);
	command(reply, RT_CMD_EDIT_SELECT_ALL);
	command(reply, RT_CMD_EDIT_FIND);
	if (has_word)
	{
		rule(reply);
		command(reply, RT_CMD_NAV_GO_TO_DEFINITION);
		command(reply, RT_CMD_NAV_FIND_REFERENCES);
		command(reply, RT_CMD_NAV_SWITCH_HEADER_SOURCE);
		command(reply, RT_CMD_NAV_GO_TO_TEST);
		command(reply, RT_CMD_EDIT_FORMAT_DOCUMENT);
		command(reply, RT_CMD_REVIEW_ADD_NOTE);
	}
	if (saved)
	{
		rule(reply);
		if (changes)
		{
			command(reply, RT_CMD_GIT_SHOW_CHANGES);
		}
		command(reply, RT_CMD_FILE_COPY_PATH);
		command(reply, RT_CMD_FILE_COPY_RELATIVE_PATH);
		command(reply, RT_CMD_FILE_REVEAL);
	}
}

// ---- The sidebar's right-click menus ---------------------------------------------------------------------------------

static void side_row(ui_reply* reply, rt_side_op op, dd_string text, uint32_t icon, bool enabled)
{
	own(reply, RT_MENU_CMD_SIDE, (uint64_t)op, text, icon, enabled ? 0 : UI_CHOICE_DISABLED);
}

// The reveal row's words, as its command has them on this system ("Show in Explorer", "Reveal in Finder", ...).
static dd_string reveal_text(void)
{
	size_t count = 0;
	const ui_command* rows = rt_cmd_table(&count);
	return RT_CMD_FILE_REVEAL < count ? rows[RT_CMD_FILE_REVEAL].text : (dd_string)DD_STR("&Reveal");
}

// The files tree's (view_list_files.h context_commands): what the tree's commands do to the row, then the folder's.
static void answer_side_files(ui_reply* reply)
{
	command_row(reply, RT_CMD_FILE_NEW, (dd_string)DD_STR("New &File"), RT_ICON_NEW_FILE);
	command(reply, RT_CMD_FILE_NEW_FOLDER);
	rule(reply);
	command(reply, RT_CMD_GIT_SHOW_CHANGES);
	command(reply, RT_CMD_FILE_REVEAL);
	command(reply, RT_CMD_FILE_COPY_PATH);
	command(reply, RT_CMD_FILE_COPY_RELATIVE_PATH);
	rule(reply);
	command(reply, RT_CMD_FILE_RENAME);
	command(reply, RT_CMD_EDIT_DELETE);
	rule(reply);
	side_row(reply, RT_SIDE_OP_COLLAPSE_FOLDERS, (dd_string)DD_STR("Co&llapse Folders"), 0, true);
	command(reply, RT_CMD_VIEW_REFRESH_FOLDER);
	command(reply, RT_CMD_FILE_OPEN_FOLDER);
}

// The search results' (view_list_search.h): the record's copy, its toggle or opening and its reveal, then the results'.
static void answer_side_results(ui_reply* reply, uint64_t item)
{
	const bool any = rt_search_count() > 0;
	if (item != 0 && rt_searchview_path_of(item).len > 0)
	{
		const bool group = rt_searchview_is_group(item);
		side_row(reply, RT_SIDE_OP_COPY, group ? (dd_string)DD_STR("Copy &Path") : (dd_string)DD_STR("Copy &Location"),
		         RT_ICON_COPY, true);
		rule(reply);
		if (group)
		{
			side_row(reply, RT_SIDE_OP_TOGGLE,
			         rt_searchview_expanded(item) ? (dd_string)DD_STR("&Collapse") : (dd_string)DD_STR("&Expand"), 0,
			         true);
		}
		else
		{
			side_row(reply, RT_SIDE_OP_OPEN, (dd_string)DD_STR("&Open Result"), RT_ICON_OPEN_FILE, true);
		}
		side_row(reply, RT_SIDE_OP_REVEAL, reveal_text(), RT_ICON_REVEAL, true);
		rule(reply);
	}
	command_row(reply, RT_CMD_VIEW_NEXT_RESULT, (dd_string)DD_STR("&Next Result"), 0);
	command_row(reply, RT_CMD_VIEW_PREV_RESULT, (dd_string)DD_STR("Pre&vious Result"), 0);
	rule(reply);
	side_row(reply, RT_SIDE_OP_COLLAPSE_ALL, (dd_string)DD_STR("Collapse &All"), 0, any);
	side_row(reply, RT_SIDE_OP_EXPAND_ALL, (dd_string)DD_STR("E&xpand All"), 0, any);
	side_row(reply, RT_SIDE_OP_REFRESH_SEARCH, (dd_string)DD_STR("&Refresh Search"), RT_ICON_REFRESH, true);
	command_row(reply, RT_CMD_EDIT_SEARCH_FILES, (dd_string)DD_STR("Close &Search"), 0);
}

// The Review queue's (view_list_changes.h): the file's changes, editor, reviewed mark, reveal and path, then the review's.
static void answer_side_review(ui_reply* reply, uint64_t item)
{
	if (item != 0 && rt_queue_path_of(item).len > 0)
	{
		side_row(reply, RT_SIDE_OP_SHOW_CHANGES, (dd_string)DD_STR("Show &Changes"), RT_ICON_CHANGES, true);
		side_row(reply, RT_SIDE_OP_OPEN, (dd_string)DD_STR("&Open in Editor"), RT_ICON_DOCUMENT, true);
		side_row(reply, RT_SIDE_OP_TOGGLE_REVIEWED, (dd_string)DD_STR("Toggle &Reviewed"), RT_ICON_REVIEWED, true);
		rule(reply);
		side_row(reply, RT_SIDE_OP_REVEAL, reveal_text(), RT_ICON_REVEAL, true);
		side_row(reply, RT_SIDE_OP_COPY, (dd_string)DD_STR("Copy &Path"), RT_ICON_COPY_PATH, true);
		rule(reply);
	}
	command(reply, RT_CMD_REVIEW_NEXT_FINDING);
	command(reply, RT_CMD_GIT_NEXT_CHANGED_FILE);
	rule(reply);
	command(reply, RT_CMD_REVIEW_COPY_PROMPT);
	command(reply, RT_CMD_REVIEW_CHECKPOINT);
	command(reply, RT_CMD_REVIEW_CLEAR_CHECKPOINT);
	rule(reply);
	command(reply, RT_CMD_GIT_REFRESH);
	command_row(reply, RT_CMD_VIEW_TOGGLE_CHANGES, (dd_string)DD_STR("Close &Review"), 0);
}

static void answer_side(ui_reply* reply)
{
	const rt_menu_state* menu = &rt_state()->chrome.menu;
	switch ((rt_side_id)menu->side)
	{
	case RT_SIDE_FILES:
	{
		size_t index;
		rt_project project;
		if (rt_tree_project_of(menu->item, &index) && rt_projects_at(index, &project))
		{
			project_rows(reply, index, &project);
			rule(reply);
		}
		answer_side_files(reply);
		break;
	}
	case RT_SIDE_RESULTS: answer_side_results(reply, menu->item); break;
	case RT_SIDE_REVIEW: answer_side_review(reply, menu->item); break;
	case RT_SIDE_COLUMN:
	case RT_SIDE_TABS:
	case RT_SIDE_TAB_REVIEW:
	case RT_SIDE_TAB_FILES:
	case RT_SIDE_TAB_SEARCH:
	case RT_SIDE_PAGES:
	case RT_SIDE_FILES_SCROLL:
	case RT_SIDE_RESULTS_SCROLL:
	case RT_SIDE_REVIEW_SCROLL:
	case RT_SIDE_OVERVIEW:
	case RT_SIDE_FILTER:
	case RT_SIDE_FILTER_LABEL:
	case RT_SIDE_FILTER_CLEAR:
	case RT_SIDE_QUERY:
	case RT_SIDE_SEARCH_COUNT:
	case RT_SIDE_REVIEW_SUMMARY: break;
	}
}

// ---- The bar menus ---------------------------------------------------------------------------------------------------

// Open Folder's dynamic rows: the folders opened before - without the workspace, eight at most - then, for an open
// workspace, Copy Path and Refresh Folder. Reveal is not listed: the C platform has no call to show a folder in the file
// browser yet.
static void answer_folders(ui_reply* reply)
{
	rt_session* session = &rt_state()->session;
	const dd_string root = rt_flow_root();
	size_t folders = 0;
	for (size_t i = 0; i < session->recent_folders.count && folders < RT_RECENT_FOLDERS; ++i)
	{
		const dd_string folder = rt_text_list_get(&session->recent_folders, i);
		if (folder.len == 0 || (root.len > 0 && rt_path_compare(folder, root) == 0))
		{
			continue;
		}
		if (folders == 0)
		{
			rule(reply);
		}
		char name[RT_MENU_NAME];
		char label[RT_MENU_NAME + 16];
		escaped_into(name, sizeof name, folder);
		(void)snprintf(label, sizeof label, "&%zu %s", folders + 1, name);
		own(reply, RT_MENU_CMD_FOLDER, i, dd_string_cstr(label), RT_ICON_FOLDER, 0);
		++folders;
	}
	if (root.len == 0)
	{
		return;
	}
	rule(reply);
	own(reply, RT_MENU_CMD_FOLDER_COPY, 0, (dd_string)DD_STR("Copy &Path"), RT_ICON_COPY_PATH, 0);
	command(reply, RT_CMD_VIEW_REFRESH_FOLDER);
}

// The path the status bar's repository is taken from: the document's, else the workspace's.
static dd_string target_path(void)
{
	const dd_string path = active_path();
	return path.len > 0 ? path : rt_flow_root();
}

// Each repository of the workspace with its status after a dash, the one the document is in checked.
static void answer_repositories(ui_reply* reply)
{
	const uint32_t target = rt_workspace_repo_index_of(target_path());
	dd_arena text;
	dd_arena_init_growable(&text, rt_alloc(), 0);
	size_t count = 0;
	rt_repo repo;
	for (size_t i = 0; i < RT_MENU_REPOSITORIES && rt_workspace_repo_at(i, &repo); ++i)
	{
		dd_string status = {0};
		(void)rt_workspace_describe_status(i, &text, &status);
		char name[RT_MENU_NAME];
		char label[RT_MENU_NAME + RT_MENU_STATUS];
		escaped_into(name, sizeof name, repo.name);
		if (status.len > 0)
		{
			(void)snprintf(label, sizeof label, "%s \xE2\x80\x94 %.*s", name, (int)status.len, (const char*)status.p);
		}
		else
		{
			(void)snprintf(label, sizeof label, "%s", name);
		}
		own(reply, RT_MENU_CMD_REPOSITORY, i, dd_string_cstr(label), 0, (uint32_t)i == target ? UI_CHOICE_CHECKED : 0);
		++count;
	}
	dd_arena_free(&text);
	if (count == 0)
	{
		nothing(reply, (dd_string)DD_STR("(No repository in this folder)"));
	}
}

static void open_folder_row(uint64_t index)
{
	const dd_string folder = rt_text_list_get(&rt_state()->session.recent_folders, (size_t)index);
	if (folder.len > 0)
	{
		(void)rt_flow_open_folder(folder);
	}
}

// Copy Path of the workspace folder (app_bars.cpp copy_item_path of the root).
static void copy_root_path(void)
{
	const dd_string root = rt_flow_root();
	if (root.len == 0)
	{
		return;
	}
	pf_clip_data data = {.text = root};
	(void)pf_clipboard_set(&data);
}

static void show_repository(uint64_t index)
{
	rt_repo repo;
	if (rt_workspace_repo_at((size_t)index, &repo))
	{
		rt_tree_select_path(repo.path);
	}
}

// ---- The calls -------------------------------------------------------------------------------------------------------

bool rt_menu_answer(const ui_event* e, ui_reply* reply)
{
	switch ((rt_menu_section)e->in.value)
	{
	case RT_SECTION_RECENT: answer_recent(reply); return true;
	case RT_SECTION_PROJECTS: answer_projects(reply); return true;
	case RT_SECTION_PANE: answer_pane(reply); return true;
	case RT_SECTION_FOLDERS: answer_folders(reply); return true;
	case RT_SECTION_REPOSITORIES: answer_repositories(reply); return true;
	case RT_SECTION_SIDE: answer_side(reply); return true;
	}
	return false;
}

bool rt_menu_command(uint32_t id, uint64_t item)
{
	if (id <= RT_MENU_CMD_BASE || id > RT_MENU_CMD_LAST)
	{
		return false;
	}
	switch ((rt_menu_command_id)id)
	{
	case RT_MENU_CMD_BASE: break;
	case RT_MENU_CMD_RECENT: open_recent(item); break;
	case RT_MENU_CMD_PROJECT: project_op(item); break;
	case RT_MENU_CMD_FOLDER: open_folder_row(item); break;
	case RT_MENU_CMD_FOLDER_COPY: copy_root_path(); break;
	case RT_MENU_CMD_REPOSITORY: show_repository(item); break;
	case RT_MENU_CMD_EDIT_TEXT:
		rt_flow_set_navigating(false);
		rt_flow_invalidate(RT_INVALID_DOCUMENT);
		break;
	case RT_MENU_CMD_DECLARATION: (void)rt_cmd_run(RT_CMD_NAV_GO_TO_DEFINITION); break;
	case RT_MENU_CMD_SIDE:
		rt_sidebar_menu_run((rt_side_op)item, rt_state()->chrome.menu.side, rt_state()->chrome.menu.item);
		break;
	}
	return true;
}

void rt_menu_open_main(void)
{
	ui_view* title = rt_ui_title_view();
	if (!title || !title->window)
	{
		return;
	}
	// The menu hangs from the top right, under the title bar's menu button (build_menu's anchor).
	const ld_pointf at = {title->bounds.width > 300.0f ? title->bounds.width - 300.0f : 0.0f, title->bounds.height};
	(void)ui_menu_show(title, RT_MENU_MAIN, 0, 0, at);
}

void rt_menu_open_context(rt_view_content view, ld_pointf at)
{
	ui_view* docs = rt_ui_docs_view();
	if (!docs || !docs->window)
	{
		return;
	}
	rt_state()->chrome.menu.view = view;
	(void)ui_menu_show(docs, RT_MENU_PANE, 0, 0, at);
}

void rt_menu_open_side(ui_view* view, uint32_t side, uint64_t item, ld_pointf at)
{
	if (!view || !view->window)
	{
		return;
	}
	rt_state()->chrome.menu.side = side;
	rt_state()->chrome.menu.item = item;
	(void)ui_menu_show(view, RT_MENU_SIDE, 0, item, at);
}

// ---- The palette -----------------------------------------------------------------------------------------------------

// The palette walks the main menu as the user sees it: each command once, in its first place, with its submenu's name
// before it ("Edit: Undo"), only the enabled ones, and not Command Palette itself. The dynamic sections hold no command of
// the table but the right-click rows, which the palette never listed.
typedef struct palette_walk
{
	rt_menu_palette_row* out;
	size_t cap;
	size_t count;
	dd_arena* arena;
	bool seen[RT_CMD_COUNT];
} palette_walk;

static void walk_menu(palette_walk* walk, const ui_menu* menu, dd_string prefix, uint32_t depth)
{
	size_t table_count = 0;
	const ui_command* rows = rt_cmd_table(&table_count);
	for (uint32_t i = 0; i < menu->entry_count && depth < 4; ++i)
	{
		const ui_menu_entry* entry = &menu->entries[i];
		if (entry->kind == UI_MENU_SUBMENU)
		{
			const ui_menu* sub = menu_of(entry->menu);
			if (sub)
			{
				walk_menu(walk, sub, stripped(walk->arena, sub->text), depth + 1);
			}
			continue;
		}
		if (entry->kind != UI_MENU_COMMAND)
		{
			continue;
		}
		uint32_t index = 0;
		if (!rt_cmd_index_of(entry->command, &index) || index == RT_CMD_NAV_COMMAND_PALETTE || walk->seen[index] ||
		    !rt_cmd_enabled(index) || (rt_cmd_states()[index] & UI_COMMAND_HIDDEN) != 0 || walk->count >= walk->cap)
		{
			continue;
		}
		walk->seen[index] = true;
		dd_string text = stripped(walk->arena, entry->text.len > 0 ? entry->text : rows[index].text);
		if (prefix.len > 0)
		{
			text = joined(walk->arena, prefix, text);
		}
		walk->out[walk->count++] = (rt_menu_palette_row){index, text, true};
	}
}

size_t rt_menu_palette(rt_menu_palette_row* out, size_t cap, dd_arena* arena)
{
	ready_entries();
	palette_walk walk = {0};
	walk.out = out;
	walk.cap = cap;
	walk.arena = arena;
	walk_menu(&walk, menu_of(RT_MENU_MAIN), (dd_string){0}, 0);
	return walk.count;
}
