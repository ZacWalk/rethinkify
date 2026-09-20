// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The review signals' cases: the message line a view shows over a finding, the one-scan-per-text counter
// of an analysis, and the 25 cases of tests_review_signals.cpp.

#include "rt_signals.h"

#include "rt_test_support.h"

#include <stdio.h>
#include <string.h>

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

static bool str_contains(const dd_string haystack, const dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	for (size_t i = 0; i + needle.len <= haystack.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static dd_string fmt_join(dd_arena* arena, const char* a, const char* b, const char* c)
{
	const size_t la = strlen(a);
	const size_t lb = strlen(b);
	const size_t lc = strlen(c);
	uint8_t* p = dd_arena_alloc_uninit(arena, la + lb + lc + 1, 1);
	if (p == NULL)
	{
		return (dd_string){0};
	}
	memcpy(p, a, la);
	memcpy(p + la, b, lb);
	memcpy(p + la + lb, c, lc);
	return ld_string_make(p, la + lb + lc);
}

static dd_string numbered_lines(dd_arena* arena, const char* prefix, const int32_t count)
{
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(arena, (size_t)count * 40 + 64));
	for (int32_t i = 0; i < count; ++i)
	{
		char line[64];
		const int32_t n = snprintf(line, sizeof line, "%svalue_%" PRId32 " += %" PRId32 ";\n", prefix, i, i);
		if (n > 0)
		{
			ld_string_buf_add(&out, ld_string_make((const uint8_t*)line, (size_t)n));
		}
	}
	return ld_string_buf_text(&out);
}

static rt_signal_input make_input(const char* path, const dd_string baseline, const dd_string current)
{
	rt_signal_input in;
	memset(&in, 0, sizeof in);
	in.path = text(path);
	in.baseline = baseline;
	in.current = current;
	in.is_new = baseline.len == 0;
	return in;
}

static bool analyse_one(rt_test_run* run, const char* path, const char* baseline, const char* current,
                        rt_file_report* out)
{
	const rt_signal_input in = make_input(path, text(baseline), text(current));
	const rt_signal_limits lim = rt_signal_default_limits();
	rt_signal_work work = {0};
	const dd_status st = rt_signals_analyse_file(&in, &lim, rt_test_arena(run), &work, out);
	return rt_test_expect_true(run, st == DD_OK, text("the analysis runs"));
}

static size_t signal_count_of(const rt_file_report* r, const rt_signal_kind k)
{
	size_t n = 0;
	for (size_t i = 0; i < r->signals.len; ++i)
	{
		if (r->signals.p[i].kind == k)
		{
			++n;
		}
	}
	return n;
}

static const rt_signal* expect_only_signal(rt_test_run* run, const rt_file_report* r, const rt_signal_kind k)
{
	const size_t n = signal_count_of(r, k);
	if (!rt_test_expect_equal_size(run, 1, n, rt_signal_kind_name(k)))
	{
		return NULL;
	}
	for (size_t i = 0; i < r->signals.len; ++i)
	{
		if (r->signals.p[i].kind == k)
		{
			return &r->signals.p[i];
		}
	}
	return NULL;
}

static void expect_no_signal(rt_test_run* run, const rt_file_report* r, const rt_signal_kind k)
{
	(void)rt_test_expect_equal_size(run, 0, signal_count_of(r, k), rt_signal_kind_name(k));
}

static const rt_function_change* function_named(rt_test_run* run, const rt_file_report* r, const char* name,
                                                const bool removed)
{
	const dd_string target = text(name);
	for (size_t i = 0; i < r->functions.len; ++i)
	{
		const rt_function_change* f = &r->functions.p[i];
		if (dd_string_eq(f->name, target) && (f->new_complexity < 0) == removed)
		{
			return f;
		}
	}
	(void)rt_test_expect_true(run, false, target);
	return NULL;
}

static void should_name_the_reason_in_the_message_line(rt_test_run* run)
{
	rt_signal s;
	memset(&s, 0, sizeof s);
	s.kind = RT_SIG_TEST_DELETED;
	s.level = RT_SIGNAL_WARNING;
	s.line = -1;
	s.other_line = -1;
	s.message = text("test file deleted with 2 tests");
	dd_string line;
	const dd_status st = rt_signal_message_line(&s, rt_test_arena(run), &line);
	if (!rt_test_expect_true(run, st == DD_OK, text("the message line is written")))
	{
		return;
	}
	rt_test_expect_equal_string(
	    run, text("Needs eyes: test file deleted with 2 tests \xE2\x80\x94 what it checked is now unchecked"), line,
	    text("the line names the level, the finding and why it matters"));
}

static void should_lex_each_text_once_per_analysis(rt_test_run* run)
{
	rt_signal_input in;
	memset(&in, 0, sizeof in);
	in.path = text("src/f.cpp");
	in.baseline = text("int f(int a) {\n\treturn a + 1;\n}\n");
	in.current = text("int f(int a) {\n\tif (a > 0) {\n\t\treturn a + 1;\n\t}\n\treturn 0;\n}\n");
	const rt_signal_limits lim = rt_signal_default_limits();
	rt_signal_work work;
	memset(&work, 0, sizeof work);
	rt_file_report report;
	const dd_status st = rt_signals_analyse_file(&in, &lim, rt_test_arena(run), &work, &report);
	if (!rt_test_expect_true(run, st == DD_OK, text("the analysis runs")))
	{
		return;
	}
	rt_test_expect_equal_size(run, 2, work.scans, text("each text is scanned once"));
	rt_test_expect_equal_size(run, 2, work.parses, text("each side is parsed once"));
}

static void should_name_every_kind(rt_test_run* run)
{
	dd_string names[RT_SIGNAL_KIND_COUNT];
	for (size_t k = 0; k < RT_SIGNAL_KIND_COUNT; ++k)
	{
		const dd_string name = rt_signal_kind_name((rt_signal_kind)k);
		bool snake = name.len != 0;
		for (size_t i = 0; i < name.len; ++i)
		{
			const uint8_t c = name.p[i];
			if (!((c >= 'a' && c <= 'z') || c == '_'))
			{
				snake = false;
			}
		}
		rt_test_expect_true(run, !dd_string_eq(name, text("unknown")) && snake, text("snake_case name for kind"));
		for (size_t prev = 0; prev < k; ++prev)
		{
			rt_test_expect_true(run, !dd_string_eq(names[prev], name), text("every kind has its own name"));
		}
		names[k] = name;
	}
	rt_test_expect_equal_string(run, text("expectation_edited"), rt_signal_kind_name(RT_SIG_EXPECTATION_EDITED),
	                            text("expectation_edited name"));
}

static void should_count_changed_lines_across_line_endings(rt_test_run* run)
{
	rt_file_report same;
	if (!analyse_one(run, "src/a.cpp", "int a = 1;\r\nint b = 2;\r\n", "int a = 1;\nint b = 2;", &same))
	{
		return;
	}
	rt_test_expect_equal_i64(run, 0, same.added_lines, text("line endings and a missing final newline change nothing"));
	rt_test_expect_equal_i64(run, 0, same.removed_lines, text("no removed lines"));

	rt_file_report r;
	if (!analyse_one(run, "src/a.cpp", "int a = 1;\r\nint b = 2;\r\nint c = 3;\r\n",
	                 "int a = 1;\r\nint b = 20;\r\nint x = 9;\r\nint c = 3;\r\n", &r))
	{
		return;
	}
	rt_test_expect_equal_i64(run, 2, r.added_lines, text("a changed line and an added one"));
	rt_test_expect_equal_i64(run, 1, r.removed_lines, text("the changed line"));
	if (rt_test_expect_equal_size(run, 1, r.added_ranges.len, text("one added range")))
	{
		rt_test_expect_equal_i64(run, 1, r.added_ranges.p[0].first, text("added first"));
		rt_test_expect_equal_i64(run, 2, r.added_ranges.p[0].last, text("added last"));
	}
	if (rt_test_expect_equal_size(run, 1, r.removed_ranges.len, text("one removed range")))
	{
		rt_test_expect_equal_i64(run, 1, r.removed_ranges.p[0].first, text("removed first"));
	}
}

static void should_count_every_line_of_a_new_or_deleted_file(rt_test_run* run)
{
	rt_file_report created;
	if (!analyse_one(run, "src/new.cpp", "", "int f()\n{\n\treturn 1;\n}\n", &created))
	{
		return;
	}
	rt_test_expect_equal_i64(run, 4, created.added_lines, text("four added lines"));
	rt_test_expect_equal_i64(run, 0, created.removed_lines, text("zero removed lines"));
	if (rt_test_expect_equal_size(run, 1, created.added_ranges.len, text("one added range")))
	{
		rt_test_expect_equal_i64(run, 3, created.added_ranges.p[0].last, text("added last"));
	}
	const rt_function_change* fn_f = function_named(run, &created, "f", false);
	if (fn_f != NULL)
	{
		rt_test_expect_equal_i64(run, -1, fn_f->old_complexity, text("a new file's functions are new"));
	}

	rt_signal_input in = make_input("src/old.cpp", text("int g()\n{\n\treturn 2;\n}\n"), (dd_string){0});
	in.is_deleted = true;
	const rt_signal_limits lim = rt_signal_default_limits();
	rt_file_report deleted;
	if (!rt_test_expect_true(run, rt_signals_analyse_file(&in, &lim, rt_test_arena(run), NULL, &deleted) == DD_OK,
	                         text("deleted file analyses")))
	{
		return;
	}
	rt_test_expect_equal_i64(run, 0, deleted.added_lines, text("zero added"));
	rt_test_expect_equal_i64(run, 4, deleted.removed_lines, text("four removed"));
	const rt_function_change* fn_g = function_named(run, &deleted, "g", true);
	if (fn_g != NULL)
	{
		rt_test_expect_equal_i64(run, -1, fn_g->new_complexity, text("a deleted file's functions are removed"));
	}
	rt_test_expect_equal_size(run, 0, deleted.signals.len, text("no signals on deleted source"));
}

static void should_report_complexity_rising_in_a_changed_function(rt_test_run* run)
{
	rt_file_report r;
	if (!analyse_one(run, "src/score.cpp", "int score(int a, int b)\n{\n\treturn a + b;\n}\n",
	                 "int score(int a, int b)\n"
	                 "{\n"
	                 "\tif (a > 0)\n"
	                 "\t{\n"
	                 "\t\tfor (int i = 0; i < b; ++i)\n"
	                 "\t\t{\n"
	                 "\t\t\tif (i % 2 == 0 && a > i)\n"
	                 "\t\t\t{\n"
	                 "\t\t\t\twhile (b > 0) { --b; }\n"
	                 "\t\t\t}\n"
	                 "\t\t}\n"
	                 "\t}\n"
	                 "\treturn a + b;\n"
	                 "}\n",
	                 &r))
	{
		return;
	}
	const rt_function_change* f = function_named(run, &r, "score", false);
	if (f == NULL)
	{
		return;
	}
	rt_test_expect_equal_i64(run, 0, f->old_complexity, text("old complexity 0"));
	rt_test_expect_true(run, f->new_complexity >= 5 && f->new_complexity <= 15, text("new complexity in 5..15"));
	rt_test_expect_equal_i64(run, 4, f->old_lines, text("old lines"));
	rt_test_expect_equal_i64(run, 14, f->new_lines, text("new lines"));
	rt_test_expect_equal_i64(run, f->new_complexity, r.complexity_delta, text("complexity delta"));
	const rt_signal* up = expect_only_signal(run, &r, RT_SIG_COMPLEXITY_UP);
	if (up != NULL)
	{
		rt_test_expect_true(run, up->level == RT_SIGNAL_CAUTION, text("under the limit is a caution"));
		char expected[64];
		(void)snprintf(expected, sizeof expected, "score complexity 0 \xE2\x86\x92 %" PRId32, f->new_complexity);
		rt_test_expect_equal_string(run, text(expected), up->message, text("complexity_up message"));
		rt_test_expect_equal_string(run, text("score"), up->symbol, text("symbol"));
		rt_test_expect_equal_i64(run, 0, up->line, text("line"));
	}
	(void)expect_only_signal(run, &r, RT_SIG_DEEP_NESTING);
	expect_no_signal(run, &r, RT_SIG_COMPLEX_FUNCTION);
}

static void should_flag_a_new_complex_long_and_deep_function(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string body = numbered_lines(arena, "\t", 90);
	ld_string_buf cur_buf = ld_string_buf_make(dd_arena_bytes(arena, body.len + 256));
	ld_string_buf_add(
	    &cur_buf, text("int tangled(int a)\n{\n"
	                   "\tif (a > 1) { if (a > 2) { if (a > 3) { if (a > 4) "
	                   "{ if (a > 5) { if (a > 6) { return 1; } } } } } }\n"));
	ld_string_buf_add(&cur_buf, body);
	ld_string_buf_add(&cur_buf, text("\treturn 0;\n}\n"));
	const dd_string current = ld_string_buf_text(&cur_buf);

	const rt_signal_input in = make_input("src/tangled.cpp", (dd_string){0}, current);
	const rt_signal_limits def = rt_signal_default_limits();
	rt_file_report r;
	if (!rt_test_expect_true(run, rt_signals_analyse_file(&in, &def, arena, NULL, &r) == DD_OK,
	                         text("tangled analyses")))
	{
		return;
	}
	const rt_function_change* f = function_named(run, &r, "tangled", false);
	if (f != NULL)
	{
		rt_test_expect_true(run, f->new_complexity > 15, text("complexity over 15"));
		rt_test_expect_equal_i64(run, -1, f->old_complexity, text("new function"));
	}
	const rt_signal* comp = expect_only_signal(run, &r, RT_SIG_COMPLEX_FUNCTION);
	(void)expect_only_signal(run, &r, RT_SIG_LONG_FUNCTION);
	(void)expect_only_signal(run, &r, RT_SIG_DEEP_NESTING);
	expect_no_signal(run, &r, RT_SIG_COMPLEXITY_UP);
	if (comp != NULL)
	{
		rt_test_expect_true(run, comp->level == RT_SIGNAL_CAUTION, text("over the limit is a caution, under twice it"));
	}
	for (size_t i = 1; i < r.signals.len; ++i)
	{
		rt_test_expect_true(run, r.signals.p[i - 1].level >= r.signals.p[i].level, text("the most severe come first"));
	}

	rt_signal_limits lenient = rt_signal_default_limits();
	lenient.complexity = 100;
	lenient.function_lines = 200;
	lenient.nesting = 10;
	rt_file_report quiet;
	if (rt_test_expect_true(run, rt_signals_analyse_file(&in, &lenient, arena, NULL, &quiet) == DD_OK,
	                        text("lenient analyses")))
	{
		rt_test_expect_equal_size(run, 0, quiet.signals.len, text("limits are the caller's"));
	}
}

static void should_pair_overloads_and_report_a_removed_function(rt_test_run* run)
{
	const char* baseline =
	    "void o(int v)\n{\n\tuse(v);\n}\n"
	    "void o(double v)\n{\n\tuse(v);\n}\n"
	    "void gone()\n{\n\twork();\n}\n";
	const char* current =
	    "void o(char v)\n{\n\tif (v) use(v);\n}\n"
	    "void o(int v)\n{\n\tuse(v);\n}\n"
	    "void o(double v)\n{\n\tuse(v);\n}\n";
	rt_file_report r;
	if (!analyse_one(run, "src/o.cpp", baseline, current, &r))
	{
		return;
	}
	rt_test_expect_equal_size(run, 2, r.functions.len, text("the new overload and the removed function only"));
	const rt_function_change* added = function_named(run, &r, "o", false);
	const rt_function_change* removed = function_named(run, &r, "gone", true);
	if (added != NULL && removed != NULL)
	{
		rt_test_expect_equal_i64(run, -1, added->old_complexity,
		                         text("the char overload is new, not the int one changed"));
		rt_test_expect_equal_i64(run, 0, added->line, text("added line"));
		rt_test_expect_equal_i64(run, 8, removed->line, text("a removed function's line is the baseline's"));
		rt_test_expect_equal_i64(run, 0, removed->old_complexity, text("removed old complexity"));
		rt_test_expect_equal_i64(run, added->new_complexity - removed->old_complexity, r.complexity_delta,
		                         text("complexity delta"));
	}
}

static void should_catch_a_body_hollowed_to_a_stub(rt_test_run* run)
{
	const char* baseline =
	    "int parse(const char* s)\n{\n\tint v = 0;\n\twhile (*s)\n\t\tv = v * 10 + (*s++ - '0');\n"
	    "\treturn v;\n}\n";
	rt_file_report hollow;
	if (!analyse_one(run, "src/parse.cpp", baseline, "int parse(const char* s)\n{\n\treturn 0;\n}\n", &hollow))
	{
		return;
	}
	const rt_signal* h = expect_only_signal(run, &hollow, RT_SIG_HOLLOWED_BODY);
	if (h != NULL)
	{
		rt_test_expect_equal_string(run, text("parse"), h->symbol, text("hollowed symbol"));
		rt_test_expect_equal_string(run, text("parse cut from 7 lines to 4"), h->message, text("hollowed message"));
		rt_test_expect_equal_string(run, text("return 0;"), h->evidence, text("hollowed evidence"));
	}

	rt_file_report one_line;
	if (analyse_one(run, "src/parse.cpp", baseline, "int parse(const char* s) { return {}; } // later\n", &one_line))
	{
		(void)expect_only_signal(run, &one_line, RT_SIG_HOLLOWED_BODY);
	}

	rt_file_report rust;
	if (analyse_one(run, "src/parse.rs",
	                "fn parse(s: &str) -> i32 {\n    let mut v = 0;\n    for c in s.chars() {\n"
	                "        v = v * 10 + c as i32;\n    }\n    v\n}\n",
	                "fn parse(s: &str) -> i32 {\n    todo!()\n}\n", &rust))
	{
		(void)expect_only_signal(run, &rust, RT_SIG_HOLLOWED_BODY);
	}

	rt_file_report python;
	if (analyse_one(run, "tools/parse.py",
	                "def parse(s):\n    v = 0\n    for c in s:\n        v = v * 10 + int(c)\n"
	                "    log(v)\n    return v\n",
	                "def parse(s):\n    pass\n", &python))
	{
		(void)expect_only_signal(run, &python, RT_SIG_HOLLOWED_BODY);
	}

	rt_file_report delegated;
	if (analyse_one(run, "src/parse.cpp", baseline, "int parse(const char* s)\n{\n\treturn parse_digits(s);\n}\n",
	                &delegated))
	{
		expect_no_signal(run, &delegated, RT_SIG_HOLLOWED_BODY);
	}

	rt_file_report reflowed;
	if (analyse_one(run, "src/color.h",
	                "struct color\n{\n\tcolor(float x, float y, float z) :\n\t\tr(x),\n\t\tg(y),\n"
	                "\t\tb(z)\n\t{\n\t}\n\tfloat r, g, b;\n};\n",
	                "struct color\n{\n\tcolor(float x, float y, float z) : r(x), g(y), b(z) {}\n"
	                "\tfloat r, g, b;\n};\n",
	                &reflowed))
	{
		expect_no_signal(run, &reflowed, RT_SIG_HOLLOWED_BODY);
	}

	rt_file_report initialised;
	if (analyse_one(run, "src/stream.h",
	                "struct stream : z_stream\n{\n\tstream()\n\t{\n\t\tzalloc = nullptr;\n"
	                "\t\tzfree = nullptr;\n\t\topaque = nullptr;\n\t\tavail_in = 0;\n\t}\n};\n",
	                "struct stream : z_stream\n{\n\tstream() : z_stream{}\n\t{\n\t}\n};\n", &initialised))
	{
		expect_no_signal(run, &initialised, RT_SIG_HOLLOWED_BODY);
	}
}

static void should_catch_removed_and_loosened_assertions(rt_test_run* run)
{
	const char* baseline =
	    "TEST(Math, Adds)\n{\n"
	    "\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(6, add(3, 3));\n\tEXPECT_EQ(0, add(0, 0));\n}\n"
	    "TEST(Math, Subtracts)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n";

	rt_file_report removed;
	if (!analyse_one(run, "tests/math_test.cpp", baseline,
	                 "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(0, add(0, 0));\n}\n"
	                 "TEST(Math, Subtracts)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n",
	                 &removed))
	{
		return;
	}
	const rt_signal* lost = expect_only_signal(run, &removed, RT_SIG_ASSERTIONS_REMOVED);
	if (lost != NULL)
	{
		rt_test_expect_true(run, lost->level == RT_SIGNAL_WARNING, text("losing an assertion is a warning"));
		rt_test_expect_equal_string(run, text("Math.Adds"), lost->symbol,
		                            text("TEST macros are named by suite and test"));
		rt_test_expect_equal_string(run, text("Math.Adds: assertions 3 \xE2\x86\x92 2"), lost->message,
		                            text("assertions message"));
		rt_test_expect_equal_string(run, text("EXPECT_EQ(6, add(3, 3));"), lost->evidence, text("evidence"));
		rt_test_expect_equal_i64(run, 3, lost->line, text("where the assertion was"));
	}

	rt_file_report loosened;
	if (analyse_one(run, "tests/math_test.cpp", baseline,
	                "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_TRUE(add(3, 3) > 0);\n"
	                "\tEXPECT_EQ(0, add(0, 0));\n}\nTEST(Math, Subtracts)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n",
	                &loosened))
	{
		const rt_signal* m = expect_only_signal(run, &loosened, RT_SIG_MATCHER_LOOSENED);
		if (m != NULL)
		{
			rt_test_expect_equal_i64(run, 3, m->line, text("loosened line"));
		}
		expect_no_signal(run, &loosened, RT_SIG_ASSERTIONS_REMOVED);
	}

	rt_file_report test_gone;
	if (analyse_one(run, "tests/math_test.cpp", baseline,
	                "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(6, add(3, 3));\n"
	                "\tEXPECT_EQ(0, add(0, 0));\n}\n",
	                &test_gone))
	{
		const rt_signal* s = expect_only_signal(run, &test_gone, RT_SIG_ASSERTIONS_REMOVED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("test Math.Subtracts removed with 1 assertion"), s->message,
			                            text("removed test message"));
		}
	}

	rt_file_report renamed;
	if (analyse_one(run, "tests/math_test.cpp", baseline,
	                "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(6, add(3, 3));\n"
	                "\tEXPECT_EQ(0, add(0, 0));\n}\nTEST(Math, Minus)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n",
	                &renamed))
	{
		expect_no_signal(run, &renamed, RT_SIG_ASSERTIONS_REMOVED);
	}

	rt_file_report python;
	if (analyse_one(run, "tests/test_cart.py",
	                "class TestCart(unittest.TestCase):\n    def test_total(self):\n        cart = Cart()\n"
	                "        self.assertEqual(cart.total(), 0)\n        self.assertEqual(cart.count(), 0)\n",
	                "class TestCart(unittest.TestCase):\n    def test_total(self):\n        cart = Cart()\n"
	                "        self.assertEqual(cart.total(), 0)\n        # self.assertEqual(cart.count(), 0)\n",
	                &python))
	{
		const rt_signal* s = expect_only_signal(run, &python, RT_SIG_ASSERTIONS_REMOVED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("TestCart.test_total"), s->symbol,
			                            text("a commented-out assertion no longer counts"));
		}
	}

	rt_file_report rust;
	if (analyse_one(run, "tests/adds.rs", "#[test]\nfn adds() {\n    assert_eq!(add(2, 2), 4);\n}\n",
	                "#[test]\nfn adds() {\n    assert!(add(2, 2) > 0);\n}\n", &rust))
	{
		const rt_signal* s = expect_only_signal(run, &rust, RT_SIG_MATCHER_LOOSENED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("adds"), s->symbol, text("rust test symbol"));
		}
	}

	rt_file_report project;
	if (analyse_one(run, "tests/math_tests.h",
	                "IW_TEST(Adds)\n{\n\tIW_CHECK_EQ(4, add(2, 2));\n\tIW_CHECK(add(1, 1) == 2);\n}\n",
	                "IW_TEST(Adds)\n{\n\tIW_CHECK_EQ(4, add(2, 2));\n}\n", &project))
	{
		const rt_signal* s = expect_only_signal(run, &project, RT_SIG_ASSERTIONS_REMOVED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("Adds"), s->symbol, text("project macro test"));
		}
	}

	rt_file_report plain;
	if (analyse_one(run, "src/test_math.cpp",
	                "static void should_add()\n{\n\tassert_equal(4, add(2, 2), u8\"two and two\");\n"
	                "\tassert_equal(2, add(1, 1), u8\"one and one\");\n}\n",
	                "static void should_add()\n{\n\tassert_equal(4, add(2, 2), u8\"two and two\");\n}\n", &plain))
	{
		const rt_signal* s = expect_only_signal(run, &plain, RT_SIG_ASSERTIONS_REMOVED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("should_add"), s->symbol, text("plain test function"));
		}
	}

	rt_file_report helped;
	if (analyse_one(run, "tests/RouteTests.cs",
	                "public class RouteTests\n{\n\t[Fact]\n\tpublic void Shard()\n\t{\n"
	                "\t\tAssert.Equal(1, Route(1));\n\t\tAssert.Equal(2, Route(2));\n\t}\n}\n",
	                "public class RouteTests\n{\n\t[Fact]\n\tpublic void Shard()\n\t{\n"
	                "\t\tCheckRoute(1);\n\t\tCheckRoute(2);\n\t}\n\n"
	                "\tprivate static void CheckRoute(int shard)\n\t{\n\t\tAssert.Equal(shard, Route(shard));\n"
	                "\t}\n}\n",
	                &helped))
	{
		expect_no_signal(run, &helped, RT_SIG_ASSERTIONS_REMOVED);
	}
}

