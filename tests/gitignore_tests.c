// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The gitignore cases of tests.cpp: the rules, a nested file's scope, '**', and the files read above a folder in git's order.

#include "rt_gitignore.h"

#include "rt_test_support.h"

#include "rt_path.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"

#include <string.h>

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

static void should_apply_gitignore_rules(rt_test_run* run)
{
	rt_ignore_rules rules = {0};
	rt_ignore_add_text(&rules, text("# comment\n\nbin/\n*.obj\n/root-only.txt\ndocs/*.tmp\n!keep.obj\n"), ld_string_make(NULL, 0));

	rt_test_expect_true(run, rt_ignore_matches(&rules, text("bin"), true), text("directory rule ignores the folder"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("bin"), false),
	                    text("directory rule spares a file"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("src/deep/bin"), true),
	                    text("directory rule applies at any depth"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("a.obj"), false), text("extension rule"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("src/a.obj"), false), text("extension rule at depth"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("keep.obj"), false), text("negation re-includes"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("root-only.txt"), false),
	                    text("anchored rule at the root"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("src/root-only.txt"), false),
	                    text("anchored rule not at depth"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("docs/notes.tmp"), false), text("path rule matches"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("docs/sub/notes.tmp"), false),
	                    text("'*' does not cross a slash"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("src/main.cpp"), false),
	                    text("unmatched file is kept"));
	rt_ignore_free(&rules);
}

static void should_apply_nested_gitignore_relative_to_its_folder(rt_test_run* run)
{
	rt_ignore_rules rules = {0};
	rt_ignore_add_text(&rules, text("/local.txt\n"), text("src"));

	rt_test_expect_true(run, rt_ignore_matches(&rules, text("src/local.txt"), false),
	                    text("anchored to its own folder"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("local.txt"), false),
	                    text("does not apply above its folder"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("other/local.txt"), false),
	                    text("does not apply to a sibling"));
	rt_ignore_free(&rules);
}

static void should_match_gitignore_double_star(rt_test_run* run)
{
	rt_ignore_rules rules = {0};
	rt_ignore_add_text(&rules, text("**/build\nlogs/**\n"), ld_string_make(NULL, 0));

	rt_test_expect_true(run, rt_ignore_matches(&rules, text("build"), true), text("'**/' matches at the root"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("a/b/build"), true), text("'**/' matches at depth"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("logs/a/b.txt"), false),
	                    text("trailing '**' matches everything below"));
	rt_test_expect_true(run, rt_ignore_glob(text("a*c"), text("abbbc")), text("'*' takes a run"));
	rt_test_expect_true(run, !rt_ignore_glob(text("a?c"), text("a/c")), text("'?' takes no slash"));
	rt_test_expect_true(run, rt_ignore_glob(text("*.TXT"), text("notes.txt")), text("ASCII case folds"));
	rt_test_expect_true(run, !rt_ignore_glob(text("a*b*c"), text("abxbyd")), text("every star must be followed by a match"));
	rt_ignore_free(&rules);
}

// Bracket expressions: a set, a range, a negated set (either '!' or '^'), a ']' first as a byte of the set, POSIX classes; a
// bracket never takes a '/'. A '[' with no ']' is an ordinary byte.
static void should_match_gitignore_bracket_expressions(rt_test_run* run)
{
	rt_test_expect_true(run, rt_ignore_glob(text("[abc].txt"), text("b.txt")), text("a set takes each of its bytes"));
	rt_test_expect_true(run, !rt_ignore_glob(text("[abc].txt"), text("d.txt")), text("and no other"));
	rt_test_expect_true(run, rt_ignore_glob(text("file[0-9].log"), text("file7.log")), text("a range takes its bytes"));
	rt_test_expect_true(run, !rt_ignore_glob(text("file[0-9].log"), text("filex.log")), text("and no byte beyond it"));
	rt_test_expect_true(run, rt_ignore_glob(text("[A-C]x"), text("bx")), text("a range folds case as the rest does"));
	rt_test_expect_true(run, rt_ignore_glob(text("[!abc].txt"), text("d.txt")), text("'!' negates a set"));
	rt_test_expect_true(run, !rt_ignore_glob(text("[!abc].txt"), text("a.txt")),
	                    text("and a negated set takes no member"));
	rt_test_expect_true(run, rt_ignore_glob(text("[^abc].txt"), text("z.txt")), text("'^' negates a set too"));
	rt_test_expect_true(run, rt_ignore_glob(text("[]]x"), text("]x")), text("a ']' first is a byte of the set"));
	rt_test_expect_true(run, rt_ignore_glob(text("[[:digit:]]"), text("5")), text("a POSIX class takes its bytes"));
	rt_test_expect_true(run, !rt_ignore_glob(text("[[:digit:]]"), text("a")), text("and no others"));
	rt_test_expect_true(run, rt_ignore_glob(text("a["), text("a[")), text("a '[' with no ']' is a byte"));
	rt_test_expect_true(run, !rt_ignore_glob(text("a[/]b"), text("a/b")), text("a bracket never takes a '/'"));
	rt_test_expect_true(run, rt_ignore_glob(text("\\*.txt"), text("*.txt")), text("a backslash makes '*' a byte"));
	rt_test_expect_true(run, !rt_ignore_glob(text("\\*.txt"), text("a.txt")), text("so it takes no run"));
	rt_test_expect_true(run, rt_ignore_glob(text("\\[x]"), text("[x]")), text("an escaped '[' is a byte"));
}

