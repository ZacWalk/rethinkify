// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Changes cases of tests.cpp that a run's result decides: the changes beside HEAD (git is a fake seam that writes its
// output lines), a file HEAD lacks, git that cannot start, the checkpoint's text, the rows of a fixed pair of texts, and a
// compare with the file on disk. The window's parts (the message bar, the document pane) are the view's cases.

#include "rt_changes.h"

#include "rt_test_support.h"

#include "rt_app.h"
#include "rt_diff.h"
#include "rt_diffview.h"
#include "rt_git.h"
#include "rt_path.h"
#include "rt_seams.h"
#include "rt_workspace.h"

#include "libdesktop/sys/sync.h"

#include <string.h>

// A fake of the seam run_process: it answers git show with canned lines, and records what it was asked.
typedef struct fake_git
{
	const char* output; // the lines git writes, each ended by a line feed
	int32_t exit_code;
	dd_status status; // what the run returns; anything but DD_OK means the program did not start
	int32_t calls;
	bool asked_for_head;
} fake_git;

static dd_status fake_run_process(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code,
                                  dd_error* error)
{
	(void)scratch;
	(void)error;
	fake_git* fake = ctx;
	fake->calls += 1;
	if (request->args.len != 0 && request->args.p[request->args.len - 1].len > 5)
	{
		const dd_string last = request->args.p[request->args.len - 1];
		for (size_t i = 0; i + 5 <= last.len; ++i)
			if (memcmp(last.p + i, "HEAD:", 5) == 0) fake->asked_for_head = true;
	}
	if (fake->status != DD_OK) return fake->status;
	const char* p = fake->output;
	while (p != NULL && *p != 0)
	{
		const char* end = strchr(p, '\n');
		const size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
		if (request->on_line != NULL) request->on_line(request->ctx, ld_string_make((const uint8_t*)p, len));
		p = end != NULL ? end + 1 : NULL;
	}
	*exit_code = fake->exit_code;
	return DD_OK;
}

// Installs a fake git for one case, and restores the production seams when the case ends.
typedef struct seam_guard
{
	rt_seams saved;
} seam_guard;

static void install_fake(seam_guard* guard, fake_git* fake)
{
	guard->saved = *rt_seams_get();
	rt_seams replacement = guard->saved;
	replacement.ctx = fake;
	replacement.run_process = fake_run_process;
	rt_seams_set(&replacement);
}

static void restore_seams(seam_guard* guard)
{
	rt_seams_set(&guard->saved);
}

// Packs a request, runs it and returns its result: the model's header, or null where the run failed.
static const rt_changes_model* run_request(rt_test_run* run, const rt_changes_input* in, dd_arena* scratch,
                                           dd_arena* proc, const dd_block** result)
{
	const dd_block* request = NULL;
	if (rt_changes_pack_input(in, &request) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the request could not be packed"));
		return NULL;
	}
	const dd_status status = rt_changes_compute(scratch, proc, request, result);
	rt_block_free(request);
	if (status != DD_OK || *result == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the run could not make its result"));
		return NULL;
	}
	return (const rt_changes_model*)*result;
}

static rt_changes_input head_input(dd_string working)
{
	rt_changes_input in;
	memset(&in, 0, sizeof in);
	in.path = dd_string_cstr("C:\\work\\repo\\src\\app_state.cpp");
	in.repo = dd_string_cstr("C:\\work\\repo");
	in.relative = dd_string_cstr("src/app_state.cpp");
	in.git = dd_string_cstr("C:\\tools\\git.exe");
	in.rev = dd_string_cstr("HEAD");
	in.has_checkpoint = false;
	in.unsaved = true;
	in.working = working;
	return in;
}