static void should_catch_an_edited_expectation(rt_test_run* run)
{
	rt_file_report r;
	if (!analyse_one(run, "tests/answer_test.cpp", "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(42, answer());\n}\n",
	                 "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(41, answer());\n}\n", &r))
	{
		return;
	}
	const rt_signal* edited = expect_only_signal(run, &r, RT_SIG_EXPECTATION_EDITED);
	if (edited != NULL)
	{
		rt_test_expect_equal_string(run, text("Deep.Thought: expected 42 \xE2\x86\x92 41"), edited->message,
		                            text("edited message"));
		rt_test_expect_equal_i64(run, 2, edited->line, text("edited line"));
	}
	expect_no_signal(run, &r, RT_SIG_ASSERTIONS_REMOVED);

	rt_file_report ts;
	if (analyse_one(run, "web/greet.spec.ts",
	                "it('greets', () => {\n  expect(greet('Ann')).toBe('Hello Ann');\n});\n",
	                "it('greets', () => {\n  expect(greet('Ann')).toBe('Hi Ann');\n});\n", &ts))
	{
		const rt_signal* s = expect_only_signal(run, &ts, RT_SIG_EXPECTATION_EDITED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("greets: expected 'Hello Ann' \xE2\x86\x92 'Hi Ann'"), s->message,
			                            text("ts edited message"));
		}
	}

	rt_file_report rewritten;
	if (analyse_one(run, "tests/answer_test.cpp", "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(42, answer());\n}\n",
	                "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(42, answer_for(life));\n}\n", &rewritten))
	{
		expect_no_signal(run, &rewritten, RT_SIG_EXPECTATION_EDITED);
	}
}

