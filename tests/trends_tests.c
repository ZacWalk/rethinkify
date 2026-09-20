// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The trends cases (tests_trends.cpp): git's cat-file answers, the weekly measures of a synthetic history read through a fake
// object reader, and repositories' trends merged for a workspace. No case starts git.

#include "rt_trends.h"

#include "rt_test_support.h"

#include "rt_alloc.h"
#include "rt_code.h"
#include "rt_git.h"
#include "rt_util.h"

#include <stdio.h>
#include <string.h>

// ---- Building texts -----------------------------------------------------------------------------------------------------

typedef struct text_out
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
} text_out;

static text_out text_start(dd_arena* arena)
{
	const text_out o = {arena, NULL, 0, 0};
	return o;
}

static void put(text_out* o, const dd_string s)
{
	if (o->len + s.len + 1 > o->cap)
	{
		size_t cap = o->cap == 0 ? 256 : o->cap;
		while (o->len + s.len + 1 > cap)
		{
			cap *= 2;
		}
		uint8_t* grown = dd_arena_grow(o->arena, o->p, o->cap, cap, 1);
		if (grown == NULL)
		{
			return;
		}
		o->p = grown;
		o->cap = cap;
	}
	if (s.len > 0)
	{
		memcpy(o->p + o->len, s.p, s.len);
	}
	o->len += s.len;
	o->p[o->len] = 0;
}

static void put_c(text_out* o, const char* s)
{
	put(o, dd_string_cstr(s));
}

static dd_string text_of(const text_out* o)
{
	return dd_string_make(o->p, o->len);
}

static dd_string cstr(const char* s)
{
	return dd_string_cstr(s);
}

static void count(rt_test_run* run, const int64_t expected, const int64_t actual, const char* message)
{
	rt_test_expect_equal_i64(run, expected, actual, cstr(message));
}

static void check(rt_test_run* run, const bool value, const char* message)
{
	rt_test_expect_true(run, value, cstr(message));
}

// The Monday of the week holding 2025-12-10, in days since 1601, so a case places its commits in known weeks
static uint32_t test_monday(void)
{
	const uint32_t day = (uint32_t)rt_code_unix_to_day(1765324800);
	return day - day % 7;
}

// A commit as git log writes it, at noon on its day, with numstat's "added\tremoved\tpath" for each file
static void commit(text_out* log, const char* hash, const uint32_t day, const char* const* numstat, const size_t n)
{
	const int64_t unix_epoch = (int64_t)rt_code_unix_to_day(86400) - 1;
	char line[128];
	(void)snprintf(line, sizeof line, "@%s\t%" PRId64 "\tdev\tchange\n", hash,
	               ((int64_t)day - unix_epoch) * 86400 + 12 * 3600);
	put_c(log, line);
	for (size_t i = 0; i < n; ++i)
	{
		put_c(log, numstat[i]);
		put_c(log, "\n");
	}
}

// The histories block of one repository read from log; freed with rt_block_free
static const dd_block* test_history(rt_test_run* run, const dd_string log)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string path = rt_host_is_windows() ? cstr("C:\\repo") : cstr("/repo");
	rt_git_parser* parser = NULL;
	if (rt_git_parser_init(&parser, arena, cstr("repo"), path) != DD_OK)
	{
		check(run, false, "a parser starts");
		return NULL;
	}
	size_t pos = 0;
	while (pos < log.len)
	{
		size_t end = pos;
		while (end < log.len && log.p[end] != '\n')
		{
			++end;
		}
		(void)rt_git_parse_line(parser, dd_string_make(log.p + pos, end - pos));
		pos = end + 1;
	}
	const dd_block* histories = NULL;
	rt_git_parser* parsers[1] = {parser};
	if (rt_git_parser_finish(parser, 0, (int32_t)test_monday() + 100) != DD_OK ||
	    rt_git_pack(parsers, 1, &histories) != DD_OK)
	{
		check(run, false, "the history packs");
		return NULL;
	}
	return histories;
}

static const rt_git_repo_info* repo_of(const dd_block* histories)
{
	return histories != NULL && rt_git_repo_count(histories) > 0 ? rt_git_repo_at(histories, 0) : NULL;
}

