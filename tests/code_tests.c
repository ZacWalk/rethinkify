// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A file's language by its name, and the History view's days (counted from 1601-01-01).

#include "rt_code.h"

#include "rt_test_support.h"

// 1970-01-01 is day 134774 and every later midnight adds one day.
static void should_count_unix_seconds_in_days_from_1601(rt_test_run* run)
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
}

static void should_format_a_day(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	dd_string text;

	rt_code_format_day(134774, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("1 Jan 1970"), text, dd_string_cstr("a day as day month year"));
	rt_code_format_day(155206, arena, &text);
	rt_test_expect_equal_string(run, dd_string_cstr("10 Dec 2025"), text, dd_string_cstr("a later day"));
	rt_code_format_day(0, arena, &text);
	rt_test_expect_equal_size(run, 0, text.len, dd_string_cstr("day zero has no text"));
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
	rt_test_expect_equal_size(run, TXT_LANG_C, rt_code_syntax_of(dd_string_cstr("src/x.c")),
	                          dd_string_cstr("a C file is written in C"));
	rt_test_expect_equal_size(run, TXT_LANG_CPP, rt_code_syntax_of(dd_string_cstr("src/x.tpp")),
	                          dd_string_cstr("a template body in C++"));
	rt_test_expect_equal_size(run, TXT_LANG_CMAKE, rt_code_syntax_of(dd_string_cstr("src/CMakeLists.txt")),
	                          dd_string_cstr("and a build file, which is not indexed, in CMake"));
}

static void should_count_unix_seconds_in_days_from_1601_case(dd_test* t)
{
	rt_test_case(t, should_count_unix_seconds_in_days_from_1601);
}

static void should_format_a_day_case(dd_test* t)
{
	rt_test_case(t, should_format_a_day);
}

static void should_name_each_files_language_case(dd_test* t)
{
	rt_test_case(t, should_name_each_files_language);
}

static const dd_test_case cases[] = {
	{"should_count_unix_seconds_in_days_from_1601", should_count_unix_seconds_in_days_from_1601_case},
	{"should_format_a_day", should_format_a_day_case},
	{"should_name_each_files_language", should_name_each_files_language_case},
};

const dd_test_suite rt_code_suite = {"code", cases, sizeof cases / sizeof cases[0]};