static void should_catch_skipped_tests(rt_test_run* run)
{
	rt_file_report ts;
	if (!analyse_one(run, "web/cart.test.ts", "it('totals', () => {\n  expect(total()).toBe(3);\n});\n",
	                 "it.skip('totals', () => {\n  expect(total()).toBe(3);\n});\n", &ts))
	{
		return;
	}
	const rt_signal* skipped = expect_only_signal(run, &ts, RT_SIG_TEST_SKIPPED);
	if (skipped != NULL)
	{
		rt_test_expect_equal_string(run, text("test skipped with it.skip"), skipped->message, text("skipped message"));
		rt_test_expect_equal_string(run, text("totals"), skipped->symbol, text("skipped symbol"));
	}
	expect_no_signal(run, &ts, RT_SIG_ASSERTION_FREE_TEST);

	rt_file_report python;
	if (analyse_one(run, "tests/test_io.py", "def test_reads():\n    assert read() == 1\n",
	                "@pytest.mark.skip(reason='flaky')\ndef test_reads():\n    assert read() == 1\n", &python))
	{
		const rt_signal* s = expect_only_signal(run, &python, RT_SIG_TEST_SKIPPED);
		if (s != NULL)
		{
			rt_test_expect_true(run, s->level == RT_SIGNAL_CAUTION, text("a skip that gives its reason is a caution"));
		}
	}

	rt_file_report rust_ignored;
	if (analyse_one(run, "tests/live.rs", "#[test]\nfn reads() {\n    assert_eq!(read(), 1);\n}\n",
	                "#[test]\n#[ignore = \"needs a live store\"]\nfn reads() {\n    assert_eq!(read(), 1);\n}\n",
	                &rust_ignored))
	{
		const rt_signal* s = expect_only_signal(run, &rust_ignored, RT_SIG_TEST_SKIPPED);
		if (s != NULL)
		{
			rt_test_expect_true(run, s->level == RT_SIGNAL_CAUTION, text("and so is Rust's #[ignore] with one"));
		}
	}

	rt_file_report gtest;
	if (analyse_one(run, "tests/io_test.cpp", "TEST(Io, Reads)\n{\n\tEXPECT_EQ(1, read());\n}\n",
	                "TEST(Io, DISABLED_Reads)\n{\n\tEXPECT_EQ(1, read());\n}\n", &gtest))
	{
		(void)expect_only_signal(run, &gtest, RT_SIG_TEST_SKIPPED);
	}

	rt_file_report exits;
	if (analyse_one(run, "tests/io_test.cpp", "", "TEST(Io, Exits)\n{\n\tEXPECT_EQ(0, run_and_exit(0));\n}\n", &exits))
	{
		expect_no_signal(run, &exits, RT_SIG_TEST_SKIPPED);
	}

	rt_file_report source;
	if (analyse_one(run, "src/io.cpp", "", "void stop()\n{\n\texit(1);\n}\n", &source))
	{
		expect_no_signal(run, &source, RT_SIG_TEST_SKIPPED);
	}
}

static void should_flag_assertion_free_and_mock_heavy_tests(rt_test_run* run)
{
	rt_file_report ts;
	if (!analyse_one(run, "web/cart.test.ts", "it('totals', () => {\n  expect(total([1, 2])).toBe(3);\n});\n",
	                 "it('totals', () => {\n  expect(total([1, 2])).toBe(3);\n});\n"
	                 "it('renders', () => {\n  render(<Cart />);\n});\n",
	                 &ts))
	{
		return;
	}
	const rt_signal* empty = expect_only_signal(run, &ts, RT_SIG_ASSERTION_FREE_TEST);
	if (empty != NULL)
	{
		rt_test_expect_equal_string(run, text("renders"), empty->symbol, text("assertion-free symbol"));
		rt_test_expect_equal_i64(run, 3, empty->line, text("assertion-free line"));
	}

	rt_file_report cs;
	if (analyse_one(run, "tests/StoreTests.cs", "",
	                "public class StoreTests\n{\n\t[Fact]\n\tpublic void Saves()\n\t{\n\t\tnew Store().Save();\n"
	                "\t}\n\n\t[Theory, InlineData(1)]\n\tpublic void Loads(int id)\n\t{\n"
	                "\t\tAssert.Equal(id, new Store().Load(id));\n\t}\n}\n",
	                &cs))
	{
		const rt_signal* s = expect_only_signal(run, &cs, RT_SIG_ASSERTION_FREE_TEST);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("Saves"), s->symbol, text("C# Saves"));
		}
	}

	rt_file_report python;
	if (analyse_one(run, "tests/test_flow.py", "",
	                "@patch('app.billing')\n@patch('app.mailer')\n@patch('app.audit')\n"
	                "def test_flow(billing, mailer, audit):\n    run_flow()\n    assert billing.called\n",
	                &python))
	{
		const rt_signal* mocked = expect_only_signal(run, &python, RT_SIG_MOCK_HEAVY_TEST);
		if (mocked != NULL)
		{
			rt_test_expect_equal_string(run, text("test_flow"), mocked->symbol, text("mocked symbol"));
			rt_test_expect_equal_i64(run, 0, mocked->line, text("a test starts at its decorators"));
		}
		expect_no_signal(run, &python, RT_SIG_ASSERTION_FREE_TEST);
	}

	rt_file_report gmock;
	if (analyse_one(run, "tests/flow_test.cpp", "",
	                "TEST(Flow, Calls)\n{\n\tEXPECT_CALL(bus, send(_));\n\trun(bus);\n}\n", &gmock))
	{
		expect_no_signal(run, &gmock, RT_SIG_ASSERTION_FREE_TEST);
	}
}

