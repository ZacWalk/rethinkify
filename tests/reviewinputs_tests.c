// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The review inputs' cases that start no process: a snapshot packed here is collected with git replaced by a fake seam, so each
// repository's paths come out sorted, once each with the first letter given, and capped at the review's candidate limit.

#include "rt_reviewinputs.h"

#include "rt_test_support.h"

#include "rt_app.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_seams.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/transfer.h"

#include <stdio.h>
#include <string.h>

#define CHECKPOINT_HEAD "0123456789abcdef0123456789abcdef01234567"

typedef struct committed_paths
{
	const dd_string* paths;
	size_t count;
	size_t runs;
} committed_paths;

// The paths the fake git says the commits since the checkpoint changed
static committed_paths fake_committed;

static bool answer_committed(const rt_proc_request* request, int32_t* exit_code)
{
	bool names = false;
	for (size_t i = 0; i < request->args.len; ++i)
		names = names || dd_string_eq(request->args.p[i], dd_string_cstr("--name-only"));
	if (!names) return false;
	++fake_committed.runs;
	for (size_t i = 0; i < fake_committed.count; ++i) request->on_line(request->ctx, fake_committed.paths[i]);
	*exit_code = 0;
	return true;
}

// No path has a text at the rev: git exits with 128, as it does for a path it does not know
static dd_status no_text_run(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code, dd_error* error)
{
	(void)ctx;
	(void)scratch;
	(void)error;
	if (!answer_committed(request, exit_code)) *exit_code = 128;
	return DD_OK;
}

static rt_seams no_git_seams(void)
{
	rt_seams seams = *rt_seams_production();
	seams.run_process = no_text_run;
	return seams;
}

// Packs one repository with its status paths into input; with committed paths, HEAD is past the checkpoint
static dd_status pack_one(const dd_string root, const dd_string* files, const uint32_t* codes, const size_t file_count,
                          const dd_string* committed, const size_t committed_count, rt_input* input)
{
	rt_review_snapshot_repo repo;
	memset(&repo, 0, sizeof repo);
	repo.name = dd_string_cstr("repo");
	repo.path = root;
	repo.moved = committed_count != 0;
	repo.rev = dd_string_cstr(repo.moved ? CHECKPOINT_HEAD : "HEAD");
	repo.files = files;
	repo.codes = codes;
	repo.file_count = file_count;
	fake_committed = (committed_paths){committed, committed_count, 0};
	rt_review_snapshot_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.root = root;
	draft.git = dd_string_cstr("git");
	draft.repos = &repo;
	draft.repo_count = 1;
	return rt_reviewinputs_pack(&draft, input);
}

static void should_sort_each_repositorys_paths_and_keep_the_first_letter(rt_test_run* run)
{
	const rt_seams seams = no_git_seams();
	rt_seams_set(&seams);
	const dd_string root = dd_string_cstr("C:\\work\\repo");
	const dd_string files[] = {dd_string_cstr("b.c"), dd_string_cstr("a.c")};
	const uint32_t codes[] = {'M', 'A'};
	const dd_string committed[] = {dd_string_cstr("b.c"), dd_string_cstr("c.c")};
	rt_input input;
	memset(&input, 0, sizeof input);
	rt_test_expect_true(run, pack_one(root, files, codes, 2, committed, 2, &input) == DD_OK, dd_string_cstr("the snapshot packs"));
	rt_review_inputs out;
	memset(&out, 0, sizeof out);
	rt_test_expect_true(run, rt_reviewinputs_collect(input.block, NULL, rt_test_arena(run), &out) == DD_OK,
	                    dd_string_cstr("the collect runs"));
	rt_test_expect_equal_size(run, 3, out.count, dd_string_cstr("each path is a candidate once"));
	if (out.count == 3)
	{
		rt_test_expect_equal_string(run, dd_string_cstr("a.c"), out.candidates[0].rel_path, dd_string_cstr("the paths are sorted"));
		rt_test_expect_true(run, out.candidates[0].code == 'A', dd_string_cstr("an added file keeps its letter"));
		rt_test_expect_equal_string(run, dd_string_cstr("b.c"), out.candidates[1].rel_path, dd_string_cstr("a repeated path is kept once"));
		rt_test_expect_true(run, out.candidates[1].code == 'M', dd_string_cstr("the status letter wins over a commit's"));
		rt_test_expect_equal_string(run, dd_string_cstr("c.c"), out.candidates[2].rel_path, dd_string_cstr("a committed path is a candidate"));
		rt_test_expect_true(run, out.candidates[2].code == ' ', dd_string_cstr("a committed path has no letter"));
	}
	rt_input_release(&input);
	rt_seams_set(rt_seams_production());
}