// A function of Cognitive Complexity 17 - three nested ifs around a loop around an if with && then || - and one more for
// each extra if at its top level
static dd_string tangle(dd_arena* arena, const int32_t extra_ifs)
{
	text_out o = text_start(arena);
	put_c(&o, "int tangle(int a, int b, int c)\n"
	          "{\n"
	          "\tif (a)\n"
	          "\t{\n"
	          "\t\tif (b)\n"
	          "\t\t{\n"
	          "\t\t\tif (c)\n"
	          "\t\t\t{\n"
	          "\t\t\t\twhile (a > b)\n"
	          "\t\t\t\t{\n"
	          "\t\t\t\t\tif (a && b || c)\n"
	          "\t\t\t\t\t{\n"
	          "\t\t\t\t\t\ta--;\n"
	          "\t\t\t\t\t}\n"
	          "\t\t\t\t}\n"
	          "\t\t\t}\n"
	          "\t\t}\n"
	          "\t}\n");
	for (int32_t i = 0; i < extra_ifs; ++i)
	{
		put_c(&o, "\tif (b)\n\t{\n\t\ta++;\n\t}\n");
	}
	put_c(&o, "\treturn a;\n}\n");
	return text_of(&o);
}

// ---- A fake object reader -----------------------------------------------------------------------------------------------

// Texts by "<rev>:<path>", as cat-file would give them, counting what was asked for
typedef struct fake_object
{
	const char* key;
	dd_string text;
} fake_object;

typedef struct fake_objects
{
	const fake_object* items;
	size_t count;
	int32_t reads;
} fake_objects;

static bool fake_read(void* ctx, const dd_string rev, const dd_string path, dd_arena* scratch, dd_string* text)
{
	fake_objects* f = ctx;
	++f->reads;
	for (size_t i = 0; i < f->count; ++i)
	{
		const dd_string key = cstr(f->items[i].key);
		if (key.len == rev.len + 1 + path.len && memcmp(key.p, rev.p, rev.len) == 0 && key.p[rev.len] == ':' &&
		    memcmp(key.p + rev.len + 1, path.p, path.len) == 0)
		{
			*text = dd_arena_string(scratch, f->items[i].text);
			return true;
		}
	}
	return false;
}

// ---- The cases ----------------------------------------------------------------------------------------------------------

static void should_parse_cat_file_batch_headers(rt_test_run* run)
{
	rt_git_batch_header blob;
	memset(&blob, 0, sizeof blob);
	check(run, rt_git_parse_batch_header(cstr("0123456789abcdef0123456789abcdef01234567 blob 1234"), &blob),
	      "a blob's header");
	rt_test_expect_equal_string(run, cstr("0123456789abcdef0123456789abcdef01234567"), blob.object,
	                            cstr("names the object"));
	rt_test_expect_equal_string(run, cstr("blob"), blob.type, cstr("and its type"));
	count(run, 1234, (int64_t)blob.size, "and its size");
	check(run, !blob.missing, "which git has");

	rt_git_batch_header tree;
	memset(&tree, 0, sizeof tree);
	check(run,
	      rt_git_parse_batch_header(cstr("89abcdef tree 37"), &tree) && dd_string_eq(tree.type, cstr("tree")) &&
	          tree.size == 37 && !tree.missing,
	      "a tree's header");

	rt_git_batch_header missing;
	memset(&missing, 0, sizeof missing);
	check(run, rt_git_parse_batch_header(cstr("HEAD^:src/no such file.cpp missing"), &missing) && missing.missing,
	      "an object git does not have");
	rt_test_expect_equal_string(run, cstr("HEAD^:src/no such file.cpp"), missing.object,
	                            cstr("names the request, spaces and all"));

	rt_git_batch_header ambiguous;
	memset(&ambiguous, 0, sizeof ambiguous);
	check(run,
	      rt_git_parse_batch_header(cstr("abc123 ambiguous"), &ambiguous) && ambiguous.missing &&
	          dd_string_eq(ambiguous.object, cstr("abc123")),
	      "an ambiguous name is missing too");

	static const char* const garbage[] = {"",           "fatal: not a git repository", "abc blob", "abc blob 12x",
	                                      "abc blob -1", "abc thing 12", " blob 12", "abc blob 12 more"};
	for (size_t i = 0; i < sizeof garbage / sizeof garbage[0]; ++i)
	{
		rt_git_batch_header header;
		memset(&header, 0, sizeof header);
		char message[96];
		(void)snprintf(message, sizeof message, "no header: '%s'", garbage[i]);
		check(run, !rt_git_parse_batch_header(cstr(garbage[i]), &header), message);
	}
}

