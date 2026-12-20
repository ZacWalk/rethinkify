// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP10. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.2). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: Explore's wiring (app_explore.cpp): the sticky scope of the code view (the enclosing symbol's line, kept at the top),
// the minimap markers of the active document (the review's findings and the changes), Go to Test, and the day filter.

#ifndef RT_EXPLORE_WIRE_H
#define RT_EXPLORE_WIRE_H

#include "rt_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// One minimap marker: a line of the active document, with the kind and level of what marks it (rt_docview's marks).
typedef struct rt_minimap_marker
{
	int32_t line;  // 0-based
	uint8_t kind;  // 0 changed, 1 finding, as rt_mark
	uint8_t level; // a finding's level, as rt_signals' level
	uint8_t reserved[2];
} rt_minimap_marker;

// The wiring state (rt_app.explore_wire): the sticky scope, the markers and the day filter.
typedef struct rt_explore_wire_state
{
	dd_arena text;           // the sticky scope's text, growable
	const dd_block* markers; // rt_minimap_marker records of the active document, packed
	size_t marker_count;
	int32_t day; // the day filter in rt_code_unix_to_day units; zero for none
} rt_explore_wire_state;

// The declarations that enclose line in the active document and are above it. The text lasts to the next call.
bool rt_explore_wire_sticky_scope(int32_t line, dd_string* text, int32_t* scope_line);

// Rebuilds the minimap markers of the active document from the review and the changes.
dd_status rt_explore_wire_minimap(void);

// The minimap markers of the last rebuild, valid until the next rt_explore_wire_minimap or rt_explore_wire_free.
const rt_minimap_marker* rt_explore_wire_markers(size_t* count);

// Go to Test: the test file of the active document's path; false when there is none.
bool rt_explore_wire_go_to_test(dd_string* path);

// Sets the day filter (zero clears it) and asks for a sync.
void rt_explore_wire_set_day(int32_t day);

// Frees the wiring's arenas and blocks.
void rt_explore_wire_free(void);

#endif