static void should_cap_the_candidates_at_the_review_limit(rt_test_run* run)
{
	const rt_seams seams = no_git_seams();
	rt_seams_set(&seams);
	enum
	{
		PATHS = RT_REVIEW_CANDIDATES_MAX + 25,
	};
	static char names[PATHS][16];
	static dd_string committed[PATHS];
	for (size_t i = 0; i < PATHS; ++i)
	{
		const int32_t n = snprintf(names[i], sizeof names[i], "f%03zu.c", i);
		committed[i] = ld_string_make((const uint8_t*)names[i], (size_t)n);
	}
	const dd_string root = dd_string_cstr("C:\\work\\repo");
	rt_input input;
	memset(&input, 0, sizeof input);
	rt_test_expect_true(run, pack_one(root, NULL, NULL, 0, committed, PATHS, &input) == DD_OK, dd_string_cstr("the snapshot packs"));
	rt_review_inputs out;
	memset(&out, 0, sizeof out);
	rt_test_expect_true(run, rt_reviewinputs_collect(input.block, NULL, rt_test_arena(run), &out) == DD_OK,
	                    dd_string_cstr("the collect runs"));
	rt_test_expect_equal_size(run, RT_REVIEW_CANDIDATES_MAX, out.count, dd_string_cstr("the list stops at the review limit"));
	if (out.count == RT_REVIEW_CANDIDATES_MAX)
		rt_test_expect_equal_string(run, dd_string_cstr("f000.c"), out.candidates[0].rel_path,
		                            dd_string_cstr("the first path in order is the first candidate"));
	rt_input_release(&input);
	rt_seams_set(rt_seams_production());
}

// The fixture's git: HEAD has a text for src/a.c, and no other path
static dd_status fixture_git_run(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code, dd_error* error)
{
	(void)ctx;
	(void)scratch;
	(void)error;
	if (answer_committed(request, exit_code)) return DD_OK;
	const dd_string last = request->args.p[request->args.len - 1];
	if (dd_string_eq(last, dd_string_cstr("HEAD:src/a.c")))
	{
		request->on_line(request->ctx, dd_string_cstr("one"));
		request->on_line(request->ctx, dd_string_cstr("two"));
		*exit_code = 0;
	}
	else
	{
		*exit_code = 128;
	}
	return DD_OK;
}

static rt_seams fixture_seams(void)
{
	rt_seams seams = *rt_seams_production();
	seams.run_process = fixture_git_run;
	return seams;
}

static bool child(dd_arena* arena, const dd_string folder, const char* name, dd_string* out)
{
	return rt_path_join(arena, folder, dd_string_cstr(name), out) == DD_OK;
}

static bool make_folder(const dd_string folder)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	return sys_dir_create_chain(folder, &error) == DD_OK;
}

static bool write_text(rt_test_run* run, const dd_string path, const char* text)
{
	return rt_test_write_file(run, path, ld_view_u8_make((const uint8_t*)text, strlen(text)));
}