static dd_string joined(rt_test_run* run, const dd_string repo)
{
	dd_arena* arena = rt_test_arena(run);
	dd_slice_string args;
	if (rt_git_batch_arguments(repo, arena, &args) != DD_OK)
	{
		return cstr("");
	}
	text_out o = text_start(arena);
	for (size_t i = 0; i < args.len; ++i)
	{
		if (i > 0)
		{
			put_c(&o, " ");
		}
		put(&o, args.p[i]);
	}
	return text_of(&o);
}

static void should_read_objects_with_git_read_only(rt_test_run* run)
{
	rt_test_expect_equal_string(
	    run, cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false cat-file --batch"),
	    joined(run, rt_host_is_windows() ? cstr("C:\\repo") : cstr("/repo")),
	    cstr("takes no lock, starts no monitor and only reads objects"));
	if (!rt_host_is_windows())
	{
		rt_test_expect_equal_string(run,
		                            cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c "
		                                 "core.autocrlf=true cat-file --batch"),
		                            joined(run, cstr("/mnt/c/code/apps/dd")),
		                            cstr("with Git for Windows' line endings under WSL"));
	}
}

static void should_measure_complexity_duplication_and_assertions_by_week(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const uint32_t monday = test_monday();
	text_out log = text_start(arena);
	static const char* const c2[] = {"40\t5\tsrc/calc.cpp", "0\t2\ttests/calc_test.cpp", "92\t0\tsrc/long.cpp",
	                                 "3\t2\tsrc/huge.cpp", "4\t1\tdocs/notes.md"};
	static const char* const c1[] = {"9\t0\tsrc/calc.cpp", "6\t0\ttests/calc_test.cpp"};
	commit(&log, "c2", monday + 15, c2, 5);
	commit(&log, "c1", monday + 1, c1, 2);

	const dd_string calc_v1 = cstr("int grow(int x)\n"
	                               "{\n"
	                               "\treturn x;\n"
	                               "}\n"
	                               "\n"
	                               "int doomed(int x)\n"
	                               "{\n"
	                               "\treturn x > 0 ? x : -x;\n"
	                               "}\n");
	text_out calc = text_start(arena);
	put_c(&calc, "int grow(int x)\n"
	             "{\n"
	             "\tif (x > 0)\n"
	             "\t{\n"
	             "\t\tfor (int i = 0; i < x; ++i)\n"
	             "\t\t{\n"
	             "\t\t\tx += i;\n"
	             "\t\t}\n"
	             "\t}\n"
	             "\treturn x;\n"
	             "}\n\n");
	put(&calc, tangle(arena, 0));
	static const char* const twin_names[] = {"twin_a", "twin_b"};
	for (size_t i = 0; i < 2; ++i)
	{
		char twin[320];
		(void)snprintf(twin, sizeof twin,
		               "\nint %s(int value)\n{\n\tint alpha_value = value * 10 + 1;\n\tint beta_value = alpha_value + "
		               "2;\n\tint gamma_value = beta_value * 3;\n\tint delta_value = gamma_value - 4;\n\treturn "
		               "delta_value;\n}\n",
		               twin_names[i]);
		put_c(&calc, twin);
	}
	const dd_string calc_v2 = text_of(&calc);
	const dd_string test_v1 = cstr("void check_calc()\n"
	                               "{\n"
	                               "\tshould::is_equal(1, grow(1));\n"
	                               "\tshould::is_equal(2, grow(2));\n"
	                               "\tASSERT_EQ(3, grow(3));\n"
	                               "}\n");
	const dd_string test_v2 = cstr("void check_calc()\n"
	                               "{\n"
	                               "\tshould::is_equal(1, grow(1));\n"
	                               "}\n");
	text_out long_text = text_start(arena);
	put_c(&long_text, "int long_one(int x)\n{\n");
	for (int32_t i = 0; i < 88; ++i)
	{
		put_c(&long_text, "\tx += 1;\n");
	}
	put_c(&long_text, "\treturn x;\n}\n");
	text_out huge = text_start(arena);
	put(&huge, tangle(arena, 3));
	put_c(&huge, "// ");
	for (int32_t i = 0; i < 5000; ++i)
	{
		put_c(&huge, "x");
	}
	put_c(&huge, "\n");

	const fake_object items[] = {
	    {"c1:src/calc.cpp", calc_v1},
	    {"c1:tests/calc_test.cpp", test_v1},
	    {"c2^:src/calc.cpp", calc_v1},
	    {"c2:src/calc.cpp", calc_v2},
	    {"c2^:tests/calc_test.cpp", test_v1},
	    {"c2:tests/calc_test.cpp", test_v2},
	    {"c2:src/long.cpp", text_of(&long_text)},
	    // Over the limit below, so passed over: neither grown by three nor deleted
	    {"c2^:src/huge.cpp", tangle(arena, 0)},
	    {"c2:src/huge.cpp", text_of(&huge)},
	    {"c2:docs/notes.md", cstr("Notes\n")},
	};
	fake_objects objects = {items, sizeof items / sizeof items[0], 0};
	rt_trends_limits lim = rt_trends_default_limits();
	lim.max_file_bytes = 4096;
	const dd_block* history = test_history(run, text_of(&log));
	rt_trends_model m;
	check(run,
	      rt_trends_measure(history, repo_of(history), fake_read, &objects, &lim, NULL, NULL, arena, &m) == DD_OK,
	      "the trends measure");
	rt_block_free(history);

	check(run, m.error.len == 0 && !m.truncated, "reads the whole history");
	count(run, 2, m.commits_analysed, "both commits");
	count(run, 7, m.files_read, "the texts of code files that fit, old and new");
	count(run, 3, (int64_t)m.week_count, "a week for each, and the quiet one between");
	if (m.week_count != 3)
	{
		return;
	}
	count(run, monday, m.weeks[0].first_day, "from the Monday of the oldest commit's week");
	count(run, monday + 14, m.weeks[2].first_day, "to the newest's");
	count(run, 0, m.weeks[1].commits, "the quiet week counts nothing");

	const rt_trend_week* first = &m.weeks[0];
	count(run, 1, first->commits, "the first week's commit");
	count(run, 2, first->files, "touched two files");
	count(run, 15, first->added, "adding their lines");
	count(run, 1, first->complexity_added, "new functions add their whole complexity");
	count(run, 0, first->complex_functions, "none of them complex");
	count(run, 3, first->assertions_added, "a new test adds its assertions");
	count(run, 1, first->test_files, "in one test file");

	const rt_trend_week* last = &m.weeks[2];
	count(run, 5, last->files, "every file the commit touched");
	count(run, 139, last->added, "and every line numstat counted");
	count(run, 20, last->complexity_added, "a function growing by 3 and a new one of 17");
	count(run, 1, last->complexity_removed, "a removed function takes its complexity with it");
	count(run, 1, last->complex_functions, "the new function over the limit");
	count(run, 1, last->long_functions, "a function over 80 lines");
	count(run, 1, last->duplicate_blocks, "a copied block");
	count(run, 2, last->assertions_removed, "a test losing two assertions");
	count(run, 0, last->assertions_added, "and gaining none");
}

