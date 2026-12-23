// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The code model's cases: the classification and folder rules of code_model.cpp, the day arithmetic the history and the
// sidebar share (days from 1601-01-01), the sidebar's text for bytes and days, and the workspace stats.

#include "rt_code.h"

#include "rt_test_support.h"

#include "libdesktop/text/date.h"

static uint64_t ticks_of_unix(const uint64_t seconds)
{
	return TXT_DATE_OFFSET_1970 + seconds * TXT_DATE_INTERVALS_PER_SECOND;
}

static void should_classify_files_by_name_and_extension(rt_test_run* run)
{
	rt_test_expect_equal_size(run, RT_CODE_CPP_SOURCE, rt_code_category_of(dd_string_cstr("src/calc.cpp")),
	                          dd_string_cstr("a .cpp is C/C++ source"));
	rt_test_expect_equal_size(run, RT_CODE_CPP_HEADER, rt_code_category_of(dd_string_cstr("include\\calc.HPP")),
	                          dd_string_cstr("a .HPP under a Windows path is a header, in any case"));
	rt_test_expect_equal_size(run, RT_CODE_BUILD, rt_code_category_of(dd_string_cstr("CMakeLists.txt")),
	                          dd_string_cstr("CMakeLists.txt is a build file by its name, not its .txt"));
	rt_test_expect_equal_size(run, RT_CODE_BUILD, rt_code_category_of(dd_string_cstr("tools/dd")),
	                          dd_string_cstr("a build name counts with its folders above it"));
	rt_test_expect_equal_size(run, RT_CODE_TYPESCRIPT, rt_code_category_of(dd_string_cstr("web/app.tsx")),
	                          dd_string_cstr("a .tsx is TypeScript"));
	rt_test_expect_equal_size(run, RT_CODE_SCRIPTS, rt_code_category_of(dd_string_cstr("tools/gen.py")),
	                          dd_string_cstr("a .py is a script"));
	rt_test_expect_equal_size(run, RT_CODE_DOCS, rt_code_category_of(dd_string_cstr("docs/design.md")),
	                          dd_string_cstr("a .md is docs"));
	rt_test_expect_equal_size(run, RT_CODE_DATA, rt_code_category_of(dd_string_cstr("data/x.json")),
	                          dd_string_cstr("a .json is data"));
	rt_test_expect_equal_size(run, RT_CODE_OTHER, rt_code_category_of(dd_string_cstr("bin/tool.exe")),
	                          dd_string_cstr("an unlisted extension is other"));
	rt_test_expect_equal_size(run, RT_CODE_OTHER, rt_code_category_of(dd_string_cstr("notes/.gitignore")),
	                          dd_string_cstr("a name that starts with a dot has no extension"));
	rt_test_expect_equal_size(run, RT_CODE_OTHER, rt_code_category_of(dd_string_cstr("README")),
	                          dd_string_cstr("a name with no extension is other"));
	rt_test_expect_equal_size(run, RT_CODE_RUST, rt_code_category_of(dd_string_cstr("src/lib.rs")),
	                          dd_string_cstr("a .rs is Rust"));
	rt_test_expect_equal_size(run, RT_CODE_CSHARP, rt_code_category_of(dd_string_cstr("App/Program.cs")),
	                          dd_string_cstr("a .cs is C#"));
	rt_test_expect_true(run, rt_code_is_code_category(RT_CODE_SCRIPTS) && !rt_code_is_code_category(RT_CODE_DOCS),
	                    dd_string_cstr("scripts are code and docs are not"));
}