// Fixture: src/a.c is changed and has a text at HEAD, src/b.c is added, and newmod/ is untracked with a subfolder sub/ and an
// artifact folder obj/ that is left out. The known candidate list is sorted by path.
static void should_collect_a_fixture_repository_as_its_candidate_list(rt_test_run* run)
{
	const rt_seams seams = fixture_seams();
	rt_seams_set(&seams);
	dd_arena* arena = rt_test_arena(run);
	dd_string root = ld_string_make(NULL, 0);
	dd_string src = ld_string_make(NULL, 0);
	dd_string newmod = ld_string_make(NULL, 0);
	dd_string sub = ld_string_make(NULL, 0);
	dd_string obj = ld_string_make(NULL, 0);
	dd_string a_c = ld_string_make(NULL, 0);
	dd_string b_c = ld_string_make(NULL, 0);
	dd_string x_h = ld_string_make(NULL, 0);
	dd_string y_c = ld_string_make(NULL, 0);
	dd_string z_c = ld_string_make(NULL, 0);
	dd_string junk = ld_string_make(NULL, 0);
	bool ok = rt_test_file(run, dd_string_cstr("fixture"), &root);
	ok = ok && child(arena, root, "src", &src) && child(arena, root, "newmod", &newmod) && child(arena, newmod, "sub", &sub) &&
	     child(arena, newmod, "obj", &obj) && child(arena, src, "a.c", &a_c) && child(arena, src, "b.c", &b_c) &&
	     child(arena, newmod, "x.h", &x_h) && child(arena, newmod, "y.c", &y_c) && child(arena, sub, "z.c", &z_c) &&
	     child(arena, obj, "junk.o", &junk);
	ok = ok && make_folder(src) && make_folder(sub) && make_folder(obj);
	ok = ok && write_text(run, a_c, "one\ntwo\nthree\n") && write_text(run, b_c, "new file\n") &&
	     write_text(run, x_h, "#pragma once\n") && write_text(run, y_c, "int y;\n") && write_text(run, z_c, "int z;\n") &&
	     write_text(run, junk, "junk\n");
	rt_test_expect_true(run, ok, dd_string_cstr("the fixture is written"));

	const dd_string files[] = {dd_string_cstr("src/a.c"), dd_string_cstr("src/b.c"), dd_string_cstr("newmod/")};
	const uint32_t codes[] = {'M', 'A', 'U'};
	rt_input input;
	memset(&input, 0, sizeof input);
	rt_test_expect_true(run, pack_one(root, files, codes, 3, NULL, 0, &input) == DD_OK, dd_string_cstr("the snapshot packs"));
	rt_review_inputs out;
	memset(&out, 0, sizeof out);
	rt_test_expect_true(run, rt_reviewinputs_collect(input.block, NULL, arena, &out) == DD_OK, dd_string_cstr("the collect runs"));
	rt_test_expect_equal_size(run, 0, fake_committed.runs, dd_string_cstr("no commit is read while HEAD has not moved"));
	rt_test_expect_equal_size(run, 5, out.count, dd_string_cstr("the fixture gives five candidates"));
	if (out.count == 5)
	{
		const rt_review_candidate* c = out.candidates;
		rt_test_expect_equal_string(run, dd_string_cstr("newmod/sub/z.c"), c[0].rel_path, dd_string_cstr("the untracked subfolder is listed first"));
		rt_test_expect_true(run, c[0].code == 'U' && !c[0].has_baseline && c[0].has_current, dd_string_cstr("an untracked file has no baseline"));
		rt_test_expect_equal_string(run, dd_string_cstr("newmod/x.h"), c[1].rel_path, dd_string_cstr("an untracked file is listed"));
		rt_test_expect_equal_string(run, dd_string_cstr("newmod/y.c"), c[2].rel_path, dd_string_cstr("an untracked file is listed"));
		rt_test_expect_equal_string(run, dd_string_cstr("src/a.c"), c[3].rel_path, dd_string_cstr("a changed file is listed"));
		rt_test_expect_true(run, c[3].code == 'M' && c[3].has_baseline, dd_string_cstr("a changed file has its HEAD text"));
		rt_test_expect_equal_string(run, dd_string_cstr("one\ntwo\n"), c[3].baseline, dd_string_cstr("the baseline is HEAD's text"));
		rt_test_expect_equal_string(run, dd_string_cstr("one\ntwo\nthree\n"), c[3].current, dd_string_cstr("the current text is the file on disk"));
		rt_test_expect_equal_string(run, dd_string_cstr("src/b.c"), c[4].rel_path, dd_string_cstr("an added file is listed"));
		rt_test_expect_true(run, c[4].code == 'A' && !c[4].has_baseline, dd_string_cstr("an added file has no baseline"));
		rt_test_expect_equal_string(run, dd_string_cstr("new file\n"), c[4].current, dd_string_cstr("the added file's text is read"));
	}
	rt_input_release(&input);
	rt_seams_set(rt_seams_production());
}

static void should_sort_each_repositorys_paths_and_keep_the_first_letter_case(dd_test* t)
{
	rt_test_case(t, should_sort_each_repositorys_paths_and_keep_the_first_letter);
}

static void should_cap_the_candidates_at_the_review_limit_case(dd_test* t)
{
	rt_test_case(t, should_cap_the_candidates_at_the_review_limit);
}

static void should_collect_a_fixture_repository_as_its_candidate_list_case(dd_test* t)
{
	rt_test_case(t, should_collect_a_fixture_repository_as_its_candidate_list);
}

static const dd_test_case cases[] = {
	{"should_sort_each_repositorys_paths_and_keep_the_first_letter", should_sort_each_repositorys_paths_and_keep_the_first_letter_case},
	{"should_cap_the_candidates_at_the_review_limit", should_cap_the_candidates_at_the_review_limit_case},
	{"should_collect_a_fixture_repository_as_its_candidate_list", should_collect_a_fixture_repository_as_its_candidate_list_case},
};

const dd_test_suite rt_reviewinputs_suite = {"reviewinputs", cases, sizeof cases / sizeof cases[0]};