static void should_count_a_function_by_how_it_ends_its_week(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const uint32_t monday = test_monday();
	text_out log = text_start(arena);
	static const char* const c4[] = {"0\t30\tsrc/t.cpp"};
	static const char* const grow[] = {"4\t0\tsrc/t.cpp"};
	static const char* const c1[] = {"22\t0\tsrc/t.cpp"};
	commit(&log, "c4", monday + 10, c4, 1);
	commit(&log, "c3", monday + 8, grow, 1);
	commit(&log, "c2", monday + 2, grow, 1);
	commit(&log, "c1", monday, c1, 1);
	const fake_object items[] = {
	    {"c1:src/t.cpp", tangle(arena, 0)},  {"c2^:src/t.cpp", tangle(arena, 0)}, {"c2:src/t.cpp", tangle(arena, 1)},
	    {"c3^:src/t.cpp", tangle(arena, 1)}, {"c3:src/t.cpp", tangle(arena, 2)},  {"c4^:src/t.cpp", tangle(arena, 2)},
	};
	fake_objects objects = {items, sizeof items / sizeof items[0], 0};
	const dd_block* history = test_history(run, text_of(&log));
	rt_trends_model m;
	check(run, rt_trends_measure(history, repo_of(history), fake_read, &objects, NULL, NULL, NULL, arena, &m) == DD_OK,
	      "the trends measure");
	rt_block_free(history);

	count(run, 2, (int64_t)m.week_count, "two weeks");
	if (m.week_count != 2)
	{
		return;
	}
	count(run, 18, m.weeks[0].complexity_added, "added at 17, then grown by 1");
	count(run, 1, m.weeks[0].complex_functions, "is one complex function, however often it changed");
	count(run, 1, m.weeks[1].complexity_added, "grown by 1 again");
	count(run, 19, m.weeks[1].complexity_removed, "then deleted with all of it");
	count(run, 0, m.weeks[1].complex_functions, "so it does not end the week complex");
}