static void should_judge_generated_vendored_and_implementation_parts(rt_test_run* run)
{
	rt_test_expect_true(run, rt_code_is_generated_or_vendored(dd_string_cstr("node_modules/left-pad/index.js")),
	                    dd_string_cstr("node_modules is vendored"));
	rt_test_expect_true(run, rt_code_is_generated_or_vendored(dd_string_cstr("src/Generated/x.cpp")),
	                    dd_string_cstr("a generated folder, in any case"));
	rt_test_expect_true(run, rt_code_is_generated_or_vendored(dd_string_cstr("src/app.pb.h")),
	                    dd_string_cstr("a protocol buffer's header by its ending"));
	rt_test_expect_true(run, rt_code_is_generated_or_vendored(dd_string_cstr(".venv/lib/site.py")),
	                    dd_string_cstr("a hidden folder holds a tool's own files"));
	rt_test_expect_true(run, !rt_code_is_generated_or_vendored(dd_string_cstr(".github/workflows/ci.yml")),
	                    dd_string_cstr(".github is the project's own"));
	rt_test_expect_true(run, !rt_code_is_generated_or_vendored(dd_string_cstr("src/main.cpp")),
	                    dd_string_cstr("the project's own code is not vendored"));
	rt_test_expect_true(run, !rt_code_is_generated_or_vendored(dd_string_cstr("..\\calc.h")),
	                    dd_string_cstr("the parent folder is not a hidden one"));
	rt_test_expect_true(run, rt_code_is_implementation_part(dd_string_cstr("src/detail/x.h")),
	                    dd_string_cstr("a detail folder holds implementation parts"));
	rt_test_expect_true(run, rt_code_is_implementation_part(dd_string_cstr("src/x-inl.h")),
	                    dd_string_cstr("an -inl.h is an implementation part"));
	rt_test_expect_true(run, !rt_code_is_implementation_part(dd_string_cstr("src/x.h")),
	                    dd_string_cstr("a plain header is not one"));
}

// The days of the sidebar's day filter and of git's commit times are the same count: days from 1601-01-01, which is the
// C++ program's unit. 1970-01-01 is day 134774 and every later midnight adds one day.
static void should_count_unix_seconds_and_ticks_in_days_from_1601(rt_test_run* run)
{
	rt_test_expect_equal_i64(run, 0, rt_code_unix_to_day(0), dd_string_cstr("the epoch of git's clock is day zero"));
	rt_test_expect_equal_i64(run, 0, rt_code_unix_to_day(-5), dd_string_cstr("a time before 1970 reads as day zero"));
	rt_test_expect_equal_i64(run, 134774, rt_code_unix_to_day(1),
	                         dd_string_cstr("one second into 1970 is 1970-01-01"));
	rt_test_expect_equal_i64(run, 134775, rt_code_unix_to_day(86400), dd_string_cstr("the next midnight is the next day"));
	rt_test_expect_equal_i64(run, 134774, rt_code_unix_to_day(86399),
	                         dd_string_cstr("the last second of 1970-01-01 is still that day"));
	rt_test_expect_equal_i64(run, 155206, rt_code_unix_to_day(1765324800),
	                         dd_string_cstr("2025-12-10 is 20432 days after 1970-01-01"));

	rt_test_expect_equal_i64(run, 0, rt_code_ticks_to_day(0), dd_string_cstr("zero ticks is no day"));
	rt_test_expect_equal_i64(run, 134774, rt_code_ticks_to_day(TXT_DATE_OFFSET_1970),
	                         dd_string_cstr("the FILETIME of 1970-01-01 is its day"));
	rt_test_expect_equal_i64(run, 134774,
	                         rt_code_ticks_to_day(TXT_DATE_OFFSET_1970 + 86399 * TXT_DATE_INTERVALS_PER_SECOND),
	                         dd_string_cstr("ticks just before the next midnight are that day"));
	rt_test_expect_equal_i64(run, rt_code_unix_to_day(1765324800), rt_code_ticks_to_day(ticks_of_unix(1765324800)),
	                         dd_string_cstr("the two conversions agree on the same instant"));
	rt_test_expect_true(run, rt_code_today_day() > 155206, dd_string_cstr("the clock is past 2025-12-10"));
}