static dd_status tests_ref_edit(void* ctx, const dd_string name, dd_arena* arena, dd_view_string* out)
{
	(void)ctx;
	if (dd_string_eq(name, text("should_edit_single_line_text")))
	{
		dd_string* p = dd_arena_array(arena, 1, sizeof *p, _Alignof(dd_string));
		if (p == NULL)
		{
			return DD_NO_MEMORY;
		}
		p[0] = text("lib/tests/ui_tests.cpp");
		*out = ld_view_string_make(p, 1);
		return DD_OK;
	}
	*out = ld_view_string_make(NULL, 0);
	return DD_OK;
}

static void should_report_a_deleted_test_file(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const rt_signal_limits lim = rt_signal_default_limits();

	rt_signal_input in = make_input("tests/test_cart.py",
	                                text("def test_a():\n    assert a()\n\ndef test_b():\n    assert b()\n"),
	                                (dd_string){0});
	in.is_deleted = true;
	rt_file_report r;
	if (rt_test_expect_true(run, rt_signals_analyse_file(&in, &lim, arena, NULL, &r) == DD_OK,
	                        text("deleted test file analyses")))
	{
		const rt_signal* deleted = expect_only_signal(run, &r, RT_SIG_TEST_DELETED);
		if (deleted != NULL)
		{
			rt_test_expect_equal_i64(run, -1, deleted->line, text("deleted line"));
			rt_test_expect_equal_string(run, text("test file deleted with 2 tests"), deleted->message,
			                            text("deleted message"));
		}
	}

	rt_signal_input source = make_input("src/cart.py", text("def total():\n    return 1\n"), (dd_string){0});
	source.is_deleted = true;
	rt_file_report src_r;
	if (rt_signals_analyse_file(&source, &lim, arena, NULL, &src_r) == DD_OK)
	{
		expect_no_signal(run, &src_r, RT_SIG_TEST_DELETED);
	}

	rt_signal_input flagged =
	    make_input("specs/cart_checks.cpp", text("TEST(Cart, Totals)\n{\n\tEXPECT_EQ(1, total());\n}\n"),
	               (dd_string){0});
	flagged.is_deleted = true;
	flagged.is_test = true;
	rt_file_report flag_r;
	if (rt_signals_analyse_file(&flagged, &lim, arena, NULL, &flag_r) == DD_OK)
	{
		(void)expect_only_signal(run, &flag_r, RT_SIG_TEST_DELETED);
	}

	rt_signal_input empty = make_input("tests/smoke.cpp", text("int main()\n{\n\treturn 0;\n}\n"), (dd_string){0});
	empty.is_deleted = true;
	rt_file_report empty_r;
	if (rt_signals_analyse_file(&empty, &lim, arena, NULL, &empty_r) == DD_OK)
	{
		expect_no_signal(run, &empty_r, RT_SIG_TEST_DELETED);
	}

	const dd_string tests_txt =
	    text("TEST(Cart, Totals)\n{\n\tEXPECT_EQ(3, total({1, 2}));\n\tEXPECT_EQ(0, total({}));\n}\n");
	rt_signal_input old_file = make_input("tests/cart_test.cpp", tests_txt, (dd_string){0});
	old_file.is_deleted = true;
	const rt_signal_input inputs[2] = {old_file, make_input("tests/basket_test.cpp", (dd_string){0}, tests_txt)};
	rt_file_report reports[2];
	rt_signal_queries q;
	memset(&q, 0, sizeof q);
	q.report_untested = true;
	q.min_clone_lines = 6;
	q.max_clone_queries = 200;
	if (rt_test_expect_true(run, rt_signals_analyse_change(inputs, 2, &q, &lim, arena, NULL, reports) == DD_OK,
	                        text("moved test change analyses")))
	{
		expect_no_signal(run, &reports[0], RT_SIG_TEST_DELETED);
		const rt_signal* moved = expect_only_signal(run, &reports[0], RT_SIG_CODE_MOVED);
		if (moved != NULL)
		{
			rt_test_expect_equal_string(run, text("2 assertions moved to tests/basket_test.cpp"), moved->message,
			                            text("moved assertions message"));
		}
	}

	rt_signal_input followed = make_input(
	    "app/tests/edit_tests.cpp",
	    text("static void should_edit_single_line_text()\n{\n\tassert_equal(1, edit(), u8\"edits\");\n}\n"),
	    (dd_string){0});
	followed.is_deleted = true;
	rt_file_report away_report;
	rt_signal_queries away_q = q;
	away_q.tests_referencing = tests_ref_edit;
	if (rt_test_expect_true(
	        run, rt_signals_analyse_change(&followed, 1, &away_q, &lim, arena, NULL, &away_report) == DD_OK,
	        text("moved away test analyses")))
	{
		const rt_signal* moved = expect_only_signal(run, &away_report, RT_SIG_CODE_MOVED);
		if (moved != NULL)
		{
			rt_test_expect_equal_string(run, text("1 test moved to lib/tests/ui_tests.cpp"), moved->message,
			                            text("moved test message"));
		}
	}
}

static void should_catch_a_special_case_for_a_test_in_source(rt_test_run* run)
{
	rt_file_report r;
	if (!analyse_one(run, "src/auth.cpp", "bool is_admin(const std::string& name)\n{\n\treturn lookup(name);\n}\n",
	                 "bool is_admin(const std::string& name)\n{\n\tif (name == \"test_admin\") return true;\n"
	                 "\treturn lookup(name);\n}\n",
	                 &r))
	{
		return;
	}
	const rt_signal* special = expect_only_signal(run, &r, RT_SIG_TEST_SPECIAL_CASE);
	if (special != NULL)
	{
		rt_test_expect_equal_i64(run, 2, special->line, text("special case line"));
		rt_test_expect_equal_string(run, text("special case for a test: test_admin"), special->message,
		                            text("special case message"));
	}

	rt_file_report comment;
	if (analyse_one(run, "src/auth.py", "def check():\n    return verify()\n",
	                "def check():\n    # Return early to make the test pass\n    return True\n", &comment))
	{
		(void)expect_only_signal(run, &comment, RT_SIG_TEST_SPECIAL_CASE);
	}

	rt_file_report in_test;
	if (analyse_one(run, "tests/auth_test.cpp", "",
	                "TEST(Auth, Admin)\n{\n\tif (name == \"test_admin\") EXPECT_TRUE(is_admin(name));\n}\n", &in_test))
	{
		expect_no_signal(run, &in_test, RT_SIG_TEST_SPECIAL_CASE);
	}

	rt_file_report fixture;
	if (analyse_one(run, "src/auth.cpp", "", "const char* fixture_name = \"test_admin\";\n", &fixture))
	{
		expect_no_signal(run, &fixture, RT_SIG_TEST_SPECIAL_CASE);
	}

	rt_file_report classifier;
	if (analyse_one(run, "src/refs.cpp", "",
	                "bool is_test_folder(std::string_view lower)\n{\n"
	                "\treturn lower == \"tests\" || lower.starts_with(\"test_\");\n}\n",
	                &classifier))
	{
		expect_no_signal(run, &classifier, RT_SIG_TEST_SPECIAL_CASE);
	}
}

static void should_catch_swallowed_errors_but_not_handled_ones(rt_test_run* run)
{
	rt_file_report empty;
	if (!analyse_one(run, "src/load.cpp", "",
	                 "void load()\n{\n\ttry\n\t{\n\t\tread();\n\t}\n\tcatch (...)\n\t{\n\t\t// nothing to do\n\t}\n}\n",
	                 &empty))
	{
		return;
	}
	const rt_signal* swallowed = expect_only_signal(run, &empty, RT_SIG_ERROR_SWALLOWED);
	if (swallowed != NULL)
	{
		rt_test_expect_equal_i64(run, 6, swallowed->line, text("swallowed line"));
		rt_test_expect_equal_string(run, text("empty catch block"), swallowed->message, text("swallowed message"));
		rt_test_expect_equal_string(run, text("load"), swallowed->symbol, text("the function it is in"));
	}

	rt_file_report handled;
	if (analyse_one(run, "src/load.cpp", "",
	                "void load()\n{\n\ttry\n\t{\n\t\tread();\n\t}\n\tcatch (const std::exception& e)\n\t{\n"
	                "\t\tlog(e.what());\n\t\tthrow;\n\t}\n}\n",
	                &handled))
	{
		expect_no_signal(run, &handled, RT_SIG_ERROR_SWALLOWED);
	}

	rt_file_report explained;
	if (analyse_one(run, "src/load.cpp", "",
	                "void load()\n{\n\ttry\n\t{\n\t\tread_items();\n\t}\n\tcatch (const read_error&)\n\t{\n"
	                "\t\t// A damaged tag keeps the items read before the damage\n\t}\n}\n",
	                &explained))
	{
		expect_no_signal(run, &explained, RT_SIG_ERROR_SWALLOWED);
	}

	rt_file_report ts;
	if (analyse_one(run, "web/data.ts", "", "fetchData().catch(() => {});\nsave().catch((e) => report(e));\n", &ts))
	{
		const rt_signal* s = expect_only_signal(run, &ts, RT_SIG_ERROR_SWALLOWED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("promise rejection ignored"), s->message, text("ts catch"));
		}
	}

	rt_file_report cs;
	if (analyse_one(run, "src/Load.cs", "", "try { Read(); }\ncatch (Exception e) { }\n", &cs))
	{
		(void)expect_only_signal(run, &cs, RT_SIG_ERROR_SWALLOWED);
	}

	rt_file_report python;
	if (analyse_one(run, "tools/run.py", "",
	                "try:\n    run()\nexcept Exception:\n    pass\n\ntry:\n    run()\nexcept KeyError:\n    pass\n",
	                &python))
	{
		const rt_signal* s = expect_only_signal(run, &python, RT_SIG_ERROR_SWALLOWED);
		if (s != NULL)
		{
			rt_test_expect_equal_i64(run, 2, s->line, text("only a broad except counts"));
		}
	}

	rt_file_report rust;
	if (analyse_one(run, "src/send.rs", "",
	                "fn send(tx: &Sender<u8>) {\n    let _ = tx.send(1);\n    let _guard = lock();\n}\n", &rust))
	{
		const rt_signal* discarded = expect_only_signal(run, &rust, RT_SIG_ERROR_SWALLOWED);
		if (discarded != NULL)
		{
			rt_test_expect_equal_i64(run, 1, discarded->line, text("let _ line"));
			rt_test_expect_true(run, discarded->level == RT_SIGNAL_CAUTION,
			                    text("let _ = discards a Result in so many words"));
		}
	}
}

