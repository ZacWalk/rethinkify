// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the vocabulary every Rethinkify module shares - dd.h's (dd_*: views and slices, strings, refs and spans, the
// allocator, the arena, packed blocks and the status) with libdesktop's checked accessors, the application's allocator
// (rt_alloc.h) - and the limits the C design fixes. Each limit is one the C++ program has, under
// the same name in its source; a change to one is a change to rethinkify-design.md, section 2.

#ifndef RT_BASE_H
#define RT_BASE_H

#include "libdesktop/base.h"
#include "rt_alloc.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

/* A contiguous set of zero-based lines, including both endpoints. */
typedef struct rt_line_range
{
	int32_t first;
	int32_t last;
} rt_line_range;

typedef struct rt_range_view
{
	const rt_line_range* p;
	size_t len;
} rt_range_view;

enum
{
	// Windows names a path by 32767 UTF-16 units, which take at most three UTF-8 bytes each. sys gives such a path the
	// \\?\ prefix, so the program keeps the C++ program's long paths (open question 1). A longer path is refused.
	RT_PATH_UNITS_MAX = 32767,
	RT_PATH_MAX = RT_PATH_UNITS_MAX * 3,

	// The documents held open at once (max_resident_documents); the least recently used is closed when one more opens.
	RT_RESIDENT_DOCUMENTS = 24,
	// Back and Forward entries kept (max_history).
	RT_HISTORY_ENTRIES = 64,

	RT_RECENT_FOLDERS = 8,
	RT_RECENT_DOCUMENTS = 8,
	// Quick-open recent files: 50 are kept, 20 are saved, 10 are shown.
	RT_RECENT_FILES = 50,
	RT_RECENT_FILES_SAVED = 20,
	RT_RECENT_FILES_SHOWN = 10,
	RT_RECENT_COMMANDS = 20,

	// Projects/Count is written 0..32; the project menu lists at most RT_PROJECT_SUBMENUS.
	RT_PROJECTS_MAX = 32,
	RT_PROJECT_SUBMENUS = 24,

	// A document larger than this is read-only and cannot be saved (max_document_load_size).
	RT_DOCUMENT_LOAD_MAX = 2 * 1024 * 1024,
	// A file indexed for C and C++ (max_indexed_source_size) and a file searched (max_search_file_size).
	RT_INDEXED_SOURCE_MAX = 4 * 1024 * 1024,
	RT_SEARCH_FILE_MAX = 10 * 1024 * 1024,
	RT_SEARCH_RESULTS_MAX = 5000,

	// Review: candidates per rebuild, text read per side, the checkpoint's untracked files per repository and its size.
	RT_REVIEW_CANDIDATES_MAX = 400,
	RT_REVIEW_TEXT_MAX = 1024 * 1024,
	RT_CHECKPOINT_FILES_MAX = 300,
	RT_CHECKPOINT_BYTES_MAX = 64 * 1024 * 1024,

	// Git history: commits per repository (git log --max-count) and temporal couples kept.
	RT_HISTORY_COMMITS_MAX = 500,
	RT_TEMPORAL_COUPLES_MAX = 256,

	// Font sizes in pixels at scale 1, and the steps of zoom.
	RT_FONT_MIN = 8,
	RT_FONT_MAX = 72,
	RT_FONT_STEP = 2,
	RT_FONT_TEXT_DEFAULT = 24,
	RT_FONT_LIST_DEFAULT = 20,

	// Timers, in milliseconds: a search waits for typing to stop, a folder change for the disk to settle, a review for
	// the agent to finish. The *_TICK values are the repaint delays a debounce asks for while it waits.
	RT_SEARCH_DEBOUNCE_MS = 150,
	RT_SEARCH_TICK_MS = 25,
	RT_DISK_SETTLE_MS = 300,
	RT_DISK_TICK_MS = 100,
	RT_REVIEW_DEBOUNCE_MS = 350,
	RT_REVIEW_TICK_MS = 100,
};

#endif