static void should_count_assertions_in_test_files_of_each_language(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	text_out log = text_start(arena);
	static const char* const c1[] = {"4\t0\ttests/integration.rs", "4\t0\tweb/app.spec.ts", "4\t0\tsrc/checks.cpp",
	                                 "3\t0\tlib/test_util.py", "7\t0\tTests/Calc.cs"};
	commit(&log, "c1", test_monday(), c1, 5);
	const fake_object items[] = {
	    {"c1:tests/integration.rs", cstr("fn adds() {\n    assert!(ready());\n    assert_eq!(2, add(1, 1));\n}\n")},
	    {"c1:web/app.spec.ts",
	     cstr("it('adds', () => {\n  expect(add(1, 1)).toBe(2);\n  expect(add(1, 2)).toBe(3);\n});\n")},
	    {"c1:src/checks.cpp", cstr("void check(int x)\n{\n\tASSERT_TRUE(x);\n}\n")},
	    {"c1:lib/test_util.py", cstr("def test_one(self):\n    assert one() == 1\n    self.assertEqual(two(), 2)\n")},
	    {"c1:Tests/Calc.cs",
	     cstr("class Calc\n{\n    void Adds()\n    {\n        Assert.Equal(2, Add(1, 1));\n    }\n}\n")},
	};
	fake_objects objects = {items, sizeof items / sizeof items[0], 0};
	const dd_block* history = test_history(run, text_of(&log));
	rt_trends_model m;
	check(run, rt_trends_measure(history, repo_of(history), fake_read, &objects, NULL, NULL, NULL, arena, &m) == DD_OK,
	      "the trends measure");
	rt_block_free(history);

	count(run, 1, (int64_t)m.week_count, "one week");
	if (m.week_count != 1)
	{
		return;
	}
	count(run, 7, m.weeks[0].assertions_added, "Rust, TypeScript, Python and C# assertions, none outside tests");
	count(run, 4, m.weeks[0].test_files, "a tests folder at the top, a spec, a test name, in any case");
}

