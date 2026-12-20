// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.2). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: file classification (code_model.h) - the category and the language of a file by its name and extension, the
// workspace's stats per category and per day of modification, the folder rules that keep generated and vendored code out
// of the project's measures, and the day arithmetic of the sidebar's day filter. Days are counted from 1601-01-01 as the
// C++ program counts them (core::date_t::to_days), so a day in a history and a day in the sidebar are the same number.

#ifndef RT_CODE_H
#define RT_CODE_H

#include "rt_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The languages a file can be read as (code_model.h's source_lang). JavaScript is read with TypeScript's rules.
typedef enum rt_language
{
	RT_LANG_NONE = 0,
	RT_LANG_CPP,
	RT_LANG_RUST,
	RT_LANG_CSHARP,
	RT_LANG_TYPESCRIPT,
	RT_LANG_PYTHON,
	RT_LANG_COUNT,
} rt_language;

// The categories a file is counted in (code_model.h's category), in the same order. RT_CODE_COUNT is their number.
typedef enum rt_code_category
{
	RT_CODE_CPP_SOURCE = 0,
	RT_CODE_CPP_HEADER,
	RT_CODE_RUST,
	RT_CODE_CSHARP,
	RT_CODE_TYPESCRIPT,
	RT_CODE_BUILD,
	RT_CODE_DOCS,
	RT_CODE_SCRIPTS,
	RT_CODE_DATA,
	RT_CODE_OTHER,
	RT_CODE_COUNT,
} rt_code_category;

// The totals of one category: its files, their bytes, and the largest file by name (the name is kept in the stats' text).
typedef struct rt_code_category_stats
{
	uint32_t files;
	uint64_t bytes;
	uint64_t largest_bytes;
	dd_string largest_name;
} rt_code_category_stats;

// The files of one day of modification, by the day rt_code_ticks_to_day gives them.
typedef struct rt_code_day
{
	int32_t day;
	uint32_t files;
	uint64_t bytes;
} rt_code_day;

// The stats of a workspace (code_model.h's workspace_stats). Its names and day buckets live in its own arenas, so a stats
// value is built by rt_code_stats_init and released by rt_code_stats_free.
typedef struct rt_code_stats
{
	rt_code_category_stats categories[RT_CODE_COUNT];
	uint32_t total_files;
	uint32_t total_folders;
	uint64_t total_bytes;
	dd_arena text;       // the largest names, growable
	dd_arena days_arena; // the day buckets' array, growable
	rt_code_day* days;   // newest day first; days_count of them are set
	size_t days_count;
	size_t days_cap;
} rt_code_stats;

// The category of a file, by its path: its leaf name and extension, as the C++ classifier reads them.
rt_code_category rt_code_category_of(dd_string path);

// The language of a file, by its path; RT_LANG_NONE when none is read.
rt_language rt_code_language_of(dd_string path);

// Whether category is one whose files are code (C/C++, Rust, C#, TypeScript and scripts).
bool rt_code_is_code_category(rt_code_category category);

// The category's name as the sidebar shows it (for example "C/C++ Sources") and its short name ("C++"). Static text.
dd_string rt_code_category_name(rt_code_category category);
dd_string rt_code_category_short_name(rt_code_category category);

// The language's name as the Explore view shows it (for example "C/C++"). Static text.
dd_string rt_code_language_name(rt_language language);

// Generated, vendored or third-party code, by its folders and name, for a path relative to the workspace (either
// separator). Such code is not the project's, so its health and its changes do not count.
bool rt_code_is_generated_or_vendored(dd_string rel_path);

// A header's implementation part - detail/, impl/, internal/, -inl.h, .ipp and the like - which the header includes at its
// end and which includes the header back, so the two are one unit and not a cycle.
bool rt_code_is_implementation_part(dd_string rel_path);

// The stats are built empty by rt_code_stats_init and released by rt_code_stats_free. A file adds its category, its bytes
// and its day of modification (rt_code_ticks_to_day of modified_ticks; zero ticks is no day). Its name is copied into the
// stats' text. DD_NO_MEMORY when an arena refuses.
dd_status rt_code_stats_init(rt_code_stats* stats);
void rt_code_stats_free(rt_code_stats* stats);
dd_status rt_code_stats_add_file(rt_code_stats* stats, dd_string name, uint64_t bytes, uint64_t modified_ticks);
void rt_code_stats_add_folder(rt_code_stats* stats);

// Whole days since 1601-01-01 of a time in Unix seconds (the epoch git's %ct and the sidebar use). Zero and earlier are day
// zero, as the C++ program has it.
int32_t rt_code_unix_to_day(int64_t unix_seconds);

// The day of a time in the system's 100-nanosecond intervals since 1601 (FILETIME, sys's time unit). Zero is day zero.
int32_t rt_code_ticks_to_day(uint64_t ticks);

// Today's day in UTC, from the clock.
int32_t rt_code_today_day(void);

// A byte count as the sidebar shows it ("512 B", "1.5 KB", "2.0 MB", "3.00 GB"), written into arena.
dd_status rt_code_format_bytes(uint64_t bytes, dd_arena* arena, dd_string* text);

// A day as the sidebar shows it ("5 Dec 2026"), or its short form ("Dec 5"), written into arena. Day zero is empty text.
dd_status rt_code_format_day(int32_t day, dd_arena* arena, dd_string* text);
dd_status rt_code_format_short_day(int32_t day, dd_arena* arena, dd_string* text);

#endif