static void should_format_bytes_and_days_as_the_sidebar_shows_them(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	dd_string text;

	rt_code_format_bytes(0, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("0 B"), text, dd_string_cstr("zero is bytes"));
	rt_code_format_bytes(1023, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("1023 B"), text, dd_string_cstr("under a kilobyte is bytes"));
	rt_code_format_bytes(1536, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("1.5 KB"), text, dd_string_cstr("a kilobyte and a half"));
	rt_code_format_bytes(UINT64_C(2) * 1024 * 1024, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("2.0 MB"), text, dd_string_cstr("two megabytes, one decimal"));
	rt_code_format_bytes(UINT64_C(3) * 1024 * 1024 * 1024, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("3.00 GB"), text, dd_string_cstr("gigabytes take two decimals"));

	rt_code_format_day(134774, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("1 Jan 1970"), text, dd_string_cstr("a day as day month year"));
	rt_code_format_short_day(134774, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("Jan 1"), text, dd_string_cstr("and its short form"));
	rt_code_format_day(155206, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("10 Dec 2025"), text, dd_string_cstr("a later day"));
	rt_code_format_day(0, arena, &text);
	rt_test_expect_equal_size(run, 0, text.len, dd_string_cstr("day zero has no text"));
}

static void should_count_files_by_category_and_day_newest_first(rt_test_run* run)
{
	rt_code_stats stats;
	rt_test_expect_true(run, rt_code_stats_init(&stats) == DD_OK, dd_string_cstr("the stats start"));

	// An older file first, so the newer day must be put in front of it
	const uint64_t older = ticks_of_unix(1765324800 - 10 * 86400);
	const uint64_t newer = ticks_of_unix(1765324800);
	rt_test_expect_true(run, rt_code_stats_add_file(&stats, dd_string_cstr("docs/notes.md"), 50, older) == DD_OK,
	                    dd_string_cstr("a file is added"));
	rt_test_expect_true(run, rt_code_stats_add_file(&stats, dd_string_cstr("src/a.cpp"), 100, newer) == DD_OK,
	                    dd_string_cstr("a second file is added"));
	rt_test_expect_true(run, rt_code_stats_add_file(&stats, dd_string_cstr("src/b.cpp"), 300, newer) == DD_OK,
	                    dd_string_cstr("a third file is added"));
	rt_test_expect_true(run, rt_code_stats_add_file(&stats, dd_string_cstr("d.cpp"), 300, 0) == DD_OK,
	                    dd_string_cstr("a file with no time is counted without a day"));
	rt_code_stats_add_folder(&stats);
	rt_code_stats_add_folder(&stats);

	const rt_code_category_stats* cpp = &stats.categories[RT_CODE_CPP_SOURCE];
	rt_test_expect_equal_size(run, 3, cpp->files, dd_string_cstr("three C++ sources"));
	rt_test_expect_equal_i64(run, 700, (int64_t)cpp->bytes, dd_string_cstr("their bytes"));
	rt_test_expect_equal_string(run, dd_string_cstr("d.cpp"), cpp->largest_name,
	                            dd_string_cstr("a file as large as the largest takes its place"));
	rt_test_expect_equal_size(run, 4, stats.total_files, dd_string_cstr("every file counted"));
	rt_test_expect_equal_size(run, 2, stats.total_folders, dd_string_cstr("the folders counted"));
	rt_test_expect_equal_i64(run, 750, (int64_t)stats.total_bytes, dd_string_cstr("the total bytes"));

	rt_test_expect_equal_size(run, 2, stats.days_count, dd_string_cstr("two days of modification"));
	rt_test_expect_equal_i64(run, rt_code_unix_to_day(1765324800), stats.days[0].day,
	                         dd_string_cstr("the newest day comes first"));
	rt_test_expect_equal_size(run, 2, stats.days[0].files, dd_string_cstr("two files that day"));
	rt_test_expect_equal_i64(run, 400, (int64_t)stats.days[0].bytes, dd_string_cstr("and their bytes"));
	rt_test_expect_equal_i64(run, rt_code_unix_to_day(1765324800 - 10 * 86400), stats.days[1].day,
	                         dd_string_cstr("then the older one"));
	rt_code_stats_free(&stats);
}