static void should_show_a_files_changes_beside_head(rt_test_run* run)
{
	fake_git fake = {"int one;\nint two;\nint three;\n", 0, DD_OK, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_input in = head_input(dd_string_cstr("int one;\nint deux;\nint three;\n"));
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
	{
		rt_test_expect_true(run, fake.asked_for_head, dd_string_cstr("git is asked for HEAD's text of the file"));
		rt_test_expect_equal_size(run, 1, m->added, dd_string_cstr("one line added"));
		rt_test_expect_equal_size(run, 1, m->removed, dd_string_cstr("one line removed"));
		rt_test_expect_true(run, (m->flags & RT_CHANGES_UNSAVED) != 0, dd_string_cstr("by an edit not yet saved"));
		rt_test_expect_true(run, m->against == RT_CHANGES_AGAINST_HEAD, dd_string_cstr("against HEAD"));
		rt_test_expect_equal_size(run, 1, m->change_count, dd_string_cstr("one change"));
	}
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
}

// An allocator that adds up the bytes it is asked for.
typedef struct counting_allocator
{
	const dd_allocator* inner;
	size_t asked;
} counting_allocator;

static void* counting_alloc(void* ctx, size_t size)
{
	counting_allocator* c = ctx;
	c->asked += size;
	return dd_alloc(c->inner, size);
}

static void counting_free(void* ctx, void* p, size_t size)
{
	dd_free(((counting_allocator*)ctx)->inner, p, size);
}

static void should_read_a_long_text_from_git_in_linear_memory(rt_test_run* run)
{
	enum
	{
		LINES = 40000,
		LINE_BYTES = 32,
	};
	const size_t size = (size_t)LINES * LINE_BYTES;
	char* text = dd_alloc(rt_alloc(), size + 1);
	if (text == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the text could not be made"));
		return;
	}
	for (size_t i = 0; i < LINES; ++i)
	{
		memset(text + i * LINE_BYTES, 'a' + (int)(i % 26), LINE_BYTES - 1);
		text[i * LINE_BYTES + LINE_BYTES - 1] = '\n';
	}
	text[size] = 0;
	fake_git fake = {text, 0, DD_OK, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	counting_allocator counted = {rt_alloc(), 0};
	const dd_allocator counting = {counting_alloc, counting_free, &counted};
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, &counting, 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_input in = head_input(ld_string_make((const uint8_t*)text, size));
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
	{
		rt_test_expect_equal_size(run, 0, m->change_count, dd_string_cstr("the whole text came back"));
		rt_test_expect_true(run, counted.asked < size * 40, dd_string_cstr("the memory asked for stays near the text's size"));
	}
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
	dd_free(rt_alloc(), text, size + 1);
}

static void should_say_a_file_head_lacks_is_all_new(rt_test_run* run)
{
	fake_git fake = {"", 128, DD_OK, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_input in = head_input(dd_string_cstr("a\nb\n"));
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
	{
		rt_test_expect_true(run, (m->flags & RT_CHANGES_HEAD_MISSING) != 0, dd_string_cstr("the baseline is missing"));
		rt_test_expect_equal_size(run, 2, m->added, dd_string_cstr("every line is added"));
		rt_test_expect_equal_size(run, 0, m->removed, dd_string_cstr("none is removed"));
	}
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
}

static void should_say_when_git_cannot_start(rt_test_run* run)
{
	fake_git fake = {"", 0, DD_NOT_FOUND, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_input in = head_input(dd_string_cstr("a\n"));
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
	{
		rt_test_expect_true(run, (m->flags & RT_CHANGES_GIT_FAILED) != 0, dd_string_cstr("git could not be started"));
		rt_test_expect_equal_size(run, 0, m->row_count, dd_string_cstr("the result has no rows"));
	}
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
}

static void should_compare_with_the_checkpoint_text(rt_test_run* run)
{
	fake_git fake = {"", 0, DD_OK, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	rt_changes_input in = head_input(dd_string_cstr("int one;\nint deux;\nint three;\n"));
	in.has_checkpoint = true;
	in.has_checkpoint_text = true;
	in.checkpoint = dd_string_cstr("int one;\r\nint two;\r\nint three;\r\n");
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
	{
		rt_test_expect_equal_size(run, 0, (size_t)fake.calls,
		                          dd_string_cstr("git is not asked when the checkpoint kept the text"));
		rt_test_expect_true(run, m->against == RT_CHANGES_AGAINST_CHECKPOINT, dd_string_cstr("named the checkpoint"));
		rt_test_expect_equal_size(run, 1, m->added,
		                          dd_string_cstr("one line added, read without its carriage returns"));
		rt_test_expect_equal_size(run, 1, m->removed, dd_string_cstr("one line removed"));
	}
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
}

// Changes shows the rows that the diff gives for the same pair of texts, in the same order.
static void should_show_the_same_rows_for_a_fixed_pair_of_texts(rt_test_run* run)
{
	fake_git fake = {"", 0, DD_OK, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	rt_changes_input in = head_input(dd_string_cstr("a\nB\nc\ne\nf\n"));
	in.has_checkpoint = true;
	in.has_checkpoint_text = true;
	in.checkpoint = dd_string_cstr("a\nb\nc\nd\ne\n");
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
	{
		rt_diff_rows expected;
		const dd_status st = rt_diff_side_by_side(&scratch, in.checkpoint, in.working, &expected);
		size_t count = 0;
		const rt_diff_row* rows = dd_block_array(result, m->rows, sizeof(rt_diff_row), _Alignof(rt_diff_row), &count);
		rt_test_expect_true(run, st == DD_OK, dd_string_cstr("the pair could be diffed"));
		rt_test_expect_equal_size(run, expected.len, count, dd_string_cstr("the same number of rows"));
		for (size_t i = 0; st == DD_OK && i < count && i < expected.len; ++i)
		{
			if (rows[i].left != expected.p[i].left || rows[i].right != expected.p[i].right ||
			    rows[i].kind != expected.p[i].kind)
			{
				rt_test_expect_true(run, false, dd_string_cstr("a row differs from the diff of the same texts"));
				break;
			}
		}
		rt_test_expect_equal_size(run, 3, m->change_count, dd_string_cstr("the changes are where the diff puts them"));
	}
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
}

static void should_compare_a_file_with_the_disk(rt_test_run* run)
{
	dd_string path = ld_string_make(NULL, 0);
	if (!rt_test_file(run, dd_string_cstr("changes-disk.txt"), &path)) return;
	if (!rt_test_write_file(run, path, ld_view_u8_make((const uint8_t*)"one\ntwo\nthree\n", 14))) return;
	rt_changes_input in;
	memset(&in, 0, sizeof in);
	in.path = path;
	in.against_disk = true;
	in.unsaved = true;
	in.working = dd_string_cstr("one\nTWO\nthree\nfour\n");
	fake_git fake = {"", 0, DD_OK, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
	{
		rt_test_expect_equal_size(run, 0, (size_t)fake.calls, dd_string_cstr("the disk is read, not git"));
		rt_test_expect_true(run, m->against == RT_CHANGES_AGAINST_DISK, dd_string_cstr("named the file on disk"));
		rt_test_expect_equal_size(run, 1, m->removed, dd_string_cstr("the line changed on disk"));
		rt_test_expect_equal_size(run, 2, m->added, dd_string_cstr("the changed line and the new one"));
	}
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
}

static void should_say_a_deleted_file_is_no_longer_on_disk(rt_test_run* run)
{
	dd_string path = ld_string_make(NULL, 0);
	if (!rt_test_file(run, dd_string_cstr("changes-gone.txt"), &path)) return;
	rt_changes_input in;
	memset(&in, 0, sizeof in);
	in.path = path;
	in.against_disk = true;
	in.working = dd_string_cstr("kept\n");
	fake_git fake = {"", 0, DD_OK, 0, false};
	seam_guard guard;
	install_fake(&guard, &fake);
	dd_arena scratch;
	dd_arena proc;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&proc, rt_alloc(), 64 * 1024);
	const dd_block* result = NULL;
	const rt_changes_model* m = run_request(run, &in, &scratch, &proc, &result);
	restore_seams(&guard);
	if (m != NULL)
		rt_test_expect_true(run, (m->flags & RT_CHANGES_HEAD_MISSING) != 0, dd_string_cstr("the file is gone"));
	rt_block_free(result);
	dd_arena_free(&scratch);
	dd_arena_free(&proc);
}

typedef struct deleted_fixture
{
	fake_git git;
	sys_event delivered;
} deleted_fixture;

static dd_status changes_post(void* ctx, uint64_t token, int64_t value)
{
	deleted_fixture* fixture = ctx;
	if (token == RT_POST_JOB_DONE && value == RT_JOB_CHANGES) sys_event_set(&fixture->delivered);
	return DD_OK;
}

static void should_show_a_git_deletion_without_opening_a_document(rt_test_run* run)
{
	dd_string marker;
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr(".git"), &marker) || !rt_test_file(run, dd_string_cstr("deleted.c"), &path) ||
	    !rt_test_write_file(run, marker, dd_string_bytes(dd_string_cstr("gitdir: elsewhere\n"))))
		return;

	dd_test* t = rt_test_of(run);
	deleted_fixture fixture = {.git = {"one\ntwo\n", 0, DD_OK, 0, false}};
	if (!DD_EXPECT_OK(t, sys_event_init(&fixture.delivered, false, false, NULL))) return;
	rt_app* app = rt_state();
	if (DD_EXPECT_OK(t, rt_workspace_scan(rt_path_parent(marker))) &&
	    DD_EXPECT_OK(t, rt_jobs_start(&app->jobs, 1, NULL)))
	{
		const rt_seams original = *rt_seams_get();
		rt_seams seams = original;
		seams.ctx = &fixture;
		seams.run_process = fake_run_process;
		seams.post = changes_post;
		rt_seams_set(&seams);
		const dd_string saved_git = app->git.path;
		app->git.path = dd_string_cstr("fake-git");
		if (DD_EXPECT_OK(t, rt_changes_show(path, false)) && DD_EXPECT(t, !rt_changes_pending()) &&
		    DD_EXPECT_OK(t, sys_event_wait(&fixture.delivered, 5000)))
		{
			rt_ticket ticket;
			const dd_block* result = NULL;
			if (DD_EXPECT(t, rt_job_take(&app->jobs, RT_JOB_CHANGES, &ticket, &result)))
			{
				rt_changes_job_done(ticket, result);
				const rt_changes_model* model = rt_changes_current();
				if (DD_EXPECT(t, model != NULL))
				{
					DD_EXPECT_EQ_U64(t, 2, model->removed);
					DD_EXPECT_EQ_U64(t, 0, model->right_count);
					DD_EXPECT(t, (model->flags & RT_CHANGES_WORKING_MISSING) != 0);
					rt_changes_open_row(0);
					DD_EXPECT(t, rt_changes_shown());
				}
			}
			DD_EXPECT(t, rt_docs_find(&app->docs, path) == NULL && fixture.git.asked_for_head);
			if (rt_test_write_file(run, path, dd_string_bytes(dd_string_cstr("back\n"))))
			{
				(void)rt_changes_refresh();
				DD_EXPECT(t, rt_changes_current() == NULL && !rt_changes_pending());
			}
		}
		rt_jobs_stop(&app->jobs);
		app->git.path = saved_git;
		rt_seams_set(&original);
	}
	rt_changes_close();
	rt_changes_free();
	rt_workspace_reset();
	sys_event_destroy(&fixture.delivered);
}

// Shows path's changes with the cursor going where landing says, and gives the row it went to.
static size_t landed(dd_test* t, deleted_fixture* fixture, dd_string path, rt_changes_landing landing, int32_t line)
{
	rt_app* app = rt_state();
	rt_ticket ticket;
	const dd_block* result = NULL;
	if (!DD_EXPECT_OK(t, rt_changes_show_at(path, landing, line)) || !DD_EXPECT(t, rt_changes_landing_pending()) ||
	    !DD_EXPECT_OK(t, sys_event_wait(&fixture->delivered, 5000)) ||
	    !DD_EXPECT(t, rt_job_take(&app->jobs, RT_JOB_CHANGES, &ticket, &result)))
		return SIZE_MAX;
	rt_changes_job_done(ticket, result);
	DD_EXPECT(t, !rt_changes_landing_pending() && app->flow.focus == RT_FOCUS_DIFF);
	return app->diff.cursor_row;
}

static void should_step_through_a_files_changes(rt_test_run* run)
{
	dd_string marker;
	dd_string path;
	rt_doc* doc = NULL;
	dd_test* t = rt_test_of(run);
	if (!rt_test_file(run, dd_string_cstr(".git"), &marker) || !rt_test_file(run, dd_string_cstr("steps.c"), &path) ||
	    !rt_test_write_file(run, marker, dd_string_bytes(dd_string_cstr("gitdir: elsewhere\n"))))
		return;
	const dd_string working = dd_string_cstr("a\nB\nc\nd\ne\nF\ng\nh\ni\nJ\n");
	deleted_fixture fixture = {.git = {"a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n", 0, DD_OK, 0, false}};
	if (!rt_test_write_file(run, path, dd_string_bytes(working)) ||
	    !DD_EXPECT_OK(t, sys_event_init(&fixture.delivered, false, false, NULL)))
		return;
	rt_app* app = rt_state();
	if (DD_EXPECT_OK(t, rt_doc_new(path, &doc)) && DD_EXPECT_OK(t, txt_buffer_set_text(rt_doc_buffer(doc), working)) &&
	    DD_EXPECT_OK(t, rt_workspace_scan(rt_path_parent(marker))) &&
	    DD_EXPECT_OK(t, rt_jobs_start(&app->jobs, 1, NULL)))
	{
		txt_buffer_set_modified(rt_doc_buffer(doc), false);
		rt_doc_free(rt_docs_add(&app->docs, doc));
		const rt_seams original = *rt_seams_get();
		rt_seams seams = original;
		seams.ctx = &fixture;
		seams.run_process = fake_run_process;
		seams.post = changes_post;
		rt_seams_set(&seams);
		const dd_string saved_git = app->git.path;
		app->git.path = dd_string_cstr("fake-git");

		// The changes are rows 1, 5 and 9.
		DD_EXPECT_EQ_U64(t, 9, landed(t, &fixture, path, RT_CHANGES_LAND_LAST, 0));
		DD_EXPECT_EQ_U64(t, 1, landed(t, &fixture, path, RT_CHANGES_LAND_FIRST, 0));
		DD_EXPECT_EQ_U64(t, 5, landed(t, &fixture, path, RT_CHANGES_LAND_AFTER, 3));
		DD_EXPECT_EQ_U64(t, 1, landed(t, &fixture, path, RT_CHANGES_LAND_BEFORE, 3));

		DD_EXPECT(t, rt_changes_step(true, false) && app->diff.cursor_row == 5);
		DD_EXPECT(t, rt_changes_step(true, false) && app->diff.cursor_row == 9);
		DD_EXPECT(t, !rt_changes_step(true, false) && app->diff.cursor_row == 9);
		DD_EXPECT(t, rt_changes_step(true, true) && app->diff.cursor_row == 1);
		DD_EXPECT(t, !rt_changes_step(false, false) && app->diff.cursor_row == 1);

		// The reader moved: a step goes by the row they are on.
		app->diff.current_change = RT_DIFF_NO_CHANGE;
		app->diff.cursor_row = 7;
		DD_EXPECT(t, rt_changes_step(false, false) && app->diff.cursor_row == 5);

		rt_jobs_stop(&app->jobs);
		app->git.path = saved_git;
		rt_seams_set(&original);
	}
	rt_changes_close();
	rt_changes_free();
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (app->docs.slot[i] != doc || doc == NULL) continue;
		rt_doc_free(doc);
		app->docs.slot[i] = NULL;
		--app->docs.count;
		app->docs.active = RT_RESIDENT_DOCUMENTS;
	}
	rt_workspace_reset();
	sys_event_destroy(&fixture.delivered);
}

static void should_step_through_a_files_changes_case(dd_test* t)
{
	rt_test_case(t, should_step_through_a_files_changes);
}

static void should_show_a_files_changes_beside_head_case(dd_test* t)
{
	rt_test_case(t, should_show_a_files_changes_beside_head);
}

static void should_read_a_long_text_from_git_in_linear_memory_case(dd_test* t)
{
	rt_test_case(t, should_read_a_long_text_from_git_in_linear_memory);
}

static void should_say_a_file_head_lacks_is_all_new_case(dd_test* t)
{
	rt_test_case(t, should_say_a_file_head_lacks_is_all_new);
}

static void should_say_when_git_cannot_start_case(dd_test* t)
{
	rt_test_case(t, should_say_when_git_cannot_start);
}

static void should_compare_with_the_checkpoint_text_case(dd_test* t)
{
	rt_test_case(t, should_compare_with_the_checkpoint_text);
}

static void should_show_the_same_rows_for_a_fixed_pair_of_texts_case(dd_test* t)
{
	rt_test_case(t, should_show_the_same_rows_for_a_fixed_pair_of_texts);
}

static void should_compare_a_file_with_the_disk_case(dd_test* t)
{
	rt_test_case(t, should_compare_a_file_with_the_disk);
}

static void should_say_a_deleted_file_is_no_longer_on_disk_case(dd_test* t)
{
	rt_test_case(t, should_say_a_deleted_file_is_no_longer_on_disk);
}

static void should_show_a_git_deletion_without_opening_a_document_case(dd_test* t)
{
	rt_test_case(t, should_show_a_git_deletion_without_opening_a_document);
}

// A removed row has no working line, so the line that follows it stands for it, and the one before at the end.
static void should_name_the_working_line_at_the_diffs_cursor(rt_test_run* run)
{
	static const rt_diff_row rows[] = {{0, 0, RT_DIFF_SAME},
	                                   {1, -1, RT_DIFF_REMOVED},
	                                   {2, 1, RT_DIFF_SAME},
	                                   {3, -1, RT_DIFF_REMOVED}};
	rt_diff_state* d = &rt_state()->diff;
	const rt_diff_state saved = *d;
	d->rows = (rt_diff_rows){rows, sizeof rows / sizeof rows[0]};
	d->cursor_row = RT_DIFF_NO_CHANGE;
	rt_test_expect_true(run, rt_diffview_line() == -1, dd_string_cstr("no cursor, no line"));
	d->cursor_row = 1;
	rt_test_expect_true(run, rt_diffview_line() == 1, dd_string_cstr("the line after a removed one"));
	d->cursor_row = 3;
	rt_test_expect_true(run, rt_diffview_line() == 1, dd_string_cstr("the line before one removed at the end"));
	*d = saved;
}

// Inline rows show what a change removes above what it adds, side by side rows pair them.
static void should_name_the_working_line_a_shown_row_stands_for(rt_test_run* run)
{
	static const ui_hunk hunks[] =
		{{.left_first = 0, .left_count = 2, .right_first = 0, .right_count = 2, .kind = UI_HUNK_SAME},
	     {.left_first = 2, .left_count = 3, .right_first = 2, .right_count = 1, .kind = UI_HUNK_CHANGED},
	     {.left_first = 5, .left_count = 2, .right_first = 3, .right_count = 0, .kind = UI_HUNK_REMOVED},
	     {.left_first = 7, .left_count = 1, .right_first = 3, .right_count = 1, .kind = UI_HUNK_SAME},
	     {.left_first = 8, .left_count = 1, .right_first = 4, .right_count = 0, .kind = UI_HUNK_REMOVED}};
	static const int32_t inline_lines[] = {0, 1, 2, 2, 2, 2, 3, 3, 3, 3, 3};
	static const int32_t side_lines[] = {0, 1, 2, 2, 2, 3, 3, 3, 3, 3};
	ui_diff_state st = {.unified = 1};
	st.diff.hunks = hunks;
	st.diff.hunk_count = sizeof hunks / sizeof hunks[0];
	for (size_t i = 0; i < sizeof inline_lines / sizeof inline_lines[0]; ++i)
		rt_test_expect_true(run, rt_diffview_line_at(&st, i) == inline_lines[i],
		                    dd_string_cstr("an inline row's line"));
	st.unified = 0;
	for (size_t i = 0; i < sizeof side_lines / sizeof side_lines[0]; ++i)
		rt_test_expect_true(run, rt_diffview_line_at(&st, i) == side_lines[i],
		                    dd_string_cstr("a side by side row's line"));
	st.diff.hunk_count = 0;
	rt_test_expect_true(run, rt_diffview_line_at(&st, 0) == -1, dd_string_cstr("no rows, no line"));
}

static void should_name_the_working_line_a_shown_row_stands_for_case(dd_test* t)
{
	rt_test_case(t, should_name_the_working_line_a_shown_row_stands_for);
}

static void should_name_the_working_line_at_the_diffs_cursor_case(dd_test* t)
{
	rt_test_case(t, should_name_the_working_line_at_the_diffs_cursor);
}

static const dd_test_case cases[] = {
	{"should_step_through_a_files_changes", should_step_through_a_files_changes_case},
	{"should_name_the_working_line_a_shown_row_stands_for", should_name_the_working_line_a_shown_row_stands_for_case},
	{"should_name_the_working_line_at_the_diffs_cursor", should_name_the_working_line_at_the_diffs_cursor_case},
	{"should_show_a_files_changes_beside_head", should_show_a_files_changes_beside_head_case},
	{"should_read_a_long_text_from_git_in_linear_memory", should_read_a_long_text_from_git_in_linear_memory_case},
	{"should_say_a_file_head_lacks_is_all_new", should_say_a_file_head_lacks_is_all_new_case},
	{"should_say_when_git_cannot_start", should_say_when_git_cannot_start_case},
	{"should_compare_with_the_checkpoint_text", should_compare_with_the_checkpoint_text_case},
	{"should_show_the_same_rows_for_a_fixed_pair_of_texts", should_show_the_same_rows_for_a_fixed_pair_of_texts_case},
	{"should_compare_a_file_with_the_disk", should_compare_a_file_with_the_disk_case},
	{"should_say_a_deleted_file_is_no_longer_on_disk", should_say_a_deleted_file_is_no_longer_on_disk_case},
	{"should_show_a_git_deletion_without_opening_a_document",
     should_show_a_git_deletion_without_opening_a_document_case},
};

const dd_test_suite rt_changes_suite = {"changes", cases, sizeof cases / sizeof cases[0]};
