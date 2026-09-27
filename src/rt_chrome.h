// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The window's chrome (app_bars.cpp), on libdesktop's views: the title bar and the status bar are two views,
// each a constant definition and a block of rt_app.chrome's. The title bar holds the history, the address box, the
// changed files, the menu and the caption, with bar left free on both sides to drag the window by; the status bar holds
// the folder, the repository, the message and the trailing parts. It keeps the message line and the splitter ratios.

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
	RT_TITLE_UP,
	RT_TITLE_ADDRESS,
	RT_TITLE_CHANGED_GROUP,
	RT_TITLE_PREVIOUS_CHANGED,
	RT_TITLE_CHANGED,
	RT_TITLE_NEXT_CHANGED,
	RT_TITLE_VIEW,
	RT_TITLE_CODE,
	RT_TITLE_HISTORY,
	RT_TITLE_MENU,
	RT_TITLE_MINIMISE,
	RT_TITLE_MAXIMISE,
	RT_TITLE_CLOSE,
	RT_TITLE_ICON,
	RT_TITLE_COMPACT_VIEW,
} rt_title_id;

// The status bar's controls.
typedef enum rt_status_id
{
	RT_STATUS_BAR = 1,
	RT_STATUS_FOLDER,
	RT_STATUS_REPOSITORY,
	RT_STATUS_MESSAGE,
	RT_STATUS_CURSOR,
	RT_STATUS_ZOOM,
	RT_STATUS_READ,
	RT_STATUS_EDIT,
	RT_STATUS_MODES,
	RT_STATUS_COMPACT_MODE,
	RT_STATUS_CHANGES,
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

// Shows the parts that fit the view, and answers the width that what is shown needs.
float rt_bar_fit(ui_view* view, float reserved, const rt_bar_part* parts, size_t count);

// The title bar's block: ui_view first, then each control's state and buffers.
typedef struct rt_title_view
{
	ui_view view;
	ui_box_state bar;
	ui_picture_state icon;
	ui_button_state new_version;
	ui_button_state back;
	ui_button_state forward;
	ui_button_state up;
	ui_edit_state address;
	char address_text[RT_CHROME_ADDRESS];
	char address_undo[RT_CHROME_ADDRESS];
	ui_box_state changed_group;
	ui_button_state previous_changed;
	ui_label_state changed;
	char changed_text[32];
	ui_button_state next_changed;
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
	ui_button_state folder;
	char folder_text[RT_CHROME_LABEL];
	ui_label_state repository;
	char repository_text[RT_CHROME_LABEL];
	ui_label_state message;
	char message_text[RT_CHROME_TEXT];
	ui_button_state cursor;
	char cursor_text[32];
	ui_button_state changes;
	char changes_text[32];
	ui_button_state zoom;
	char zoom_text[16];
	ui_button_state read;
	ui_button_state edit;
	ui_box_state modes;
	ui_button_state compact_mode;
} rt_status_view;

// The chrome's state (rt_app.chrome): the two views, the message line, and the menus open over the window.
typedef struct rt_chrome_state
{
	rt_title_view title;
	rt_status_view status;
	char message[RT_CHROME_TEXT];
	size_t message_length;
	rt_menu_state menu;
	bool review_split_shown; // the Review queue is the sidebar, so its ratio applies
} rt_chrome_state;

// The two views' callbacks, which rt_ui_open shows in the title and status slots.
uint32_t rt_chrome_title_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);
uint32_t rt_chrome_status_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

// Sets each view's definition into its block; called once before the views are shown.
void rt_chrome_init(void);

// What the address box shows while it is closed, in out: the document's path from the workspace's own folder on, its
// whole path when it lies outside the workspace, and the workspace's folder when there is no document.
dd_string rt_chrome_place(char* out, size_t cap);

// Writes the title bar's block from the state (the path, the changed files), and the status bar's (the folder, the
// repository, the message, the cursor, the zoom, the mode), and tells ui. Called by rt_ui_sync.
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