static void should_count_early_churn_within_21_days(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const uint32_t monday = test_monday();
	text_out log = text_start(arena);
	static const char* const c4[] = {"0\t10\tsrc/a.cpp"};
	static const char* const c2[] = {"0\t20\tsrc/a.cpp", "0\t25\tsrc/b.cpp", "0\t100\tdocs/a.md"};
	static const char* const c1[] = {"50\t0\tsrc/a.cpp", "10\t0\tsrc/b.cpp", "100\t0\tdocs/a.md"};
	commit(&log, "c4", monday + 22, c4, 1);
	commit(&log, "c3", monday + 21, c4, 1);
	commit(&log, "c2", monday + 5, c2, 3);
	commit(&log, "c1", monday, c1, 3);
	const dd_block* history = test_history(run, text_of(&log));
	rt_trends_model m;
	check(run, rt_trends_measure(history, repo_of(history), NULL, NULL, NULL, NULL, NULL, arena, &m) == DD_OK,
	      "the trends measure");
	rt_block_free(history);

	count(run, 4, (int64_t)m.week_count, "four weeks");
	if (m.week_count != 4)
	{
		return;
	}
	count(run, 30, m.weeks[0].early_churn, "removed days after being added, no more than was added, in code");
	count(run, 0, m.weeks[1].early_churn + m.weeks[2].early_churn, "nothing in the quiet weeks");
	count(run, 10, m.weeks[3].early_churn, "removed 21 days on, but not 22");
	count(run, 145, m.weeks[0].removed, "every file's lines count in the week's own totals");
}

static void should_bound_the_history_it_reads(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const uint32_t monday = test_monday();
	text_out log = text_start(arena);
	for (uint32_t i = 5; i-- > 0;)
	{
		char file[32];
		char hash[16];
		(void)snprintf(file, sizeof file, "1\t0\tsrc/f%" PRIu32 ".cpp", i);
		(void)snprintf(hash, sizeof hash, "c%" PRIu32, i);
		const char* const numstat[] = {file};
		commit(&log, hash, monday + i * 7 + 2, numstat, 1);
	}
	const dd_block* history = test_history(run, text_of(&log));
	const rt_git_repo_info* repo = repo_of(history);

	rt_trends_limits few = rt_trends_default_limits();
	few.max_commits = 3;
	rt_trends_model by_commits;
	(void)rt_trends_measure(history, repo, NULL, NULL, &few, NULL, NULL, arena, &by_commits);
	check(run, by_commits.truncated, "stops at the newest commits");
	count(run, 3, by_commits.commits_analysed, "as many as allowed");
	count(run, 3, (int64_t)by_commits.week_count, "in their weeks");
	count(run, monday + 14, by_commits.week_count > 0 ? by_commits.weeks[0].first_day : 0, "the newest three");

	rt_trends_limits recent = rt_trends_default_limits();
	recent.max_weeks = 2;
	rt_trends_model by_weeks;
	(void)rt_trends_measure(history, repo, NULL, NULL, &recent, NULL, NULL, arena, &by_weeks);
	check(run, by_weeks.truncated, "stops at the newest weeks");
	count(run, 2, by_weeks.commits_analysed, "taking their commits");
	count(run, 2, (int64_t)by_weeks.week_count, "and no more weeks");
	count(run, monday + 21, by_weeks.week_count > 0 ? by_weeks.weeks[0].first_day : 0,
	      "counted back from the newest commit's");

	rt_trends_model everything;
	(void)rt_trends_measure(history, repo, NULL, NULL, NULL, NULL, NULL, arena, &everything);
	check(run, !everything.truncated && everything.commits_analysed == 5, "reads a short history whole");
	rt_block_free(history);

	const dd_block* empty = test_history(run, cstr(""));
	rt_trends_model nothing;
	(void)rt_trends_measure(empty, repo_of(empty), NULL, NULL, NULL, NULL, NULL, arena, &nothing);
	check(run, nothing.week_count == 0, "and an empty one as nothing");
	rt_block_free(empty);

	fake_objects objects = {NULL, 0, 0};
	rt_trends_limits narrow = rt_trends_default_limits();
	narrow.max_files_per_commit = 2;
	text_out wide_log = text_start(arena);
	static const char* const w1[] = {"1\t0\tsrc/a.cpp", "1\t0\tsrc/b.cpp", "1\t0\tsrc/c.cpp", "1\t0\tREADME.md"};
	commit(&wide_log, "w1", monday, w1, 4);
	const dd_block* wide_history = test_history(run, text_of(&wide_log));
	rt_trends_model wide;
	(void)rt_trends_measure(wide_history, repo_of(wide_history), fake_read, &objects, &narrow, NULL, NULL, arena, &wide);
	rt_block_free(wide_history);
	count(run, 2, objects.reads, "reads as many of a commit's code files as allowed");
	count(run, 4, wide.week_count > 0 ? wide.weeks[0].files : 0, "and still counts every file it touched");
}

