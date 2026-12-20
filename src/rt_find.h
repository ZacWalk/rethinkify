// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The contract drafted by the design owner (rethinkify-design.md, sections 2.1 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: Find in the document - the query the user typed (F3 and Shift+F3 step through its matches) and the steps.

#ifndef RT_FIND_H
#define RT_FIND_H

#include "rt_base.h"

#include "rt_settings.h"

#include "libdesktop/text/buffer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The find state (rt_app.find): the query, kept as the one entry of a text list, and the scratch the matches are found in.
typedef struct rt_find_state
{
	rt_text_list query; // cap 1
	bool searched;      // a query was searched for in the active document
	dd_arena scratch;   // the lines and matches of one step, restored after it
	dd_arena ranges_arena;
	const txt_selection* ranges;
	size_t count;
	const txt_buffer* buffer;
	uint64_t revision;
	uint64_t document_clock;
} rt_find_state;

// What one step found in a buffer: the match it selects, its place in the matches, and whether the search wrapped round.
typedef struct rt_find_step
{
	int32_t line;
	int32_t column;
	int32_t length;
	size_t index; // 0-based place of the match among the matches
	size_t count; // every match of the query in the buffer
	bool wrapped; // the step came back to the start (forward) or the end (backwards) of the document
} rt_find_step;

// The step of a query in a buffer: the match after its selection (before it when backwards), found in scratch, which the
// caller restores. False, with nothing selected, when no line has a match.
bool rt_find_in_buffer(txt_buffer* buffer, dd_string query, bool backwards, dd_arena* scratch, rt_find_step* out);

// Sets the query (Find in the document; a text the user typed). An empty query clears the find.
dd_status rt_find_set(dd_string text);

// The current query, empty when there is none.
dd_string rt_find_text(void);

// Selects the next match (backwards false) or the previous one, wrapping as the editor does. False when there is no match.
bool rt_find_next(bool backwards);
/* The active view's highlights, valid until the query or the active document changes. */
dd_status rt_find_ranges(const txt_buffer* buffer, const txt_selection** ranges, size_t* count);
void rt_find_stop(void);

#endif