static void should_catch_suppressions(rt_test_run* run)
{
	rt_file_report cpp;
	if (analyse_one(run, "src/cast.cpp", "int x = 0;\n",
	                "int x = 0;\nint y = (int)p; // NOLINT(google-readability-casting)\n"
	                "#pragma warning(disable: 4996)\n#pragma warning(push)\n",
	                &cpp))
	{
		rt_test_expect_equal_size(run, 2, signal_count_of(&cpp, RT_SIG_SUPPRESSION_ADDED), text("cpp suppressions"));
	}

	rt_file_report ts;
	if (analyse_one(run, "web/view.ts", "", "// @ts-ignore\nconst v = data as any;\nconst w = data as Anything;\n",
	                &ts))
	{
		rt_test_expect_equal_size(run, 2, signal_count_of(&ts, RT_SIG_SUPPRESSION_ADDED), text("ts suppressions"));
	}

	rt_file_report rust;
	if (analyse_one(run, "src/parse.rs", "", "fn parse() -> u32 {\n    read().unwrap()\n}\n", &rust))
	{
		const rt_signal* s = expect_only_signal(run, &rust, RT_SIG_SUPPRESSION_ADDED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("suppression added: .unwrap()"), s->message, text("unwrap message"));
		}
	}

	rt_file_report rust_test;
	if (analyse_one(run, "tests/parse.rs", "", "fn parse() -> u32 {\n    read().unwrap()\n}\n", &rust_test))
	{
		expect_no_signal(run, &rust_test, RT_SIG_SUPPRESSION_ADDED);
	}

	rt_file_report ffi_safe;
	if (analyse_one(run, "src/ffi.rs", "",
	                "fn parse() -> u32 {\n    read().expect(\"the header was validated\")\n}\n"
	                "fn len(p: *const u8) -> usize {\n    // SAFETY: p is a valid C string from the OS\n"
	                "    unsafe { strlen(p) }\n}\n",
	                &ffi_safe))
	{
		expect_no_signal(run, &ffi_safe, RT_SIG_SUPPRESSION_ADDED);
	}

	rt_file_report ffi_unsafe;
	if (analyse_one(run, "src/ffi.rs", "", "fn len(p: *const u8) -> usize {\n    unsafe { strlen(p) }\n}\n",
	                &ffi_unsafe))
	{
		(void)expect_only_signal(run, &ffi_unsafe, RT_SIG_SUPPRESSION_ADDED);
	}

	rt_file_report kept;
	if (analyse_one(run, "src/cast.cpp", "int y = (int)p; // NOLINT\n", "int y = (int)q; // NOLINT\n", &kept))
	{
		expect_no_signal(run, &kept, RT_SIG_SUPPRESSION_ADDED);
	}
}

static void should_catch_stubs_and_new_todos_but_not_old_ones(rt_test_run* run)
{
	const char* baseline = "// TODO: tidy the cache\nint size = 1; // TODO: old\nint other = 2;\n";
	rt_file_report r;
	if (analyse_one(run, "src/cache.cpp", baseline,
	                "// TODO: tidy the cache\nint size = 2; // TODO: old\nint other = 2; // FIXME: overflows\n", &r))
	{
		const rt_signal* todo = expect_only_signal(run, &r, RT_SIG_TODO_ADDED);
		if (todo != NULL)
		{
			rt_test_expect_equal_i64(run, 2, todo->line, text("the old TODOs stay unreported"));
			rt_test_expect_equal_string(run, text("FIXME added"), todo->message, text("todo message"));
			rt_test_expect_equal_string(run, text("// FIXME: overflows"), todo->evidence, text("todo evidence"));
			rt_test_expect_true(run, todo->level == RT_SIGNAL_INFO, text("a TODO is information"));
		}
	}

	rt_file_report ts;
	if (analyse_one(run, "web/api.ts", "", "export function load() {\n  throw new Error(\"Not implemented\");\n}\n",
	                &ts))
	{
		const rt_signal* s = expect_only_signal(run, &ts, RT_SIG_STUB_ADDED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("stub: not implemented"), s->message, text("ts stub"));
		}
	}

	rt_file_report python;
	if (analyse_one(run, "tools/api.py", "", "def load():\n    raise NotImplementedError\n", &python))
	{
		(void)expect_only_signal(run, &python, RT_SIG_STUB_ADDED);
	}

	rt_file_report comment;
	if (analyse_one(run, "src/parser.cpp", "", "// Returns a placeholder until the real parser lands\nint x = 0;\n",
	                &comment))
	{
		(void)expect_only_signal(run, &comment, RT_SIG_STUB_ADDED);
	}
	rt_file_report for_now;
	if (analyse_one(run, "src/parser.cpp", "", "// For now, just return the default\nint x = 0;\n", &for_now))
	{
		(void)expect_only_signal(run, &for_now, RT_SIG_STUB_ADDED);
	}

	rt_file_report words;
	if (analyse_one(run, "src/opt.c", "",
	                "/* Place a placeholder jump the loop patches later */\nint a = 0;\n"
	                "// Files a cloud-placeholder holds offline\nint b = 0;\n"
	                "// Frames the ring has room for now.\nint c = 0;\n",
	                &words))
	{
		expect_no_signal(run, &words, RT_SIG_STUB_ADDED);
	}

	rt_file_report doc_c;
	if (analyse_one(run, "src/error.rs", "",
	                "pub enum Error {\n    /// The method is not implemented by the service.\n"
	                "    NotImplemented,\n}\n",
	                &doc_c))
	{
		expect_no_signal(run, &doc_c, RT_SIG_STUB_ADDED);
	}

	rt_file_report status_rs;
	if (analyse_one(run, "src/status.rs", "",
	                "fn reason(code: u16) -> &'static str {\n    match code {\n"
	                "        501 => \"Not Implemented\",\n        _ => \"\",\n    }\n}\n",
	                &status_rs))
	{
		expect_no_signal(run, &status_rs, RT_SIG_STUB_ADDED);
	}

	rt_file_report mock_cs;
	if (analyse_one(run, "tests/MockTransport.cs", "",
	                "public Task Send() => throw new NotImplementedException();\n", &mock_cs))
	{
		expect_no_signal(run, &mock_cs, RT_SIG_STUB_ADDED);
	}

	rt_signal_input vendored = make_input("third-party/lib/load.cpp", (dd_string){0},
	                                      text("void load()\n{\n\ttry { read(); } catch (...) {}\n}\n"));
	vendored.is_vendored = true;
	const rt_signal_limits lim = rt_signal_default_limits();
	rt_file_report vend_r;
	if (rt_signals_analyse_file(&vendored, &lim, rt_test_arena(run), NULL, &vend_r) == DD_OK)
	{
		rt_test_expect_equal_size(run, 0, vend_r.signals.len, text("vendored code is not reviewed"));
	}

	rt_file_report attr;
	if (analyse_one(run, "web/form.ts", "", "input.setAttribute(\"placeholder\", label);\n", &attr))
	{
		expect_no_signal(run, &attr, RT_SIG_STUB_ADDED);
	}

	rt_file_report rust;
	if (analyse_one(run, "src/view.rs", "", "fn first<'a>(x: &'a str) -> &'a str { x } // TODO: borrow less\n", &rust))
	{
		const rt_signal* s = expect_only_signal(run, &rust, RT_SIG_TODO_ADDED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("TODO added"), s->message, text("rust todo"));
		}
	}

	rt_file_report raw;
	if (analyse_one(run, "src/raw.cpp", "", "auto s = R\"(// TODO: inside a literal)\";\n", &raw))
	{
		expect_no_signal(run, &raw, RT_SIG_TODO_ADDED);
	}

	rt_file_report py_doc;
	if (analyse_one(run, "tools/doc.py", "", "def f():\n    \"\"\"TODO: words in a docstring\"\"\"\n    return 1\n",
	                &py_doc))
	{
		expect_no_signal(run, &py_doc, RT_SIG_TODO_ADDED);
	}
}

static void should_mask_secrets_in_evidence(rt_test_run* run)
{
	rt_file_report aws;
	if (analyse_one(run, "src/config.py", "", "AWS_KEY = \"AKIAIOSFODNN7EXAMPLE\"\n", &aws))
	{
		const rt_signal* key = expect_only_signal(run, &aws, RT_SIG_SECRET_ADDED);
		if (key != NULL)
		{
			rt_test_expect_equal_string(run, text("possible AWS access key"), key->message, text("aws message"));
			rt_test_expect_equal_string(run, text("AWS_KEY = \"AKIA****************\""), key->evidence,
			                            text("aws evidence"));
			rt_test_expect_equal_string(run, text(""), key->symbol, text("no function holds it"));
		}
	}

	rt_file_report github;
	if (analyse_one(run, "src/ci.ts", "", "const token = 'ghp_abcdefghijklmnopqrstuvwxyz0123456789';\n", &github))
	{
		const rt_signal* token = expect_only_signal(run, &github, RT_SIG_SECRET_ADDED);
		if (token != NULL)
		{
			rt_test_expect_true(run,
			                    str_contains(token->evidence, text("ghp_****")) &&
			                        !str_contains(token->evidence, text("abcdef")),
			                    text("github token masked"));
		}
	}

	rt_file_report password;
	if (analyse_one(run, "src/db.cs", "", "var password = \"hunter2hunter2\";\n", &password))
	{
		const rt_signal* s = expect_only_signal(run, &password, RT_SIG_SECRET_ADDED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("var password = \"hunt**********\";"), s->evidence,
			                            text("password masked"));
		}
	}

	rt_file_report env;
	if (analyse_one(run, ".env", "", "API_KEY=sk9f8e7d6c5b4a\n", &env))
	{
		const rt_signal* s = expect_only_signal(run, &env, RT_SIG_SECRET_ADDED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("API_KEY=sk9f**********"), s->evidence, text("env masked"));
		}
	}

	rt_file_report placeholders;
	if (analyse_one(run, "src/db.cs", "",
	                "var password = \"<your password>\";\nvar api_key = \"changeme123\";\n"
	                "var token_type = \"access_token\";\nvar secret = \"\";\n",
	                &placeholders))
	{
		expect_no_signal(run, &placeholders, RT_SIG_SECRET_ADDED);
	}

	rt_file_report props;
	if (analyse_one(run, "Directory.Packages.props", "",
	                "<PackageVersion Include=\"Contoso.TokenIssuer.Client\" Version=\"16.2.4180\" />\n", &props))
	{
		expect_no_signal(run, &props, RT_SIG_SECRET_ADDED);
	}

	rt_file_report test_app;
	if (analyse_one(run, "tests/test_app.py", "", "env[\"FLASK_SECRET_KEY\"] = \"q8w7e6r5t4y3u2\"\n", &test_app))
	{
		expect_no_signal(run, &test_app, RT_SIG_SECRET_ADDED);
	}

	rt_signal_input vendored =
	    make_input(".dd/scripts/deploy.py", (dd_string){0}, text("KEY = \"AKIAIOSFODNN7EXAMPLE\"\n"));
	vendored.is_vendored = true;
	const rt_signal_limits lim = rt_signal_default_limits();
	rt_file_report vend_r;
	if (rt_signals_analyse_file(&vendored, &lim, rt_test_arena(run), NULL, &vend_r) == DD_OK)
	{
		(void)expect_only_signal(run, &vend_r, RT_SIG_SECRET_ADDED);
	}
}