static bool cancel_after_one(void* ctx)
{
	int32_t* polls = ctx;
	return ++*polls > 1;
}

static void should_stop_trends_when_cancelled(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const uint32_t monday = test_monday();
	text_out log = text_start(arena);
	static const char* const numstat[] = {"1\t0\tsrc/a.cpp"};
	for (uint32_t i = 3; i >= 1; --i)
	{
		char hash[16];
		(void)snprintf(hash, sizeof hash, "c%" PRIu32, i);
		commit(&log, hash, monday + i, numstat, 1);
	}
	fake_objects objects = {NULL, 0, 0};
	int32_t polls = 0;
	const dd_block* history = test_history(run, text_of(&log));
	rt_trends_model m;
	(void)rt_trends_measure(history, repo_of(history), fake_read, &objects, NULL, cancel_after_one, &polls, arena, &m);
	rt_block_free(history);

	rt_test_expect_equal_string(run, cstr("cancelled"), m.error, cstr("says it was cancelled"));
	check(run, m.week_count == 0, "with nothing to show");
	count(run, 2, polls, "asking between commits");
	count(run, 1, m.commits_analysed, "after the newest");
	count(run, 1, objects.reads, "having read its file alone");
}

static void should_merge_repositories_week_by_week(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const uint32_t monday = test_monday();
	rt_trend_week a_weeks[2];
	memset(a_weeks, 0, sizeof a_weeks);
	a_weeks[0].first_day = monday;
	a_weeks[0].commits = 1;
	a_weeks[0].complexity_added = 2;
	a_weeks[1].first_day = monday + 7;
	a_weeks[1].commits = 2;
	a_weeks[1].early_churn = 5;
	rt_trend_week b_weeks[1];
	memset(b_weeks, 0, sizeof b_weeks);
	b_weeks[0].first_day = monday + 21;
	b_weeks[0].commits = 5;
	b_weeks[0].assertions_removed = 1;
	rt_trend_week c_weeks[1];
	memset(c_weeks, 0, sizeof c_weeks);
	c_weeks[0].first_day = monday + 7;
	c_weeks[0].commits = 1;
	c_weeks[0].early_churn = 3;

	rt_trends_model models[4];
	memset(models, 0, sizeof models);
	models[0].weeks = a_weeks;
	models[0].week_count = 2;
	models[0].commits_analysed = 3;
	models[0].files_read = 4;
	models[1].weeks = b_weeks;
	models[1].week_count = 1;
	models[1].commits_analysed = 5;
	models[1].truncated = true;
	models[2].weeks = c_weeks;
	models[2].week_count = 1;
	models[3].error = cstr("git did not start");

	rt_trends_model m;
	check(run, rt_trends_merge(models, 4, arena, &m) == DD_OK, "the models merge");
	count(run, 4, (int64_t)m.week_count, "every week from the oldest to the newest");
	if (m.week_count == 4)
	{
		count(run, monday + 14, m.weeks[2].first_day, "the quiet one included");
		count(run, 1, m.weeks[0].commits, "a week only one repository had");
		count(run, 3, m.weeks[1].commits, "a week two shared, summed");
		count(run, 8, m.weeks[1].early_churn, "in every measure");
		count(run, 2, m.weeks[0].complexity_added, "kept with its week");
		count(run, 1, m.weeks[3].assertions_removed, "to the newest week");
	}
	count(run, 8, m.commits_analysed, "commits summed");
	count(run, 4, m.files_read, "files summed");
	check(run, m.truncated, "truncated where any was");
	check(run, m.error.len == 0, "one repository git could not read leaves the others to show");

	rt_trends_model failure;
	(void)rt_trends_merge(&models[3], 1, arena, &failure);
	rt_test_expect_equal_string(run, cstr("git did not start"), failure.error,
	                            cstr("but says why when none could be read"));
	rt_trends_model none;
	(void)rt_trends_merge(NULL, 0, arena, &none);
	check(run, none.week_count == 0, "nothing merged is nothing");

	// The block the job hands the UI holds the merged model as it is
	const dd_block* block = rt_trends_pack(&m);
	size_t weeks = 0;
	const rt_trend_week* packed = rt_trends_weeks(block, &weeks);
	const rt_trends_block* header = rt_trends_header(block);
	check(run, packed != NULL && weeks == 4 && packed[1].commits == 3, "the trends block holds its weeks");
	check(run, header != NULL && header->commits_analysed == 8 && header->truncated == 1,
	      "and the counts of the model");
	rt_block_free(block);
}

