// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the menus, as the application's static ui_menu table: the main menu (build_menu, Settings and More) with its
// submenus, the bar menus the title and status bars' menu buttons drop (Open Folder's, the repository's, the zoom's) and
// the right-click menu of the documents. The rows that change with the state - Open Recent, Project, the right-click
// rows, the folders and the repositories - are UI_MENU_DYNAMIC sections the view answers UI_Q_MENU for (rt_menu_answer);
// a static row is its command's, so choosing it runs the command. The rows of the menus' own carry RT_MENU_CMD_* ids,
// which rt_menu_command runs.

#ifndef RT_MENU_H
#define RT_MENU_H

#include "rt_base.h"

#include "rt_flow.h"

#include "libdesktop/ui/command.h"
#include "libdesktop/ui/event.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The menus of the table, by id (ui_menu.id, ui_menu_show's menu, a menu button's group).
typedef enum rt_menu_id
{
	RT_MENU_MAIN = 1,
	RT_MENU_FILE,
	RT_MENU_EDIT,
	RT_MENU_VIEW,
	RT_MENU_GO,
	RT_MENU_REVIEW,
	RT_MENU_RECENT,
	RT_MENU_PROJECT,
	RT_MENU_HELP,
	RT_MENU_PANE,       // the right-click menu of the documents
	RT_MENU_FOLDER,     // Open Folder's menu, from the title bar
	RT_MENU_REPOSITORY, // the repository's menu, from the status bar
	RT_MENU_ZOOM,       // the zoom's menu, from the status bar
	RT_MENU_SIDE,       // the right-click menu of the sidebar's lists
	RT_MENU_LAST = RT_MENU_SIDE,
} rt_menu_id;

// The dynamic sections (UI_MENU_DYNAMIC's command, UI_Q_MENU's in.value).
typedef enum rt_menu_section
{
	RT_SECTION_RECENT = 1,
	RT_SECTION_PROJECTS,
	RT_SECTION_PANE,
	RT_SECTION_FOLDERS,
	RT_SECTION_REPOSITORIES,
	RT_SECTION_SIDE,
} rt_menu_section;

// The ids of the menus' own rows, above the command table's: each carries its row's place as the event's item.
typedef enum rt_menu_command_id
{
	RT_MENU_CMD_BASE = 1000,
	RT_MENU_CMD_RECENT = RT_MENU_CMD_BASE + 1,  // item: the row's place in Open Recent
	RT_MENU_CMD_PROJECT = RT_MENU_CMD_BASE + 2, // item: RT_MENU_PROJECT_STRIDE * the project's place + its operation
	RT_MENU_CMD_FOLDER = RT_MENU_CMD_BASE + 3,  // item: the folder's place in the recent folders
	RT_MENU_CMD_FOLDER_COPY = RT_MENU_CMD_BASE + 4,
	RT_MENU_CMD_REPOSITORY = RT_MENU_CMD_BASE + 5, // item: the repository's index
	RT_MENU_CMD_EDIT_TEXT = RT_MENU_CMD_BASE + 6,
	RT_MENU_CMD_DECLARATION = RT_MENU_CMD_BASE + 7,
	RT_MENU_CMD_SIDE = RT_MENU_CMD_BASE + 8, // item: the rt_side_op, on the record the menu was opened for
	RT_MENU_CMD_LAST = RT_MENU_CMD_SIDE,
} rt_menu_command_id;

enum
{
	RT_MENU_PROJECT_STRIDE = 8,
};

// What the right-click menu was opened on (rt_app.chrome.menu): the documents' content, or the sidebar's list (an
// rt_side_id) and the key of its record, 0 for none.
typedef struct rt_menu_state
{
	rt_view_content view;
	uint32_t side;
	uint64_t item;
} rt_menu_state;

// The menu table (ui_app_def.menus), and its length. Static data.
const ui_menu* rt_menu_table(uint32_t* count);

// Answers UI_Q_MENU for a dynamic section: the rows it shows now. False when the section is none of the menus'.
bool rt_menu_answer(const ui_event* e, ui_reply* reply);

// Runs a row of the menus' own (RT_MENU_CMD_*) with its item. False when id is none of theirs.
bool rt_menu_command(uint32_t id, uint64_t item);

// Opens the main menu from the title bar's menu button (App Menu, Alt+F).
void rt_menu_open_main(void);

// Opens the right-click menu of the documents for view at a point in the documents view's dips.
void rt_menu_open_context(rt_view_content view, ld_pointf at);

// Opens the right-click menu of the sidebar's list side (an rt_side_id) for its record item (0: none), at a point in
// view's dips.
void rt_menu_open_side(ui_view* view, uint32_t side, uint64_t item, ld_pointf at);

// One command as the palette lists it: its table index, and the text it shows, a submenu's name before the command's own
// ("Edit: Undo"). The text lies in the arena the palette is made in.
typedef struct rt_menu_palette_row
{
	uint32_t command;
	dd_string text;
	bool enabled;
} rt_menu_palette_row;

// The palette's rows: every command the menus offer that is visible and enabled now, in build_menu's order, each once (at
// its first place), without Command Palette itself. Written to out up to cap; the text is copied into arena. Returns the
// number.
size_t rt_menu_palette(rt_menu_palette_row* out, size_t cap, dd_arena* arena);

#endif