// Lines keep what git keeps: a backslash escapes a '#' or '!' that would begin a line, a leading space is part of the pattern, and
// the spaces at the end go unless a backslash escapes them.
static void should_keep_the_escapes_and_leading_spaces_of_a_gitignore_line(rt_test_run* run)
{
	rt_ignore_rules rules = {0};
	rt_test_expect_true(run,
	                    rt_ignore_add_text(&rules, text("\\#hash\n\\!bang\n  spaced\nname\\ \ntrail   \n"),
	                                       ld_string_make(NULL, 0)) == DD_OK,
	                    text("the lines are read"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("#hash"), false),
	                    text("an escaped '#' is a name, not a comment"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("!bang"), false),
	                    text("an escaped '!' is a name, not a negation"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("  spaced"), false),
	                    text("a leading space is part of the name"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("spaced"), false),
	                    text("so the name without it is not ignored"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("name "), false),
	                    text("an escaped space at the end is kept"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("name"), false),
	                    text("so the name without it is not ignored"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("trail"), false),
	                    text("unescaped trailing spaces are dropped"));
	rt_ignore_free(&rules);
}

// The .gitignore files above a folder, read from the root down in the order git reads them: a folder's rule can re-include
// what the root's dropped, and a root rule applies below the folder it is in.
static void should_read_the_gitignore_files_above_a_folder_in_order(rt_test_run* run)
{
	dd_string root_gitignore;
	if (!rt_test_file(run, text(".gitignore"), &root_gitignore)) return;
	dd_string root;
	dd_status status = DD_OK;
	root = rt_path_parent(root_gitignore);

	dd_string src;
	status = rt_path_join(rt_test_arena(run), root, text("src"), &src);
	rt_test_expect_true(run, status == DD_OK, text("the folder path is made"));
	dd_error se;
	(void)sys_dir_create(src, &se);

	dd_string src_gitignore;
	status = rt_path_join(rt_test_arena(run), src, text(".gitignore"), &src_gitignore);
	rt_test_expect_true(run, status == DD_OK, text("the nested file's path is made"));
	if (!rt_test_write_file(run, root_gitignore, ld_view_u8_make((const uint8_t*)"*.log\n/build/\n", 14))) return;
	if (!rt_test_write_file(run, src_gitignore, ld_view_u8_make((const uint8_t*)"!keep.log\n", 10))) return;

	rt_ignore_rules rules = {0};
	status = rt_ignore_load_for(root, text("src"), &rules);
	rt_test_expect_true(run, status == DD_OK, text("the rules load"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("src/a.log"), false),
	                    text("the root's rule applies below"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("src/keep.log"), false),
	                    text("the folder's own negation re-includes"));
	rt_test_expect_true(run, !rt_ignore_matches(&rules, text("src/build"), true),
	                    text("an anchored root rule is not at depth"));
	rt_test_expect_true(run, rt_ignore_matches(&rules, text("build"), true), text("but it holds at the root"));
	rt_ignore_free(&rules);

	rt_ignore_rules none = {0};
	rt_test_expect_true(run, rt_ignore_load_for(root, text("missing/deep"), &none) == DD_OK,
	                    text("a folder with no .gitignore has rules from above"));
	rt_test_expect_true(run, rt_ignore_matches(&none, text("x.log"), false), text("the root's still apply"));
	rt_ignore_free(&none);
}

static void should_apply_gitignore_rules_case(dd_test* t)
{
	rt_test_case(t, should_apply_gitignore_rules);
}

static void should_apply_nested_gitignore_relative_to_its_folder_case(dd_test* t)
{
	rt_test_case(t, should_apply_nested_gitignore_relative_to_its_folder);
}

static void should_match_gitignore_double_star_case(dd_test* t)
{
	rt_test_case(t, should_match_gitignore_double_star);
}

static void should_match_gitignore_bracket_expressions_case(dd_test* t)
{
	rt_test_case(t, should_match_gitignore_bracket_expressions);
}

static void should_keep_the_escapes_and_leading_spaces_of_a_gitignore_line_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_escapes_and_leading_spaces_of_a_gitignore_line);
}

static void should_read_the_gitignore_files_above_a_folder_in_order_case(dd_test* t)
{
	rt_test_case(t, should_read_the_gitignore_files_above_a_folder_in_order);
}

static const dd_test_case cases[] = {
	{"should_apply_gitignore_rules", should_apply_gitignore_rules_case},
	{"should_apply_nested_gitignore_relative_to_its_folder", should_apply_nested_gitignore_relative_to_its_folder_case},
	{"should_match_gitignore_double_star", should_match_gitignore_double_star_case},
	{"should_match_gitignore_bracket_expressions", should_match_gitignore_bracket_expressions_case},
	{"should_keep_the_escapes_and_leading_spaces_of_a_gitignore_line",
     should_keep_the_escapes_and_leading_spaces_of_a_gitignore_line_case},
	{"should_read_the_gitignore_files_above_a_folder_in_order",
     should_read_the_gitignore_files_above_a_folder_in_order_case},
};

const dd_test_suite rt_gitignore_suite = {"gitignore", cases, sizeof cases / sizeof cases[0]};