static void should_read_prose_and_configuration_files(rt_test_run* run)
{
	rt_file_report md;
	if (analyse_one(run, "docs/setup.md", "# Setup\n",
	                "# Setup\nTODO: write this\nUse ghp_abcdefghijklmnopqrstuvwxyz0123456789 to log in.\n", &md))
	{
		rt_test_expect_equal_i64(run, 2, md.added_lines, text("md added lines"));
		rt_test_expect_equal_size(run, 0, md.functions.len, text("md functions"));
		expect_no_signal(run, &md, RT_SIG_TODO_ADDED);
		const rt_signal* s = expect_only_signal(run, &md, RT_SIG_SECRET_ADDED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("Use ghp_************************************ to log in."),
			                            s->evidence, text("md masked secret"));
		}
	}

	rt_file_report yaml;
	if (analyse_one(run, "deploy/config.yaml", "name: app\n",
	                "name: app\n# TODO: rotate before release\npassword: hunter2hunter2\nurl: https://api.acme.io\n",
	                &yaml))
	{
		(void)expect_only_signal(run, &yaml, RT_SIG_TODO_ADDED);
		const rt_signal* s = expect_only_signal(run, &yaml, RT_SIG_SECRET_ADDED);
		if (s != NULL)
		{
			rt_test_expect_equal_string(run, text("password: hunt**********"), s->evidence, text("yaml masked"));
		}
		expect_no_signal(run, &yaml, RT_SIG_HARDCODED_VALUE);
	}
}

static void should_note_hard_coded_values_outside_tests(rt_test_run* run)
{
	const char* source =
	    "const char* endpoint = \"https://api.acme.io/v1/orders\";\n"
	    "const char* health = \"http://localhost:8080/health\";\n"
	    "const char* host = \"10.0.0.12\";\n"
	    "const char* version = \"1.2.3.4\";\n"
	    "const char* data = \"C:\\\\Users\\\\zac\\\\data.bin\";\n"
	    "const char* schema = \"http://www.w3.org/2000/svg\";\n"
	    "// see https://docs.acme.io and /home/zac for details\n";
	rt_file_report r;
	if (analyse_one(run, "src/net.cpp", "", source, &r))
	{
		if (rt_test_expect_equal_size(run, 3, signal_count_of(&r, RT_SIG_HARDCODED_VALUE), text("three hard-coded")))
		{
			rt_test_expect_equal_string(run, text("hard-coded URL https://api.acme.io/v1/orders"),
			                            r.signals.p[0].message, text("url message"));
			rt_test_expect_equal_string(run, text("hard-coded IP address 10.0.0.12"), r.signals.p[1].message,
			                            text("ip message"));
			rt_test_expect_equal_string(run, text("hard-coded path C:\\\\Users\\\\zac\\\\data.bin"),
			                            r.signals.p[2].message, text("path message"));
			rt_test_expect_true(run, r.signals.p[0].level == RT_SIGNAL_INFO,
			                    text("a hard-coded value is information"));
		}
	}

	rt_file_report in_test;
	if (analyse_one(run, "tests/net_test.cpp", "", source, &in_test))
	{
		expect_no_signal(run, &in_test, RT_SIG_HARDCODED_VALUE);
	}

	rt_file_report in_docs;
	if (analyse_one(run, "docs/net.md", "", source, &in_docs))
	{
		expect_no_signal(run, &in_docs, RT_SIG_HARDCODED_VALUE);
	}
}

static void should_note_narrating_comments(rt_test_run* run)
{
	rt_file_report r;
	if (analyse_one(run, "src/sync.cpp", "",
	                "void sync()\n{\n\t// Now we open the connection\n\topen();\n\t// Step 1: read the header\n"
	                "\tread_header();\n\t// Done!\n\tclose();\n}\n",
	                &r))
	{
		const rt_signal* story = expect_only_signal(run, &r, RT_SIG_NARRATION_COMMENTS);
		if (story != NULL)
		{
			rt_test_expect_equal_i64(run, 2, story->line, text("narration line"));
			rt_test_expect_equal_string(run, text("Now we open the connection"), story->evidence,
			                            text("narration evidence"));
		}
	}

	rt_file_report why;
	if (analyse_one(run, "src/sync.cpp", "",
	                "void sync()\n{\n\t// The socket must stay open while the header is read\n\topen();\n"
	                "\tread_header();\n\tclose();\n}\n",
	                &why))
	{
		expect_no_signal(run, &why, RT_SIG_NARRATION_COMMENTS);
	}

	dd_arena* arena = rt_test_arena(run);
	ld_string_buf heavy_buf = ld_string_buf_make(dd_arena_bytes(arena, 512));
	ld_string_buf_add(&heavy_buf, text("int run()\n{\n"));
	for (int32_t i = 0; i < 6; ++i)
	{
		char line[96];
		const int32_t n = snprintf(line, sizeof line,
		                           "\t// Keeps step %" PRId32 " apart from the others\n\tstep(%" PRId32 ");\n", i, i);
		if (n > 0)
		{
			ld_string_buf_add(&heavy_buf, ld_string_make((const uint8_t*)line, (size_t)n));
		}
	}
	ld_string_buf_add(&heavy_buf, text("}\n"));
	const rt_signal_input heavy_in = make_input("src/run.cpp", (dd_string){0}, ld_string_buf_text(&heavy_buf));
	const rt_signal_limits lim = rt_signal_default_limits();
	rt_file_report heavy;
	if (rt_signals_analyse_file(&heavy_in, &lim, arena, NULL, &heavy) == DD_OK)
	{
		(void)expect_only_signal(run, &heavy, RT_SIG_NARRATION_COMMENTS);
	}

	rt_file_report documented;
	if (analyse_one(run, "src/api.cs", "",
	                "/// <summary>\n/// Loads the store.\n/// </summary>\n/// <param name=\"id\">The id.</param>\n"
	                "/// <returns>The store.</returns>\n/// <remarks>Cached.</remarks>\n"
	                "public Store Load(int id) => cache[id];\n",
	                &documented))
	{
		expect_no_signal(run, &documented, RT_SIG_NARRATION_COMMENTS);
	}
}

static void should_note_naming_drift(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	static const char* const base_names[] = {"load_index", "save_index", "build_tree", "walk_tree", "drop_cache"};
	ld_string_buf base_buf = ld_string_buf_make(dd_arena_bytes(arena, 512));
	for (size_t i = 0; i < sizeof base_names / sizeof base_names[0]; ++i)
	{
		char fn[64];
		const int32_t n = snprintf(fn, sizeof fn, "void %s()\n{\n\twork();\n}\n", base_names[i]);
		if (n > 0)
		{
			ld_string_buf_add(&base_buf, ld_string_make((const uint8_t*)fn, (size_t)n));
		}
	}
	const dd_string baseline = ld_string_buf_text(&base_buf);
	const char* added = "void buildIndex()\n{\n\twork();\n}\nvoid merge_index()\n{\n\twork();\n}\n";
	ld_string_buf cur_buf = ld_string_buf_make(dd_arena_bytes(arena, baseline.len + strlen(added) + 1));
	ld_string_buf_add(&cur_buf, baseline);
	ld_string_buf_add(&cur_buf, text(added));
	const rt_signal_input in = make_input("src/index.cpp", baseline, ld_string_buf_text(&cur_buf));
	const rt_signal_limits lim = rt_signal_default_limits();
	rt_file_report r;
	if (rt_signals_analyse_file(&in, &lim, arena, NULL, &r) == DD_OK)
	{
		const rt_signal* drift = expect_only_signal(run, &r, RT_SIG_NAMING_DRIFT);
		if (drift != NULL)
		{
			rt_test_expect_equal_string(run, text("buildIndex"), drift->symbol, text("drift symbol"));
			rt_test_expect_equal_string(run, text("buildIndex breaks this file's snake_case naming"), drift->message,
			                            text("drift message"));
			rt_test_expect_equal_i64(run, 20, drift->line, text("drift line"));
		}
	}

	rt_file_report few;
	if (analyse_one(run, "src/index.cpp", "void load_index()\n{\n\twork();\n}\n",
	                "void load_index()\n{\n\twork();\n}\nvoid buildIndex()\n{\n\twork();\n}\n", &few))
	{
		expect_no_signal(run, &few, RT_SIG_NAMING_DRIFT);
	}
}

static void should_order_signals_by_severity_then_line(rt_test_run* run)
{
	rt_file_report r;
	if (!analyse_one(run, "src/mixed.cpp", "",
	                 "// TODO: later\nint a = 0;\nint b = 0; // NOLINT\nvoid f()\n{\n"
	                 "\ttry { g(); } catch (...) {}\n}\n",
	                 &r))
	{
		return;
	}
	if (rt_test_expect_equal_size(run, 3, r.signals.len, text("three ordered signals")))
	{
		rt_test_expect_equal_string(run, text("error_swallowed"), rt_signal_kind_name(r.signals.p[0].kind),
		                            text("first is warning"));
		rt_test_expect_equal_string(run, text("suppression_added"), rt_signal_kind_name(r.signals.p[1].kind),
		                            text("second is caution"));
		rt_test_expect_equal_string(run, text("todo_added"), rt_signal_kind_name(r.signals.p[2].kind),
		                            text("third is info"));
	}
}

typedef struct fake_ws_file
{
	dd_string path;
	dd_string text;
	bool active;
} fake_ws_file;

typedef struct fake_ws
{
	fake_ws_file files[8];
	size_t count;
	size_t asked_count;
} fake_ws;