static void should_say_when_git_does_not_start(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	text_out log = text_start(arena);
	static const char* const numstat[] = {"1\t0\tsrc/a.cpp"};
	commit(&log, "c1", test_monday(), numstat, 1);
	const dd_block* history = test_history(run, text_of(&log));
	rt_trends_model m;
	(void)rt_trends_measure_git(history, repo_of(history), cstr(""), NULL, arena, &m);
	rt_block_free(history);
	rt_test_expect_equal_string(run, cstr("git did not start"), m.error,
	                            cstr("a git that cannot start is the reason given"));

	const dd_block* empty = test_history(run, cstr(""));
	rt_trends_model nothing;
	(void)rt_trends_measure_git(empty, repo_of(empty), cstr(""), NULL, arena, &nothing);
	rt_block_free(empty);
	check(run, nothing.error.len == 0, "an empty history needs no git");
}

static void should_parse_cat_file_batch_headers_case(dd_test* t)
{
	rt_test_case(t, should_parse_cat_file_batch_headers);
}

static void should_read_objects_with_git_read_only_case(dd_test* t)
{
	rt_test_case(t, should_read_objects_with_git_read_only);
}

static void should_measure_complexity_duplication_and_assertions_by_week_case(dd_test* t)
{
	rt_test_case(t, should_measure_complexity_duplication_and_assertions_by_week);
}

static void should_count_a_function_by_how_it_ends_its_week_case(dd_test* t)
{
	rt_test_case(t, should_count_a_function_by_how_it_ends_its_week);
}

static void should_count_assertions_in_test_files_of_each_language_case(dd_test* t)
{
	rt_test_case(t, should_count_assertions_in_test_files_of_each_language);
}

static void should_count_early_churn_within_21_days_case(dd_test* t)
{
	rt_test_case(t, should_count_early_churn_within_21_days);
}

static void should_bound_the_history_it_reads_case(dd_test* t)
{
	rt_test_case(t, should_bound_the_history_it_reads);
}

static void should_stop_trends_when_cancelled_case(dd_test* t)
{
	rt_test_case(t, should_stop_trends_when_cancelled);
}

static void should_merge_repositories_week_by_week_case(dd_test* t)
{
	rt_test_case(t, should_merge_repositories_week_by_week);
}

static void should_say_when_git_does_not_start_case(dd_test* t)
{
	rt_test_case(t, should_say_when_git_does_not_start);
}

static const dd_test_case cases[] = {
	{"should_parse_cat_file_batch_headers", should_parse_cat_file_batch_headers_case},
	{"should_read_objects_with_git_read_only", should_read_objects_with_git_read_only_case},
	{"should_measure_complexity_duplication_and_assertions_by_week",
	 should_measure_complexity_duplication_and_assertions_by_week_case},
	{"should_count_a_function_by_how_it_ends_its_week", should_count_a_function_by_how_it_ends_its_week_case},
	{"should_count_assertions_in_test_files_of_each_language",
	 should_count_assertions_in_test_files_of_each_language_case},
	{"should_count_early_churn_within_21_days", should_count_early_churn_within_21_days_case},
	{"should_bound_the_history_it_reads", should_bound_the_history_it_reads_case},
	{"should_stop_trends_when_cancelled", should_stop_trends_when_cancelled_case},
	{"should_merge_repositories_week_by_week", should_merge_repositories_week_by_week_case},
	{"should_say_when_git_does_not_start", should_say_when_git_does_not_start_case},
};

const dd_test_suite rt_trends_suite = {"trends", cases, sizeof cases / sizeof cases[0]};
