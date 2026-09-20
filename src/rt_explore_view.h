// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the F4 view (view_explore.cpp): the five lenses, their tabs and options, the canvas over rt_explore_model's
// treemap, graphs, DSM, hotspots and trends, the timeline list, and zoom.

#ifndef RT_EXPLORE_VIEW_H
#define RT_EXPLORE_VIEW_H

#include "rt_base.h"

#include "rt_explore.h"

#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stdint.h>

// The Explore view's controls (ui_def.id).
typedef enum rt_explore_id
{
	RT_EXPLORE_COLUMN = 1,
	RT_EXPLORE_TOPBAR,
	RT_EXPLORE_LENSES,
	RT_EXPLORE_TAB_MAP,
	RT_EXPLORE_TAB_CHANGES,
	RT_EXPLORE_TAB_DEPS,
	RT_EXPLORE_TAB_HOTSPOTS,
	RT_EXPLORE_TAB_TRENDS,
	RT_EXPLORE_OPTIONS,
	RT_EXPLORE_COLORS,
	RT_EXPLORE_COL_LANG,
	RT_EXPLORE_COL_HEAT,
	RT_EXPLORE_COL_HEALTH,
	RT_EXPLORE_COL_GIT,
	RT_EXPLORE_COL_FINDINGS,
	RT_EXPLORE_CHANGES_MODE,
	RT_EXPLORE_CHG_GRAPH,
	RT_EXPLORE_CHG_MAP,
	RT_EXPLORE_DEP_SCOPES,
	RT_EXPLORE_DEP_INC,
	RT_EXPLORE_DEP_FILE,
	RT_EXPLORE_DEP_REPOS,
	RT_EXPLORE_DEP_TARGETS,
	RT_EXPLORE_DEP_DSM,
	RT_EXPLORE_UP,
	RT_EXPLORE_TIMELINE_BTN,
	RT_EXPLORE_BRIEFING,
	RT_EXPLORE_BODY,
	RT_EXPLORE_CANVAS,
	RT_EXPLORE_TIMELINE,
	RT_EXPLORE_FOOTER_ROW,
	RT_EXPLORE_FOOTER,
	RT_EXPLORE_LEGEND,
	RT_EXPLORE_LENS_PICKER,
	RT_EXPLORE_OPTION_PICKER,
	RT_EXPLORE_SPACE,
	RT_EXPLORE_TIMELINE_ICON,
} rt_explore_id;

enum
{
	RT_EXPLORE_TEXT_MAX = 512,
};

// A row of the timeline list on the right of Map and Hotspots.
typedef struct rt_explore_tl_record
{
	uint64_t key;
	dd_string title;
	dd_string badge;
	uint8_t state;
	uint8_t reserved[7];
} rt_explore_tl_record;

typedef struct rt_explore_choice
{
	uint32_t key;
	dd_string title;
} rt_explore_choice;

// The Explore view's block: ui_view first, then each control's state and buffers.
typedef struct rt_explore_view_block
{
	ui_view view;
	ui_box_state column;
	ui_box_state topbar;
	ui_tabs_state lenses;
	ui_dropdown_state lens_picker;
	ui_dropdown_state option_picker;
	rt_explore_choice lens_choices[5];
	rt_explore_choice option_choices[5];
	ui_spacer_state space;
	ui_switch_state options;
	ui_tabs_state colors;
	ui_tabs_state changes_mode;
	ui_tabs_state dep_scopes;
	ui_button_state up;
	ui_button_state timeline_btn;
	ui_button_state timeline_icon;
	ui_label_state briefing;
	char briefing_text[RT_EXPLORE_TEXT_MAX];
	ui_box_state body;
	ui_canvas_state canvas;
	ui_list_state timeline;
	ui_box_state footer_row;
	ui_label_state footer;
	char footer_text[RT_EXPLORE_TEXT_MAX];
	ui_label_state legend;
	char legend_text[RT_EXPLORE_TEXT_MAX];
} rt_explore_view_block;

// Sets the view's definition into its block; called once before the view is shown.
void rt_explore_view_init(void);

// The Explore view's ui_view header, to show in RT_SLOT_DOCS.
ui_view* rt_explore_view_view(void);

// The view's callback.
uint32_t rt_explore_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

// Writes the block, lays out the timeline and marks the canvas dirty when bits name RT_INVALID_EXPLORE or RT_INVALID_ALL.
void rt_explore_view_sync(uint32_t bits);
void rt_explore_view_model_changed(void);

// In Changes lens: false = Causal Impact Graph, true = Change-Lit Map.
void rt_explore_view_set_changes_as_map(bool as_map);
bool rt_explore_view_changes_as_map(void);

// Treemap zoom: into a folder node, up to its parent, or by relative path.
void rt_explore_view_zoom_to(uint32_t node);
void rt_explore_view_zoom_out(void);
dd_string rt_explore_view_zoom_folder(void);
void rt_explore_view_zoom_to_folder(dd_string folder);

// Whether the Timeline list beside Map and Hotspots is shown.
void rt_explore_view_set_timeline_shown(bool shown);
bool rt_explore_view_timeline_shown(void);

// The status/footer text of the current hover or model summary.
dd_string rt_explore_view_status_text(void);

// Frees the view's internal scratch arenas.
void rt_explore_view_free(void);

#endif
