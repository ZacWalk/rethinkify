// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The window's chrome (app_bars.cpp), on libdesktop's views: the title bar and the status bar are two views,
// each a constant definition and a block of rt_app.chrome's. The title bar holds the history, Open Folder, the
// breadcrumbs or the address box (a switch between them), the actions, the menu and the caption; the status bar holds the
// repository, the message and the trailing parts. It keeps the message line and the splitter ratios.

#ifndef RT_CHROME_H
#define RT_CHROME_H

#include "rt_base.h"

#include "rt_icons.h"
#include "rt_menu.h"

#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	// The most of the message line that is kept: a longer message is cut.
	RT_CHROME_TEXT = 512,
	// The most breadcrumbs the path shows, and the bytes of the path they keep (a longer path is cut).
	RT_CHROME_CRUMBS = 48,
	RT_CHROME_PATH = 4096,
	// A button's text: a folder's name, a repository's status.
	RT_CHROME_LABEL = 256,
	// The address box's text.
	RT_CHROME_ADDRESS = 1024,
};

// The title bar's controls (ui_def.id).
typedef enum rt_title_id
{
	RT_TITLE_BAR = 1,
	RT_TITLE_NEW_VERSION,
	RT_TITLE_BACK,
	RT_TITLE_FORWARD,
	RT_TITLE_FOLDER,
	RT_TITLE_ADDRESS_SWITCH,
	RT_TITLE_CRUMBS,
	RT_TITLE_ADDRESS,
	RT_TITLE_VIEW,
	RT_TITLE_NAVIGATE,
	RT_TITLE_HISTORY,
	RT_TITLE_MENU,
	RT_TITLE_MINIMISE,
	RT_TITLE_MAXIMISE,
	RT_TITLE_CLOSE,
	RT_TITLE_ICON,
	RT_TITLE_FOLDER_ICON,
	RT_TITLE_COMPACT_VIEW,
} rt_title_id;

// The status bar's controls.
typedef enum rt_status_id
{
	RT_STATUS_BAR = 1,
	RT_STATUS_REPOSITORY,
	RT_STATUS_MESSAGE,
	RT_STATUS_CURSOR,
	RT_STATUS_WRAP,
	RT_STATUS_ZOOM,
	RT_STATUS_NAVIGATE,
	RT_STATUS_EDIT,
	RT_STATUS_MODES,
	RT_STATUS_COMPACT_MODE,
	RT_STATUS_LAYOUTS,
	RT_STATUS_MARKERS,
	RT_STATUS_INLINE,
	RT_STATUS_SIDE_BY_SIDE,
} rt_status_id;

// In order of removal. Widths include any gap lost with the control. A zero compact id means menu access only.
typedef struct rt_bar_part
{
	uint32_t full;
	uint32_t compact;
	int width;
	int compact_width;
	bool available;
} rt_bar_part;

void rt_bar_fit(ui_view* view, float reserved, const rt_bar_part* parts, size_t count);

// The title bar's block: ui_view first, then each control's state and buffers.
typedef struct rt_title_view
{
	ui_view view;
	ui_box_state bar;
	ui_picture_state icon;
	ui_button_state new_version;
	ui_button_state back;
	ui_button_state forward;
	ui_button_state folder;
	ui_button_state folder_icon;
	char folder_text[RT_CHROME_LABEL];
	ui_switch_state address_switch; // 0: the breadcrumbs; 1: the address box (rt_address.c)
	ui_box_state crumb_area;
	ui_breadcrumb_state crumbs;
	char crumb_line[RT_CHROME_PATH];
	ui_crumb_item crumb_items[RT_CHROME_CRUMBS];
	ui_edit_state address;
	char address_text[RT_CHROME_ADDRESS];
	char address_undo[RT_CHROME_ADDRESS];
	ui_tabs_state mode;
	ui_button_state compact_view;
	ui_button_state menu;
	ui_button_state minimise;
	ui_button_state maximise;
	ui_button_state close;
} rt_title_view;

// The status bar's block.
typedef struct rt_status_view
{
	ui_view view;
	ui_box_state bar;
	ui_label_state repository;
	char repository_text[RT_CHROME_LABEL];
	ui_label_state message;
	char message_text[RT_CHROME_TEXT];
	ui_button_state cursor;
	char cursor_text[32];
	ui_button_state wrap;
	ui_box_state layouts;
	ui_button_state markers;
	ui_button_state inline_diff;
	ui_button_state side_by_side;
	ui_button_state zoom;
	char zoom_text[16];
	ui_button_state navigate;
	ui_button_state edit;
	ui_box_state modes;
	ui_button_state compact_mode;
} rt_status_view;

// The chrome's state (rt_app.chrome): the two views, the message line, the menus open over the window, and the paths
// the breadcrumbs name.
typedef struct rt_chrome_state
{
	rt_title_view title;
	rt_status_view status;
	char message[RT_CHROME_TEXT];
	size_t message_length;
	rt_menu_state menu;
	bool review_split_shown; // the Review queue is the sidebar, so its ratio applies
	// The breadcrumbs of the last sync: part i is the first crumb_end[i] bytes of crumb_path, a copy of the document's
	// path (of the workspace's when there is none). A part that is the document's own path opens the symbols.
	size_t crumb_count;
	size_t crumb_end[RT_CHROME_CRUMBS];
	char crumb_path[RT_CHROME_PATH];
	size_t crumb_path_length;
	bool crumb_document; // a document is open: its path is the last part's, which opens the symbols
	bool crumb_symbol;   // the last part is the symbol at the caret
} rt_chrome_state;

// The two views' callbacks, which rt_ui_open shows in the title and status slots.
uint32_t rt_chrome_title_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);
uint32_t rt_chrome_status_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

// Sets each view's definition into its block; called once before the views are shown.
void rt_chrome_init(void);

// Writes the title bar's block from the state (the history, the folder, the breadcrumbs, the counts), and the status
// bar's (the repository, the message, the cursor, the zoom, the mode), and tells ui. Called by rt_ui_sync.
void rt_chrome_sync_title(void);
void rt_chrome_sync_status(void);

// The split ratio the sidebar or the Review queue is laid out with: Splitter/PanelRatio, or Splitter/ReviewRatio when review.
double rt_chrome_split_ratio(bool review);

// Sets the same ratio, clamped to 0.05..0.95 as the settings are.
void rt_chrome_set_split_ratio(bool review, double ratio);

// The message line the status bar shows until the next one (what the application has to say).
void rt_chrome_set_message(dd_string text);

// The message line's text, as the status bar shows it (what the flow and the agent read).
dd_string rt_chrome_message(void);

#endif