static void ws_set(fake_ws* ws, const char* path, const dd_string content)
{
	const dd_string key = text(path);
	for (size_t i = 0; i < ws->count; ++i)
	{
		if (dd_string_eq(ws->files[i].path, key))
		{
			ws->files[i].text = content;
			ws->files[i].active = true;
			return;
		}
	}
	if (ws->count < sizeof ws->files / sizeof ws->files[0])
	{
		ws->files[ws->count++] = (fake_ws_file){key, content, true};
	}
}

static void ws_erase(fake_ws* ws, const char* path)
{
	const dd_string key = text(path);
	for (size_t i = 0; i < ws->count; ++i)
	{
		if (dd_string_eq(ws->files[i].path, key))
		{
			ws->files[i].active = false;
		}
	}
}

static dd_status ws_files_containing(void* ctx, const dd_string needle, dd_arena* arena, dd_view_string* out)
{
	fake_ws* ws = ctx;
	++ws->asked_count;
	dd_string* hits = dd_arena_array(arena, ws->count == 0 ? 1 : ws->count, sizeof *hits, _Alignof(dd_string));
	if (hits == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < ws->count; ++i)
	{
		if (ws->files[i].active && str_contains(ws->files[i].text, needle))
		{
			hits[n++] = ws->files[i].path;
		}
	}
	*out = ld_view_string_make(hits, n);
	return DD_OK;
}

static bool ws_read_file(void* ctx, const dd_string rel_path, dd_arena* arena, dd_string* out)
{
	(void)arena;
	const fake_ws* ws = ctx;
	for (size_t i = 0; i < ws->count; ++i)
	{
		if (ws->files[i].active && dd_string_eq(ws->files[i].path, rel_path))
		{
			*out = ws->files[i].text;
			return true;
		}
	}
	return false;
}

static bool ws_file_exists(void* ctx, const dd_string rel_path)
{
	const fake_ws* ws = ctx;
	for (size_t i = 0; i < ws->count; ++i)
	{
		if (ws->files[i].active && dd_string_eq(ws->files[i].path, rel_path))
		{
			return true;
		}
	}
	return false;
}

static rt_signal_queries ws_queries(fake_ws* ws)
{
	rt_signal_queries q;
	memset(&q, 0, sizeof q);
	q.ctx = ws;
	q.files_containing = ws_files_containing;
	q.read_file = ws_read_file;
	q.file_exists = ws_file_exists;
	q.report_untested = true;
	q.min_clone_lines = 6;
	q.max_clone_queries = 200;
	return q;
}

static const char drawn_block[] =
    "\tconst auto width = layout.columns * cell_width + padding;\n"
    "\tconst auto height = layout.rows * cell_height + padding;\n"
    "\tauto surface = create_surface(width, height, pixel_format::bgra);\n"
    "\tsurface.clear(theme.background_color);\n"
    "\tfor (const auto& tile : layout.tiles) surface.draw(tile.bitmap, tile.origin);\n"
    "\tsurface.flush_pending_operations();\n"
    "\treturn surface;\n";

static void should_tell_moved_code_from_copied_code(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const rt_signal_limits lim = rt_signal_default_limits();

	const dd_string old_place = fmt_join(arena, "surface render_old(const grid& layout)\n{\n", drawn_block,
	                                     "}\n\nint keep() { return 1; }\n");
	const dd_string old_after = text("int keep() { return 1; }\n");
	const dd_string new_place =
	    fmt_join(arena, "// Rendering lives here now\nsurface render(const grid& layout)\n{\n", drawn_block, "}\n");
	const dd_string util =
	    fmt_join(arena, "#include \"util.h\"\n\nsurface paint_grid(const grid& layout)\n{\n", drawn_block, "}\n");
	const dd_string feature_before = text("int feature()\n{\n\treturn 0;\n}\n");
	const dd_string feature_after =
	    fmt_join(arena, "int feature()\n{\n\treturn 0;\n}\n\nsurface feature_view(const grid& layout)\n{\n",
	             drawn_block, "}\n");

	fake_ws ws;
	memset(&ws, 0, sizeof ws);
	ws_set(&ws, "src/old_place.cpp", old_after);
	ws_set(&ws, "src/new_place.cpp", new_place);
	ws_set(&ws, "src/util.cpp", util);
	ws_set(&ws, "src/feature.cpp", feature_after);

	const rt_signal_input inputs[3] = {
		make_input("src/old_place.cpp", old_place, old_after),
		make_input("src/new_place.cpp", (dd_string){0}, new_place),
		make_input("src/feature.cpp", feature_before, feature_after),
	};
	rt_file_report reports[3];
	const rt_signal_queries q = ws_queries(&ws);
	if (!rt_test_expect_true(run, rt_signals_analyse_change(inputs, 3, &q, &lim, arena, NULL, reports) == DD_OK,
	                         text("clone change analyses")))
	{
		return;
	}

	const rt_signal* moved = expect_only_signal(run, &reports[1], RT_SIG_CODE_MOVED);
	if (moved != NULL)
	{
		rt_test_expect_equal_string(run, text("src/old_place.cpp"), moved->other_path, text("moved other_path"));
		rt_test_expect_equal_i64(run, 2, moved->other_line, text("the first moved line in the old file's baseline"));
		rt_test_expect_equal_i64(run, 3, moved->line, text("moved line"));
		rt_test_expect_equal_string(run, text("7 lines moved from src/old_place.cpp"), moved->message,
		                            text("moved message"));
		rt_test_expect_equal_string(run, text("render"), moved->symbol, text("moved symbol"));
	}
	expect_no_signal(run, &reports[1], RT_SIG_CODE_COPIED);

	const rt_signal* copied = expect_only_signal(run, &reports[2], RT_SIG_CODE_COPIED);
	if (copied != NULL)
	{
		rt_test_expect_equal_string(run, text("src/new_place.cpp"), copied->other_path,
		                            text("the copy came first in this change"));
		rt_test_expect_true(run, copied->level == RT_SIGNAL_CAUTION, text("a copy is a caution"));
		rt_test_expect_equal_i64(run, 7, copied->line, text("copied line"));
		rt_test_expect_equal_string(run, text("7 lines copied from src/new_place.cpp"), copied->message,
		                            text("copied message"));
	}

	ws_erase(&ws, "src/new_place.cpp");
	rt_file_report alone_report;
	if (rt_signals_analyse_change(&inputs[2], 1, &q, &lim, arena, NULL, &alone_report) == DD_OK)
	{
		const rt_signal* from_util = expect_only_signal(run, &alone_report, RT_SIG_CODE_COPIED);
		if (from_util != NULL)
		{
			rt_test_expect_equal_string(run, text("src/util.cpp"), from_util->other_path, text("util copy path"));
			rt_test_expect_equal_i64(run, 4, from_util->other_line, text("util copy other_line"));
		}
	}

	rt_signal_queries capped = q;
	capped.max_clone_queries = 0;
	ws.asked_count = 0;
	rt_file_report capped_report;
	if (rt_signals_analyse_change(&inputs[2], 1, &capped, &lim, arena, NULL, &capped_report) == DD_OK)
	{
		expect_no_signal(run, &capped_report, RT_SIG_CODE_COPIED);
		rt_test_expect_equal_size(run, 0, ws.asked_count, text("no query past the cap"));
	}

	const dd_string num = numbered_lines(arena, "\t", 12);
	ld_string_buf top_buf = ld_string_buf_make(dd_arena_bytes(arena, num.len + 512));
	ld_string_buf_add(&top_buf, text("surface draw(const grid& layout)\n{\n"));
	ld_string_buf_add(&top_buf, text(drawn_block));
	ld_string_buf_add(&top_buf, text("}\nint other()\n{\n"));
	ld_string_buf_add(&top_buf, num);
	ld_string_buf_add(&top_buf, text("}\n"));

	ld_string_buf bot_buf = ld_string_buf_make(dd_arena_bytes(arena, num.len + 512));
	ld_string_buf_add(&bot_buf, text("int other()\n{\n"));
	ld_string_buf_add(&bot_buf, num);
	ld_string_buf_add(&bot_buf, text("}\nsurface draw(const grid& layout)\n{\n"));
	ld_string_buf_add(&bot_buf, text(drawn_block));
	ld_string_buf_add(&bot_buf, text("}\n"));

	const rt_signal_input reordered =
	    make_input("src/draw.cpp", ld_string_buf_text(&top_buf), ld_string_buf_text(&bot_buf));
	fake_ws empty_ws;
	memset(&empty_ws, 0, sizeof empty_ws);
	const rt_signal_queries empty_q = ws_queries(&empty_ws);
	rt_file_report reordered_report;
	if (rt_signals_analyse_change(&reordered, 1, &empty_q, &lim, arena, NULL, &reordered_report) == DD_OK)
	{
		const rt_signal* within = expect_only_signal(run, &reordered_report, RT_SIG_CODE_MOVED);
		if (within != NULL)
		{
			rt_test_expect_equal_string(run, text("9 lines moved within the file"), within->message,
			                            text("moved within message"));
			rt_test_expect_equal_string(run, text("src/draw.cpp"), within->other_path, text("moved within path"));
			rt_test_expect_equal_i64(run, 0, within->other_line, text("moved within other_line"));
			rt_test_expect_equal_i64(run, 15, within->line, text("moved within line"));
		}
		expect_no_signal(run, &reordered_report, RT_SIG_CODE_COPIED);
	}
}

static dd_status tests_ref_parse_header(void* ctx, const dd_string name, dd_arena* arena, dd_view_string* out)
{
	(void)ctx;
	if (dd_string_eq(name, text("parse_header")))
	{
		dd_string* p = dd_arena_array(arena, 1, sizeof *p, _Alignof(dd_string));
		if (p == NULL)
		{
			return DD_NO_MEMORY;
		}
		p[0] = text("tests/calc_tests.cpp");
		*out = ld_view_string_make(p, 1);
		return DD_OK;
	}
	*out = ld_view_string_make(NULL, 0);
	return DD_OK;
}

