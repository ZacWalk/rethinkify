// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Rethinkify's colours - one neutral grey for every bar, panel and field, one blue for what has the keyboard and
// what a click follows, and the review's three levels of finding and the changed-line green. The values are palette.h's,
// as 0xAABBGGRR colours (ui_color), so the window draws what the C++ window drew.

#ifndef RT_PALETTE_H
#define RT_PALETTE_H

#include "rt_base.h"

#include "libdesktop/ui/types.h"

#include <stdint.h>

// An opaque colour from 8-bit channels: alpha is 255. The tables write theirs as 0xAABBGGRR constants.
static inline ui_color rt_rgb(uint8_t r, uint8_t g, uint8_t b)
{
	return (ui_color)(UINT32_C(0xFF000000) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r);
}

typedef struct rt_scheme
{
	ui_color frame;  // the title bar, the status bar, the sidebar's tabs and the panels' headers
	ui_color panel;  // the sidebar's lists and the minimap's track
	ui_color canvas; // the editor, a file's changes and Explore
	ui_color field;  // the address box, edit boxes and what drops down from them
	ui_color menu;
	ui_color hairline;       // the lines between regions
	ui_color hover;          // a row or button under the pointer
	ui_color selected;       // a row chosen in a list, without the keyboard
	ui_color selected_focus; // the same, with the keyboard
	ui_color current_line;
	ui_color thumb;
	ui_color text;
	ui_color text_dim;
	ui_color text_faint; // line numbers, and what is there to be found rather than read
	ui_color accent;     // what has the keyboard, and what a click follows
	ui_color text_selection;
} rt_scheme;

// The scheme the window is drawn in. There is one.
const rt_scheme* rt_palette_current(void);

// What the review found, by its level: 0 info, 1 caution, 2 or more warning.
ui_color rt_finding_colour(int32_t level);

// A finding's message on the row over its line: its level's colour mixed into the canvas, and its words a light shade.
ui_color rt_finding_background(const rt_scheme* scheme, int32_t level);
ui_color rt_finding_text(const rt_scheme* scheme, int32_t level);

// A line changed since the checkpoint.
ui_color rt_changed_line_colour(void);

// core::lerp on 0xAABBGGRR colours: each channel mixed by t and rounded as the C++ rounds it, so the colours match.
ui_color rt_colour_lerp(ui_color a, ui_color b, float t);

#endif
