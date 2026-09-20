// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The /audit cases (tests.cpp's should_review_each_commit_against_its_parent): each commit of a synthetic history read against
// its first parent through a fake object reader, the report and the JSON lines of it, and the audit's git runs taken by
// a stand-in through the seams. No case starts git.

#include "rt_audit.h"

#include "rt_test_support.h"

#include "rt_alloc.h"
#include "rt_app.h"
#include "rt_code.h"
#include "rt_git.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_seams.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/sys/transfer.h"

#include <stdio.h>
#include <string.h>

static dd_string cstr(const char* s)
{
	return dd_string_cstr(s);
}

static void check(rt_test_run* run, const bool value, const char* message)
{
	rt_test_expect_true(run, value, cstr(message));
}

static bool contains(const dd_string text, const char* part)
{
	const size_t n = strlen(part);
	if (n == 0)
	{
		return true;
	}
	for (size_t i = 0; i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, part, n) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool starts_with(const dd_string text, const dd_string prefix)
{
	return prefix.len <= text.len && memcmp(text.p, prefix.p, prefix.len) == 0;
}

static const char NEWER[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char OLDER[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char FIRST[] = "int parse(const char* s)\n{\n\treturn std::stoi(s);\n}\n";
static const char SECOND[] = "int parse(const char* s)\n{\n\ttry\n\t{\n\t\treturn std::stoi(s);\n\t}\n"
                             "\tcatch (...)\n\t{\n\t}\n\treturn 0;\n}\n";

// The newer commit's file is SECOND, its parent's FIRST; the older commit's file is FIRST, and it has no parent's
static bool fake_read(void* ctx, const dd_string rev, const dd_string path, const uint64_t max_bytes, dd_arena* arena,
                      dd_string* text, bool* too_large)
{
	(void)ctx;
	(void)max_bytes;
	*too_large = false;
	*text = (dd_string){NULL, 0};
	if (!dd_string_eq(path, cstr("src/parse.cpp")))
	{
		return false;
	}
	const bool parent = rev.len > 0 && rev.p[rev.len - 1] == '^';
	const dd_string newer = dd_string_make((const uint8_t*)NEWER, 12);
	const dd_string older = dd_string_make((const uint8_t*)OLDER, 12);
	const char* found = NULL;
	if (starts_with(rev, newer))
	{
		found = parent ? FIRST : SECOND;
	}
	else if (starts_with(rev, older) && !parent)
	{
		found = FIRST;
	}
	if (found == NULL)
	{
		return false;
	}
	*text = dd_arena_string(arena, cstr(found));
	return text->p != NULL;
}

static const dd_block* audit_history(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_string path = rt_host_is_windows() ? cstr("C:\\repo") : cstr("/repo");
	rt_git_parser* parser = NULL;
	if (rt_git_parser_init(&parser, arena, cstr("repo"), path) != DD_OK)
	{
		check(run, false, "a parser starts");
		return NULL;
	}
	char newer[96];
	char older[96];
	(void)snprintf(newer, sizeof newer, "@%s\t1765000000\tagent\tHandle bad numbers", NEWER);
	(void)snprintf(older, sizeof older, "@%s\t1764900000\tagent\tAdd the parser", OLDER);
	const dd_string lines[] = {cstr(newer), cstr("7\t1\tsrc/parse.cpp"), cstr(""), cstr(older), cstr("4\t0\tsrc/parse.cpp")};
	for (size_t i = 0; i < sizeof lines / sizeof lines[0]; ++i)
	{
		(void)rt_git_parse_line(parser, lines[i]);
	}
	const dd_block* histories = NULL;
	rt_git_parser* parsers[1] = {parser};
	if (rt_git_parser_finish(parser, 0, rt_code_unix_to_day(1765000000) + 1) != DD_OK || rt_git_pack(parsers, 1, &histories) != DD_OK)
	{
		check(run, false, "the history packs");
		return NULL;
	}
	return histories;
}

static bool has_kind(const rev_entry* e, const rt_signal_kind kind)
{
	for (size_t i = 0; i < e->signal_count; ++i)
	{
		if (e->signals[i].kind == kind)
		{
			return true;
		}
	}
	return false;
}

// /audit: each commit read against its first parent, as the review would have read it before the next was made
static void review_each_commit_against_its_parent(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_block* histories = audit_history(run);
	if (histories == NULL)
	{
		return;
	}
	const rt_git_repo_info* repo = rt_git_repo_at(histories, 0);

	rt_audit_reviews reviews = {NULL, 0, 0};
	check(run, rt_audit_review_commits(histories, repo, fake_read, NULL, NULL, NULL, arena, &reviews) == DD_OK,
	      "the review runs");
	rt_test_expect_equal_size(run, 2, reviews.len, cstr("each commit reviewed"));
	if (reviews.len == 2)
	{
		const rt_commit_review* latest = &reviews.p[0];
		rt_test_expect_equal_string(run, cstr("Handle bad numbers"), latest->subject, cstr("newest first"));
		check(run, latest->result.count == 1 && has_kind(&latest->result.entries[0], RT_SIG_ERROR_SWALLOWED),
		      "the swallowed error the commit brought in");
		check(run, reviews.p[1].result.count == 1 && reviews.p[1].result.entries[0].is_new,
		      "and the file the first commit added, against no parent");

		dd_string report = {NULL, 0};
		check(run, rt_audit_markdown(reviews.p, reviews.len, cstr("C:\\repo"), 1, 0.5, arena, &report) == DD_OK,
		      "the report is written");
		check(run, contains(report, "| `error_swallowed` | 1 |") && contains(report, "Handle bad numbers"),
		      "the report counts it and names the commit");
		dd_string lines = {NULL, 0};
		check(run, rt_audit_json_lines(reviews.p, reviews.len, arena, &lines) == DD_OK, "the JSON lines are written");
		check(run, contains(lines, "\"kind\":\"error_swallowed\"") && contains(lines, "\"path\":\"src/parse.cpp\""),
		      "and a line of JSON a finding");
	}

	const dd_string roots[] = {cstr(OLDER)};
	rt_audit_context ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.roots = dd_view_string_make(roots, 1);
	rt_audit_reviews passed = {NULL, 0, 0};
	check(run, rt_audit_review_commits(histories, repo, fake_read, NULL, NULL, &ctx, arena, &passed) == DD_OK,
	      "the review runs with roots");
	rt_test_expect_equal_size(run, 1, passed.len, cstr("a root commit has no parent to read against, and is passed over"));
	rt_block_free(histories);
}

static void review_each_commit_against_its_parent_case(dd_test* t)
{
	rt_test_case(t, review_each_commit_against_its_parent);
}

// A stand-in for git that answers each run as git does in a folder that is no repository, after noting what was asked.
typedef struct audit_git
{
	dd_arena* arena;
	size_t calls;
	dd_string args; // the last run's arguments, joined with spaces
} audit_git;

static dd_status audit_git_run(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code,
                               dd_error* error)
{
	(void)scratch;
	(void)error;
	audit_git* fake = ctx;
	fake->calls += 1;
	size_t total = 1;
	for (size_t i = 0; i < request->args.len; ++i)
	{
		total += request->args.p[i].len + 1;
	}
	uint8_t* text = dd_arena_alloc_uninit(fake->arena, total, 1);
	size_t len = 0;
	for (size_t i = 0; text != NULL && i < request->args.len; ++i)
	{
		if (i != 0)
		{
			text[len++] = ' ';
		}
		if (request->args.p[i].len != 0)
		{
			memcpy(text + len, request->args.p[i].p, request->args.p[i].len);
		}
		len += request->args.p[i].len;
	}
	fake->args = text != NULL ? dd_string_make(text, len) : (dd_string){NULL, 0};
	*exit_code = 128;
	return DD_OK;
}

// /audit asks git through the run_process seam, as the window's runs do, so a test sees each run and no real git starts
static void run_git_through_the_seams(rt_test_run* run)
{
	dd_arena* arena = rt_test_arena(run);
	dd_string head = {NULL, 0};
	dd_string missing = {NULL, 0};
	static const char ref[] = "ref: refs/heads/main\n";
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!rt_test_file(run, cstr("audit-seams/repo/.git/HEAD"), &head) ||
	    !rt_test_expect_true(run, sys_dir_create_chain(rt_path_parent(head), &error) == DD_OK,
	                         cstr("the repository's folders are made")) ||
	    !rt_test_write_file(run, head, dd_view_u8_make((const uint8_t*)ref, sizeof ref - 1)) ||
	    !rt_test_file(run, cstr("audit-seams/no-git.exe"), &missing))
	{
		return;
	}
	const dd_string root = rt_path_parent(rt_path_parent(head));
	// The audit takes git's path from the history's state; a path in the case's arena leaves the state's text alone
	rt_git_state* history = &rt_state()->history;
	const bool located = history->located;
	const dd_string git = history->git;
	const rt_seams original = *rt_seams_get();
	rt_seams seams = original;
	audit_git fake = {arena, 0, {NULL, 0}};
	seams.ctx = &fake;
	seams.run_process = audit_git_run;

	dd_status status = rt_workspace_scan(root);
	check(run, status == DD_OK && rt_state()->workspace.repo_count == 1, "the folder is one repository");
	dd_string report = {NULL, 0};
	if (status == DD_OK)
	{
		history->located = true;
		history->git = missing;
		rt_seams_set(&seams);
		const rt_audit_options options = {5, {NULL, 0}};
		status = rt_audit_run_with(&options, false, arena, &report);
		rt_seams_set(&original);
		history->git = git;
		history->located = located;
	}
	rt_workspace_reset();

	check(run, status == DD_OK, "the audit runs, and a repository git cannot read is passed over");
	rt_test_expect_equal_size(run, 1, fake.calls, cstr("the history's log is asked of the seam, and nothing after it"));
	check(run,
	      starts_with(fake.args, cstr("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false")) &&
	          contains(fake.args, " log "),
	      "the log run, with the read-only prefix");
}

static void run_git_through_the_seams_case(dd_test* t)
{
	rt_test_case(t, run_git_through_the_seams);
}

static const dd_test_case cases[] = {
	{"should_review_each_commit_against_its_parent", review_each_commit_against_its_parent_case},
	{"should_run_git_through_the_seams", run_git_through_the_seams_case},
};

const dd_test_suite rt_audit_suite = {"audit", cases, sizeof cases / sizeof cases[0]};