static void should_name_each_files_language(rt_test_run* run)
{
	rt_test_expect_equal_size(run, RT_LANG_CPP, rt_code_language_of(dd_string_cstr("src/app.h")),
	                          dd_string_cstr("a header is C/C++"));
	rt_test_expect_equal_size(run, RT_LANG_RUST, rt_code_language_of(dd_string_cstr("src/lib.rs")),
	                          dd_string_cstr("a Rust file"));
	rt_test_expect_equal_size(run, RT_LANG_CSHARP, rt_code_language_of(dd_string_cstr("App\\Program.cs")),
	                          dd_string_cstr("a C# file under a Windows path"));
	rt_test_expect_equal_size(run, RT_LANG_TYPESCRIPT, rt_code_language_of(dd_string_cstr("web/app.mjs")),
	                          dd_string_cstr("JavaScript is read as TypeScript"));
	rt_test_expect_equal_size(run, RT_LANG_PYTHON, rt_code_language_of(dd_string_cstr("tools/run.pyw")),
	                          dd_string_cstr("a Python file"));
	rt_test_expect_equal_size(run, RT_LANG_NONE, rt_code_language_of(dd_string_cstr("docs/design.md")),
	                          dd_string_cstr("a document is read as no language"));
	rt_test_expect_equal_size(run, RT_LANG_CPP, rt_code_language_of(dd_string_cstr("src/x.tpp")),
	                          dd_string_cstr("template bodies are indexed with their headers"));
	rt_test_expect_equal_size(run, RT_LANG_CPP, rt_code_language_of(dd_string_cstr("src/x.IPP")),
	                          dd_string_cstr("inline implementation files are C++"));
	rt_test_expect_equal_string(run, dd_string_cstr("C/C++"), rt_code_language_name(RT_LANG_CPP),
	                            dd_string_cstr("its name"));
}

static void should_classify_files_by_name_and_extension_case(dd_test* t)
{
	rt_test_case(t, should_classify_files_by_name_and_extension);
}

static void should_judge_generated_vendored_and_implementation_parts_case(dd_test* t)
{
	rt_test_case(t, should_judge_generated_vendored_and_implementation_parts);
}

static void should_count_unix_seconds_and_ticks_in_days_from_1601_case(dd_test* t)
{
	rt_test_case(t, should_count_unix_seconds_and_ticks_in_days_from_1601);
}

static void should_format_bytes_and_days_as_the_sidebar_shows_them_case(dd_test* t)
{
	rt_test_case(t, should_format_bytes_and_days_as_the_sidebar_shows_them);
}

static void should_count_files_by_category_and_day_newest_first_case(dd_test* t)
{
	rt_test_case(t, should_count_files_by_category_and_day_newest_first);
}

static void should_name_each_files_language_case(dd_test* t)
{
	rt_test_case(t, should_name_each_files_language);
}

static const dd_test_case cases[] = {
	{"should_classify_files_by_name_and_extension", should_classify_files_by_name_and_extension_case},
	{"should_judge_generated_vendored_and_implementation_parts", should_judge_generated_vendored_and_implementation_parts_case},
	{"should_count_unix_seconds_and_ticks_in_days_from_1601", should_count_unix_seconds_and_ticks_in_days_from_1601_case},
	{"should_format_bytes_and_days_as_the_sidebar_shows_them", should_format_bytes_and_days_as_the_sidebar_shows_them_case},
	{"should_count_files_by_category_and_day_newest_first", should_count_files_by_category_and_day_newest_first_case},
	{"should_name_each_files_language", should_name_each_files_language_case},
};

const dd_test_suite rt_code_suite = {"code", cases, sizeof cases / sizeof cases[0]};