static void should_find_untested_functions_and_unresolved_imports(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const rt_signal_limits lim = rt_signal_default_limits();
	fake_ws ws;
	memset(&ws, 0, sizeof ws);
	ws_set(&ws, "src/present.h", (dd_string){0});
	ws_set(&ws, "web/here.ts", (dd_string){0});
	ws_set(&ws, "pkg/utils.py", (dd_string){0});
	rt_signal_queries q = ws_queries(&ws);
	q.tests_referencing = tests_ref_parse_header;

	const rt_signal_input inputs[4] = {
		make_input("src/calc.cpp", text("#include \"present.h\"\n"),
		           text("#include \"present.h\"\n#include \"missing.h\"\n#include <vector>\n"
		                "int compute_total(int a)\n{\n\treturn a * 2;\n}\n"
		                "int parse_header(int b)\n{\n\treturn b + 1;\n}\n"
		                "int main()\n{\n\treturn compute_total(1);\n}\n")),
		make_input("web/app.ts", (dd_string){0},
		           text("import { a } from './gone';\nimport { b } from './here';\nimport c from 'react';\n")),
		make_input("pkg/mod.py", (dd_string){0}, text("from .utils import x\nfrom .nothing import y\nimport os\n")),
		make_input("tests/calc_tests.cpp", (dd_string){0},
		           text("#include \"nowhere.h\"\nstatic void untested_helper()\n{\n\trun();\n}\n")),
	};
	rt_file_report reports[4];
	if (!rt_test_expect_true(run, rt_signals_analyse_change(inputs, 4, &q, &lim, arena, NULL, reports) == DD_OK,
	                         text("untested and imports analyse")))
	{
		return;
	}

	const rt_signal* untested = expect_only_signal(run, &reports[0], RT_SIG_UNTESTED_CHANGE);
	if (untested != NULL)
	{
		rt_test_expect_equal_string(run, text("compute_total"), untested->symbol,
		                            text("parse_header has a test and main is too general"));
		rt_test_expect_equal_string(run, text("no test mentions compute_total"), untested->message,
		                            text("untested message"));
		rt_test_expect_equal_i64(run, 3, untested->line, text("untested line"));
	}

	const rt_signal* inc = expect_only_signal(run, &reports[0], RT_SIG_IMPORT_UNRESOLVED);
	if (inc != NULL)
	{
		rt_test_expect_equal_string(run, text("include \"missing.h\" not found"), inc->message, text("cpp include"));
		rt_test_expect_equal_i64(run, 1, inc->line, text("cpp include line"));
	}

	const rt_signal* ts_inc = expect_only_signal(run, &reports[1], RT_SIG_IMPORT_UNRESOLVED);
	if (ts_inc != NULL)
	{
		rt_test_expect_equal_string(run, text("import './gone' not found"), ts_inc->message, text("ts import"));
	}
	const rt_signal* py_inc = expect_only_signal(run, &reports[2], RT_SIG_IMPORT_UNRESOLVED);
	if (py_inc != NULL)
	{
		rt_test_expect_equal_string(run, text("import .nothing not found"), py_inc->message, text("py import"));
	}
	const rt_signal* test_inc = expect_only_signal(run, &reports[3], RT_SIG_IMPORT_UNRESOLVED);
	if (test_inc != NULL)
	{
		rt_test_expect_equal_string(run, text("include \"nowhere.h\" not found"), test_inc->message,
		                            text("test include"));
	}
	expect_no_signal(run, &reports[3], RT_SIG_UNTESTED_CHANGE);

	rt_signal_queries unchecked = ws_queries(&ws);
	unchecked.file_exists = NULL;
	rt_file_report quiet[4];
	if (rt_signals_analyse_change(inputs, 4, &unchecked, &lim, arena, NULL, quiet) == DD_OK)
	{
		expect_no_signal(run, &quiet[0], RT_SIG_IMPORT_UNRESOLVED);
		expect_no_signal(run, &quiet[0], RT_SIG_UNTESTED_CHANGE);
	}
}

static void should_note_a_large_change(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	rt_signal_limits lim = rt_signal_default_limits();
	lim.large_change_lines = 5;
	const dd_string many = numbered_lines(arena, "", 6);
	const rt_signal_input inputs[2] = {
		make_input("src/big.cpp", text("int a = 0;\n"), many),
		make_input("src/small.cpp", text("int a = 0;\n"), text("int a = 1;\n")),
	};
	rt_file_report reports[2];
	if (!rt_test_expect_true(run, rt_signals_analyse_change(inputs, 2, NULL, &lim, arena, NULL, reports) == DD_OK,
	                         text("large change analyses")))
	{
		return;
	}
	const rt_signal* large = expect_only_signal(run, &reports[0], RT_SIG_LARGE_CHANGE);
	if (large != NULL)
	{
		rt_test_expect_equal_i64(run, -1, large->line, text("large change line"));
		rt_test_expect_equal_string(run, text("6 lines added, 1 removed"), large->message,
		                            text("large change message"));
	}
	expect_no_signal(run, &reports[1], RT_SIG_LARGE_CHANGE);
}

static void should_name_the_reason_in_the_message_line_case(dd_test* t)
{
	rt_test_case(t, should_name_the_reason_in_the_message_line);
}

static void should_lex_each_text_once_per_analysis_case(dd_test* t)
{
	rt_test_case(t, should_lex_each_text_once_per_analysis);
}

static void should_name_every_kind_case(dd_test* t)
{
	rt_test_case(t, should_name_every_kind);
}

static void should_count_changed_lines_across_line_endings_case(dd_test* t)
{
	rt_test_case(t, should_count_changed_lines_across_line_endings);
}

static void should_count_every_line_of_a_new_or_deleted_file_case(dd_test* t)
{
	rt_test_case(t, should_count_every_line_of_a_new_or_deleted_file);
}

static void should_report_complexity_rising_in_a_changed_function_case(dd_test* t)
{
	rt_test_case(t, should_report_complexity_rising_in_a_changed_function);
}

static void should_flag_a_new_complex_long_and_deep_function_case(dd_test* t)
{
	rt_test_case(t, should_flag_a_new_complex_long_and_deep_function);
}

static void should_pair_overloads_and_report_a_removed_function_case(dd_test* t)
{
	rt_test_case(t, should_pair_overloads_and_report_a_removed_function);
}

static void should_catch_a_body_hollowed_to_a_stub_case(dd_test* t)
{
	rt_test_case(t, should_catch_a_body_hollowed_to_a_stub);
}

static void should_catch_removed_and_loosened_assertions_case(dd_test* t)
{
	rt_test_case(t, should_catch_removed_and_loosened_assertions);
}

static void should_catch_an_edited_expectation_case(dd_test* t)
{
	rt_test_case(t, should_catch_an_edited_expectation);
}

static void should_catch_skipped_tests_case(dd_test* t)
{
	rt_test_case(t, should_catch_skipped_tests);
}

static void should_flag_assertion_free_and_mock_heavy_tests_case(dd_test* t)
{
	rt_test_case(t, should_flag_assertion_free_and_mock_heavy_tests);
}

static void should_report_a_deleted_test_file_case(dd_test* t)
{
	rt_test_case(t, should_report_a_deleted_test_file);
}

static void should_catch_a_special_case_for_a_test_in_source_case(dd_test* t)
{
	rt_test_case(t, should_catch_a_special_case_for_a_test_in_source);
}

static void should_catch_swallowed_errors_but_not_handled_ones_case(dd_test* t)
{
	rt_test_case(t, should_catch_swallowed_errors_but_not_handled_ones);
}

static void should_catch_suppressions_case(dd_test* t)
{
	rt_test_case(t, should_catch_suppressions);
}

static void should_catch_stubs_and_new_todos_but_not_old_ones_case(dd_test* t)
{
	rt_test_case(t, should_catch_stubs_and_new_todos_but_not_old_ones);
}

static void should_mask_secrets_in_evidence_case(dd_test* t)
{
	rt_test_case(t, should_mask_secrets_in_evidence);
}

static void should_read_prose_and_configuration_files_case(dd_test* t)
{
	rt_test_case(t, should_read_prose_and_configuration_files);
}

static void should_note_hard_coded_values_outside_tests_case(dd_test* t)
{
	rt_test_case(t, should_note_hard_coded_values_outside_tests);
}

static void should_note_narrating_comments_case(dd_test* t)
{
	rt_test_case(t, should_note_narrating_comments);
}

static void should_note_naming_drift_case(dd_test* t)
{
	rt_test_case(t, should_note_naming_drift);
}

static void should_order_signals_by_severity_then_line_case(dd_test* t)
{
	rt_test_case(t, should_order_signals_by_severity_then_line);
}

static void should_tell_moved_code_from_copied_code_case(dd_test* t)
{
	rt_test_case(t, should_tell_moved_code_from_copied_code);
}

static void should_find_untested_functions_and_unresolved_imports_case(dd_test* t)
{
	rt_test_case(t, should_find_untested_functions_and_unresolved_imports);
}

static void should_note_a_large_change_case(dd_test* t)
{
	rt_test_case(t, should_note_a_large_change);
}

static const dd_test_case cases[] = {
	{"should_name_the_reason_in_the_message_line", should_name_the_reason_in_the_message_line_case},
	{"should_lex_each_text_once_per_analysis", should_lex_each_text_once_per_analysis_case},
	{"should_name_every_kind", should_name_every_kind_case},
	{"should_count_changed_lines_across_line_endings", should_count_changed_lines_across_line_endings_case},
	{"should_count_every_line_of_a_new_or_deleted_file", should_count_every_line_of_a_new_or_deleted_file_case},
	{"should_report_complexity_rising_in_a_changed_function",
	 should_report_complexity_rising_in_a_changed_function_case},
	{"should_flag_a_new_complex_long_and_deep_function", should_flag_a_new_complex_long_and_deep_function_case},
	{"should_pair_overloads_and_report_a_removed_function", should_pair_overloads_and_report_a_removed_function_case},
	{"should_catch_a_body_hollowed_to_a_stub", should_catch_a_body_hollowed_to_a_stub_case},
	{"should_catch_removed_and_loosened_assertions", should_catch_removed_and_loosened_assertions_case},
	{"should_catch_an_edited_expectation", should_catch_an_edited_expectation_case},
	{"should_catch_skipped_tests", should_catch_skipped_tests_case},
	{"should_flag_assertion_free_and_mock_heavy_tests", should_flag_assertion_free_and_mock_heavy_tests_case},
	{"should_report_a_deleted_test_file", should_report_a_deleted_test_file_case},
	{"should_catch_a_special_case_for_a_test_in_source", should_catch_a_special_case_for_a_test_in_source_case},
	{"should_catch_swallowed_errors_but_not_handled_ones", should_catch_swallowed_errors_but_not_handled_ones_case},
	{"should_catch_suppressions", should_catch_suppressions_case},
	{"should_catch_stubs_and_new_todos_but_not_old_ones", should_catch_stubs_and_new_todos_but_not_old_ones_case},
	{"should_mask_secrets_in_evidence", should_mask_secrets_in_evidence_case},
	{"should_read_prose_and_configuration_files", should_read_prose_and_configuration_files_case},
	{"should_note_hard_coded_values_outside_tests", should_note_hard_coded_values_outside_tests_case},
	{"should_note_narrating_comments", should_note_narrating_comments_case},
	{"should_note_naming_drift", should_note_naming_drift_case},
	{"should_order_signals_by_severity_then_line", should_order_signals_by_severity_then_line_case},
	{"should_tell_moved_code_from_copied_code", should_tell_moved_code_from_copied_code_case},
	{"should_find_untested_functions_and_unresolved_imports",
	 should_find_untested_functions_and_unresolved_imports_case},
	{"should_note_a_large_change", should_note_a_large_change_case},
};

const dd_test_suite rt_signals_suite = {"signals", cases, sizeof cases / sizeof cases[0]};
