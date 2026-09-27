// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The flow's cases: Back and Forward and their history rules, the recent lists, the reads through RT_JOB_LOAD, the saves,
// the questions that cannot be shown, and zoom. Each case works on rt_state()'s flow and documents, and reset puts back
// what it changed. Files are written in the run's own folder; the scheduler and the window's mailbox are the tests' own.

#include "rt_flow.h"

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_disk.h"
#include "rt_doc.h"
#include "rt_job.h"
#include "rt_main.h"
#include "rt_path.h"
#include "rt_seams.h"
#include "rt_settings.h"
#include "rt_test_support.h"
#include "rt_tree.h"
#include "rt_ui.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/platform.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/buffer.h"

#include <stdio.h>
#include <string.h>

#define RT_FLOW_TEST_WAIT_MS 10000

static dd_string none(void)
{
	return dd_string_cstr("");
}

static void close_question(void)
{
	rt_shell_state* shell = &rt_state()->shell;
	if (!shell->question_open) return;
	rt_main_answer(RT_ANSWER_CANCEL);
	shell->question_open = false;
	shell->question_answered = false;
	shell->question_answer = NULL;
	shell->question_ctx = NULL;
}

static void hold_question(void)
{
	rt_state()->shell.question_open = true;
}

static void reset_flow(void)
{
	close_question();
	rt_app* app = rt_state();
	rt_docs* docs = &app->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc_free(docs->slot[i]);
		docs->slot[i] = NULL;
	}
	docs->count = 0;
	docs->active = RT_RESIDENT_DOCUMENTS;
	docs->clock = 0;
	memset(docs->last_use, 0, sizeof docs->last_use);

	rt_flow_state* f = &app->flow;
	dd_arena_free(&f->text);
	dd_arena_free(&f->root_text);
	dd_arena_free(&f->scratch);
	memset(f, 0, sizeof *f);
	rt_tree_free();

	rt_session_free(&app->session);
	(void)rt_session_init(&app->session);
	memset(app->disk.marks, 0, sizeof app->disk.marks);
	app->settings.text_size = RT_FONT_TEXT_DEFAULT;
	app->settings.list_size = RT_FONT_LIST_DEFAULT;
	rt_chrome_set_message(none());
}

static size_t slot_of(const rt_doc* doc)
{
	const rt_docs* docs = &rt_state()->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] == doc) return i;
	}
	return RT_RESIDENT_DOCUMENTS;
}

static rt_doc* open_doc(const dd_string path, const dd_string text)
{
	rt_doc* doc = NULL;
	if (rt_doc_new(path, &doc) != DD_OK) return NULL;
	if (txt_buffer_set_text(rt_doc_buffer(doc), text) != DD_OK)
	{
		rt_doc_free(doc);
		return NULL;
	}
	txt_buffer_set_modified(rt_doc_buffer(doc), false);
	rt_doc_free(rt_docs_add(&rt_state()->docs, doc));
	rt_flow_activate(slot_of(doc));
	return doc;
}

static dd_string lines_text(dd_arena* arena, const size_t count)
{
	const size_t cap = count * 16 + 1;
	char* buffer = dd_arena_alloc_uninit(arena, cap, 1);
	size_t n = 0;
	for (size_t i = 0; buffer != NULL && i < count; ++i)
	{
		n += (size_t)snprintf(buffer + n, cap - n, "line %zu\n", i);
	}
	return buffer != NULL ? ld_string_make((const uint8_t*)buffer, n) : none();
}

static bool file_with(rt_test_run* run, const char* name, const char* text, dd_string* path)
{
	if (!rt_test_file(run, dd_string_cstr(name), path)) return false;
	return rt_test_write_file(run, *path, dd_string_bytes(dd_string_cstr(text)));
}

static bool file_holds(rt_test_run* run, const dd_string path, const dd_string text)
{
	dd_view_u8 bytes = {NULL, 0};
	if (!rt_test_read_file(run, path, &bytes)) return false;
	return bytes.len == text.len && (text.len == 0 || memcmp(bytes.p, text.p, text.len) == 0);
}

// ---- The job scheduler, for the cases that read a document ------------------------------------------------------------

typedef struct flow_jobs
{
	rt_seams saved;
	rt_seams installed;
	sys_event announced;
} flow_jobs;

static dd_status quiet_post(void* ctx, uint64_t token, int64_t value)
{
	(void)token;
	(void)value;
	sys_event_set(ctx);
	return DD_OK;
}

static bool jobs_start(flow_jobs* fj, rt_test_run* run)
{
	memset(fj, 0, sizeof *fj);
	fj->saved = *rt_seams_get();
	fj->installed = fj->saved;
	fj->installed.ctx = &fj->announced;
	fj->installed.post = quiet_post;
	dd_error se;
	memset(&se, 0, sizeof se);
	if (sys_event_init(&fj->announced, false, false, &se) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the announcement does not start"));
		return false;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	if (rt_jobs_start(&rt_state()->jobs, 2, &error) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the scheduler does not start"));
		sys_event_destroy(&fj->announced);
		return false;
	}
	rt_seams_set(&fj->installed);
	return true;
}

static void jobs_stop(flow_jobs* fj)
{
	rt_jobs_stop(&rt_state()->jobs);
	rt_seams_set(&fj->saved);
	sys_event_destroy(&fj->announced);
}

static bool drain_loads(flow_jobs* fj, const uint32_t want)
{
	uint32_t handled = 0;
	while (handled < want)
	{
		rt_ticket ticket;
		const dd_block* result = NULL;
		while (rt_job_take(&rt_state()->jobs, RT_JOB_LOAD, &ticket, &result))
		{
			rt_flow_job_done(ticket, result);
			++handled;
		}
		if (handled >= want) break;
		if (sys_event_wait(&fj->announced, RT_FLOW_TEST_WAIT_MS) != DD_OK) return false;
	}
	return true;
}

static bool open_offscreen(rt_test_run* run)
{
	pf_config cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.alloc = rt_alloc();
	cfg.ui = rt_ui_app();
	cfg.render = PF_RENDER_SOFTWARE;
	const pf_app empty = {0};
	if (!rt_test_expect_true(run, pf_begin(&cfg, &empty) == DD_OK, dd_string_cstr("the platform begins")))
	{
		return false;
	}
	if (!rt_test_expect_true(run, rt_ui_open(true, NULL) == DD_OK, dd_string_cstr("the offscreen window opens")))
	{
		(void)pf_end();
		return false;
	}
	return true;
}

static void close_offscreen(void)
{
	(void)pf_window_close(RT_WINDOW_MAIN);
	(void)pf_end();
}

// ---- Back and Forward --------------------------------------------------------------------------------------------------

static void should_track_back_and_forward(rt_test_run* run)
{
	reset_flow();
	rt_test_expect_true(run, !rt_flow_can_back() && !rt_flow_can_forward(), dd_string_cstr("nowhere to go at first"));
	rt_test_expect_true(run, !rt_flow_back(), dd_string_cstr("back reports, and does not reach for an empty stack"));
	rt_test_expect_equal_string(run, dd_string_cstr("Nowhere to go back to."), rt_chrome_message(),
	                            dd_string_cstr("the message says so"));

	dd_string a_path, b_path;
	if (!rt_test_file(run, dd_string_cstr("a.txt"), &a_path) || !rt_test_file(run, dd_string_cstr("b.txt"), &b_path))
	{
		reset_flow();
		return;
	}
	rt_doc* a = open_doc(a_path, dd_string_cstr("alpha\n"));
	rt_doc* b = open_doc(b_path, dd_string_cstr("beta\n"));
	if (a == NULL || b == NULL)
	{
		reset_flow();
		return;
	}

	rt_flow_activate(slot_of(a));
	rt_flow_record();
	rt_test_expect_true(run, rt_flow_can_back() && !rt_flow_can_forward(),
	                    dd_string_cstr("a jump remembers where it left"));
	rt_flow_activate(slot_of(b));

	rt_test_expect_true(run, rt_flow_back(), dd_string_cstr("back returns to the recorded place"));
	rt_test_expect_true(run, rt_docs_active(&rt_state()->docs) == a, dd_string_cstr("and shows that document"));
	rt_test_expect_true(run, rt_flow_can_forward(), dd_string_cstr("forward then leads to where back left"));
	rt_test_expect_true(run, rt_flow_forward(), dd_string_cstr("forward goes on"));
	rt_test_expect_true(run, rt_docs_active(&rt_state()->docs) == b, dd_string_cstr("and shows the document again"));
	rt_test_expect_true(run, rt_flow_can_back() && !rt_flow_can_forward(), dd_string_cstr("nothing lies ahead now"));
	reset_flow();
}

static void should_drop_forward_places_on_a_new_place(rt_test_run* run)
{
	reset_flow();
	dd_string a_path, b_path;
	if (!rt_test_file(run, dd_string_cstr("a.txt"), &a_path) || !rt_test_file(run, dd_string_cstr("b.txt"), &b_path))
	{
		reset_flow();
		return;
	}
	rt_doc* a = open_doc(a_path, dd_string_cstr("alpha\n"));
	rt_doc* b = open_doc(b_path, dd_string_cstr("beta\n"));
	if (a == NULL || b == NULL)
	{
		reset_flow();
		return;
	}
	rt_flow_activate(slot_of(a));
	rt_flow_record();
	rt_flow_activate(slot_of(b));
	rt_test_expect_true(run, rt_flow_back(), dd_string_cstr("back goes to a"));
	rt_test_expect_true(run, rt_flow_can_forward(), dd_string_cstr("b lies ahead"));

	rt_flow_record();
	rt_test_expect_true(run, !rt_flow_can_forward(), dd_string_cstr("a new place drops the forward places"));
	reset_flow();
}

static void should_not_repeat_the_same_place(rt_test_run* run)
{
	reset_flow();
	dd_string a_path;
	if (!rt_test_file(run, dd_string_cstr("a.txt"), &a_path))
	{
		reset_flow();
		return;
	}
	if (open_doc(a_path, dd_string_cstr("alpha\n")) == NULL)
	{
		reset_flow();
		return;
	}
	rt_flow_record();
	rt_flow_record();
	rt_test_expect_true(run, rt_flow_back(), dd_string_cstr("the one place goes back to itself"));
	rt_test_expect_true(run, !rt_flow_back(), dd_string_cstr("and there is no second place"));
	reset_flow();
}

static void should_keep_only_the_newest_back_places(rt_test_run* run)
{
	reset_flow();
	dd_arena* arena = rt_test_arena(run);
	dd_string a_path;
	if (!rt_test_file(run, dd_string_cstr("a.txt"), &a_path))
	{
		reset_flow();
		return;
	}
	rt_doc* a = open_doc(a_path, lines_text(arena, 80));
	if (a == NULL)
	{
		reset_flow();
		return;
	}
	for (int32_t line = 0; line < 70; ++line)
	{
		txt_buffer_set_cursor(rt_doc_buffer(a), (txt_location){0, line});
		rt_flow_record();
	}
	size_t walked = 0;
	while (walked < 100 && rt_flow_back()) ++walked;
	rt_test_expect_equal_size(run, RT_HISTORY_ENTRIES, walked, dd_string_cstr("the newest sixty-four places are kept"));
	reset_flow();
}

static void should_keep_places_valid_as_the_text_is_compacted(rt_test_run* run)
{
	reset_flow();
	dd_arena* arena = rt_test_arena(run);
	dd_string names[3];
	rt_doc* docs[3];
	const char* files[3] = {"a.txt", "b.txt", "c.txt"};
	for (size_t i = 0; i < 3; ++i)
	{
		if (!rt_test_file(run, dd_string_cstr(files[i]), &names[i]))
		{
			reset_flow();
			return;
		}
		docs[i] = open_doc(names[i], lines_text(arena, 60));
		if (docs[i] == NULL)
		{
			reset_flow();
			return;
		}
	}
	for (int32_t i = 0; i < 200; ++i)
	{
		const size_t which = (size_t)i % 3;
		rt_flow_activate(slot_of(docs[which]));
		txt_buffer_set_cursor(rt_doc_buffer(docs[which]), (txt_location){0, i % 50});
		rt_flow_record();
	}
	rt_test_expect_true(run, rt_flow_back(), dd_string_cstr("back shows the newest place"));
	rt_test_expect_true(run, rt_flow_back(), dd_string_cstr("and the one before it"));
	rt_test_expect_true(run, rt_docs_active(&rt_state()->docs) == docs[0], dd_string_cstr("in its own document"));
	rt_test_expect_equal_i64(run, 48, txt_buffer_cursor(rt_doc_buffer(docs[0])).y, dd_string_cstr("on its own line"));
	reset_flow();
}

// ---- Opening ------------------------------------------------------------------------------------------------------------

static void should_select_the_range_of_an_open_document(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("range.txt"), &path))
	{
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(path, lines_text(rt_test_arena(run), 80));
	if (doc == NULL)
	{
		reset_flow();
		return;
	}
	rt_doc_set_disk_time(doc, RT_DISK_TIME_FAILED);
	rt_test_expect_true(run, rt_flow_open_range(path, 42, 4, 3) == DD_OK, dd_string_cstr("the document opens"));
	const txt_selection sel = txt_buffer_selection(rt_doc_buffer(doc));
	rt_test_expect_equal_i64(run, 4, sel.start.x, dd_string_cstr("the range starts at its column"));
	rt_test_expect_equal_i64(run, 7, sel.end.x, dd_string_cstr("and ends after its length"));
	rt_test_expect_equal_i64(run, 42, sel.end.y, dd_string_cstr("on its line"));
	rt_test_expect_equal_i64(run, 42, rt_state()->docview.reveal_at.y,
	                         dd_string_cstr("and asks the document view to reveal the line"));
	reset_flow();
}

static void should_say_a_missing_file_was_not_found(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("never-written.txt"), &path))
	{
		reset_flow();
		return;
	}
	rt_test_expect_true(run, rt_flow_open_path(path, 0, 0) == DD_NOT_FOUND, dd_string_cstr("the file is not opened"));
	char message[512];
	(void)snprintf(message, sizeof message, "'%.*s' was not found.", (int)path.len, (const char*)path.p);
	rt_test_expect_equal_string(run, dd_string_cstr(message), rt_chrome_message(),
	                            dd_string_cstr("the message names it"));
	reset_flow();
}

static dd_status refuse_post(void* ctx, uint64_t token, int64_t value)
{
	(void)quiet_post(ctx, token, value);
	return DD_LIMIT;
}

static void should_read_a_file_through_a_load_job(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!file_with(run, "read.txt", "loaded text\n", &path))
	{
		reset_flow();
		return;
	}
	flow_jobs fj;
	if (!jobs_start(&fj, run))
	{
		reset_flow();
		return;
	}
	fj.installed.post = refuse_post;
	rt_seams_set(&fj.installed);
	rt_test_expect_true(run, rt_flow_open_path(path, -1, -1) == DD_OK, dd_string_cstr("the read is started"));
	rt_test_expect_true(run, rt_docs_active(&rt_state()->docs) != NULL,
	                    dd_string_cstr("the document is shown before its text arrives"));
	DD_EXPECT_OK(rt_test_of(run), sys_event_wait(&fj.announced, RT_FLOW_TEST_WAIT_MS));
	rt_on_timer(RT_ACT_SHELL_TIMER_JOBS);
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	rt_test_expect_true(run, doc != NULL && rt_doc_disk_time(doc) > 1,
	                    dd_string_cstr("its text is read from its file"));
	if (doc != NULL)
	{
		rt_test_expect_equal_string(run, dd_string_cstr("loaded text"), txt_buffer_line(rt_doc_buffer(doc), 0),
		                            dd_string_cstr("the first line"));
	}
	jobs_stop(&fj);
	reset_flow();
}

static void should_read_each_of_two_overlapping_documents(rt_test_run* run)
{
	reset_flow();
	dd_string first, second;
	if (!file_with(run, "first.txt", "first text\n", &first) || !file_with(run, "second.txt", "second text\n", &second))
	{
		reset_flow();
		return;
	}
	flow_jobs fj;
	if (!jobs_start(&fj, run))
	{
		reset_flow();
		return;
	}
	rt_test_expect_true(run, rt_flow_open_path(first, -1, -1) == DD_OK, dd_string_cstr("the first read starts"));
	rt_test_expect_true(run, rt_flow_open_path(second, -1, -1) == DD_OK, dd_string_cstr("the second read starts"));
	rt_test_expect_true(run, drain_loads(&fj, 2), dd_string_cstr("both reads arrive"));
	const rt_doc* a = rt_docs_find(&rt_state()->docs, first);
	const rt_doc* b = rt_docs_find(&rt_state()->docs, second);
	rt_test_expect_true(run, a != NULL && rt_doc_disk_time(a) > 1, dd_string_cstr("the first document is read"));
	rt_test_expect_true(run, b != NULL && rt_doc_disk_time(b) > 1, dd_string_cstr("the second document is read"));
	jobs_stop(&fj);
	reset_flow();
}

static void should_keep_gutter_ranges_from_a_disk_reload(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!file_with(run, "reload-marks.txt", "keep\nold\nkeep again\n", &path))
	{
		reset_flow();
		return;
	}
	flow_jobs fj;
	if (!jobs_start(&fj, run))
	{
		reset_flow();
		return;
	}
	if (rt_test_expect_true(run, rt_flow_open_path(path, -1, -1) == DD_OK && drain_loads(&fj, 1),
	                        dd_string_cstr("the original document is ready")) &&
	    rt_test_write_file(run, path, dd_string_bytes(dd_string_cstr("keep\nnew\nanother\nkeep again\n"))))
	{
		const rt_doc* doc = rt_docs_active(&rt_state()->docs);
		if (rt_test_expect_true(run, doc != NULL && rt_flow_reload(slot_of(doc)) == DD_OK && drain_loads(&fj, 1),
		                        dd_string_cstr("the changed document is reloaded")))
		{
			const rt_range_view ranges = rt_doc_reloaded_ranges(doc);
			rt_test_expect_true(run, ranges.len == 1 && ranges.p[0].first == 1 && ranges.p[0].last == 2,
			                    dd_string_cstr("adjacent changed and inserted lines share one gutter range"));
		}
	}
	jobs_stop(&fj);
	reset_flow();
}

static void should_keep_the_newest_read_of_a_document(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!file_with(run, "newest.txt", "newest text\n", &path))
	{
		reset_flow();
		return;
	}
	flow_jobs fj;
	if (!jobs_start(&fj, run))
	{
		reset_flow();
		return;
	}
	rt_test_expect_true(run, rt_flow_open_path(path, -1, -1) == DD_OK, dd_string_cstr("the first read starts"));
	DD_EXPECT(rt_test_of(run), rt_flow_save_active(path) == DD_ACCESS_DENIED);
	DD_EXPECT(rt_test_of(run), file_holds(run, path, dd_string_cstr("newest text\n")));
	rt_test_expect_true(run, rt_flow_open_path(path, -1, -1) == DD_OK, dd_string_cstr("the second read starts"));
	rt_test_expect_true(run, drain_loads(&fj, 2), dd_string_cstr("both reads arrive"));
	rt_doc* doc = rt_docs_find(&rt_state()->docs, path);
	rt_test_expect_true(run, doc != NULL && rt_doc_disk_time(doc) > 1, dd_string_cstr("the document is read"));
	if (doc != NULL)
	{
		rt_test_expect_equal_string(run, dd_string_cstr("newest text"), txt_buffer_line(rt_doc_buffer(doc), 0),
		                            dd_string_cstr("its text is the file's"));
	}
	jobs_stop(&fj);
	reset_flow();
}

// ---- Recent lists and the workspace --------------------------------------------------------------------------------------

static void should_keep_recent_files_most_recent_first(rt_test_run* run)
{
	reset_flow();
	dd_string a_path, b_path, c_path;
	if (!rt_test_file(run, dd_string_cstr("a.txt"), &a_path) || !rt_test_file(run, dd_string_cstr("b.txt"), &b_path) ||
	    !rt_test_file(run, dd_string_cstr("c.txt"), &c_path))
	{
		reset_flow();
		return;
	}
	rt_doc* a = open_doc(a_path, none());
	rt_doc* b = open_doc(b_path, none());
	rt_doc* c = open_doc(c_path, none());
	if (a == NULL || b == NULL || c == NULL)
	{
		reset_flow();
		return;
	}
	const rt_text_list* files = &rt_state()->session.recent_files;
	rt_test_expect_equal_size(run, 3, files->count, dd_string_cstr("each opened file is remembered"));
	rt_test_expect_equal_string(run, c_path, rt_text_list_get(files, 0), dd_string_cstr("the newest first"));
	rt_test_expect_equal_string(run, a_path, rt_text_list_get(files, 2), dd_string_cstr("the oldest last"));
	rt_flow_activate(slot_of(a));
	rt_test_expect_equal_size(run, 3, files->count, dd_string_cstr("a file used again is listed once"));
	rt_test_expect_equal_string(run, a_path, rt_text_list_get(files, 0), dd_string_cstr("and moves to the front"));
	rt_test_expect_equal_string(run, c_path, rt_text_list_get(files, 1), dd_string_cstr("the rest keep their order"));
	reset_flow();
}

static void should_remember_recent_root_folders_most_recent_first(rt_test_run* run)
{
	reset_flow();
	dd_string one, two, a_path;
	if (!rt_test_file(run, dd_string_cstr("one"), &one) || !rt_test_file(run, dd_string_cstr("two"), &two))
	{
		reset_flow();
		return;
	}
	if (rt_path_join(rt_test_arena(run), one, dd_string_cstr("a.txt"), &a_path) != DD_OK)
	{
		reset_flow();
		return;
	}
	(void)rt_flow_set_root(one);
	(void)rt_flow_set_root(two);
	(void)rt_flow_set_root(one);
	const rt_text_list* folders = &rt_state()->session.recent_folders;
	rt_test_expect_equal_size(run, 2, folders->count, dd_string_cstr("the folder set again is listed once"));
	rt_test_expect_equal_string(run, one, rt_text_list_get(folders, 0), dd_string_cstr("the latest folder is first"));
	rt_test_expect_equal_string(run, two, rt_text_list_get(folders, 1), dd_string_cstr("the older one follows"));

	if (open_doc(a_path, none()) == NULL)
	{
		rt_workspace_reset();
		reset_flow();
		return;
	}
	(void)rt_flow_set_root(two);
	(void)rt_flow_set_root(one);
	rt_test_expect_equal_string(run, a_path, rt_text_list_get(&rt_state()->session.recent_documents, 0),
	                            dd_string_cstr("the folder's document is kept"));

	dd_string names[10];
	char name[8];
	for (int i = 0; i < 10; ++i)
	{
		(void)snprintf(name, sizeof name, "f%d", i);
		if (!rt_test_file(run, dd_string_cstr(name), &names[i]))
		{
			rt_workspace_reset();
			reset_flow();
			return;
		}
		(void)rt_flow_set_root(names[i]);
	}
	rt_test_expect_equal_size(run, RT_RECENT_FOLDERS, folders->count, dd_string_cstr("capped at eight"));
	rt_test_expect_equal_string(run, names[9], rt_text_list_get(folders, 0), dd_string_cstr("the newest kept first"));
	rt_workspace_reset();
	reset_flow();
}

static void should_restore_a_session_document_without_moving_the_root(rt_test_run* run)
{
	reset_flow();
	dd_string file;
	if (!file_with(run, "session.cpp", "int g;\n", &file))
	{
		reset_flow();
		return;
	}
	const dd_string folder = rt_path_parent(file);
	rt_app* app = rt_state();
	(void)rt_text_list_push(&app->session.startup_folder, folder);
	(void)rt_text_list_push(&app->session.startup_document, file);
	flow_jobs fj;
	if (!jobs_start(&fj, run))
	{
		reset_flow();
		return;
	}
	rt_test_expect_true(run, rt_flow_start(none(), false) == DD_OK, dd_string_cstr("the session starts"));
	rt_test_expect_true(run, drain_loads(&fj, 1), dd_string_cstr("the document is read"));
	rt_test_expect_true(run, rt_path_compare(rt_flow_root(), folder) == 0,
	                    dd_string_cstr("the root is still the folder"));
	const rt_doc* shown = rt_docs_active(&app->docs);
	rt_test_expect_true(run, shown != NULL && rt_path_compare(rt_doc_path(shown), file) == 0,
	                    dd_string_cstr("and the document reopens"));
	rt_workspace_reset();
	jobs_stop(&fj);
	reset_flow();
}

// ---- Saves and the questions ----------------------------------------------------------------------------------------------

static void should_write_a_generated_document_read_only(rt_test_run* run)
{
	reset_flow();
	dd_string about;
	if (!file_with(run, "about.md", "original", &about))
	{
		reset_flow();
		return;
	}
	rt_doc* original = open_doc(about, dd_string_cstr("unsaved"));
	if (original != NULL) txt_buffer_set_modified(rt_doc_buffer(original), true);
	rt_test_expect_true(run, rt_flow_show_generated(dd_string_cstr("# About")) == DD_OK,
	                    dd_string_cstr("the document is shown"));
	DD_EXPECT(rt_test_of(run), file_holds(run, about, dd_string_cstr("original")));
	DD_EXPECT(rt_test_of(run),
	          original != NULL && rt_docs_find(&rt_state()->docs, about) == original && rt_flow_any_modified());
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	rt_test_expect_true(run, doc != NULL && txt_buffer_is_read_only(rt_doc_buffer(doc)),
	                    dd_string_cstr("it is read-only"));
	rt_test_expect_true(run, doc != NULL && rt_doc_disk_time(doc) == 0,
	                    dd_string_cstr("it is never read from its file"));
	reset_flow();
}

static void should_save_an_untitled_document_to_a_path(rt_test_run* run)
{
	reset_flow();
	dd_string saved;
	if (!rt_test_file(run, dd_string_cstr("saved.txt"), &saved))
	{
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(ld_string_make(NULL, 0), dd_string_cstr("second"));
	rt_test_expect_true(run, doc != NULL, dd_string_cstr("the untitled document opens"));
	if (doc == NULL)
	{
		reset_flow();
		return;
	}
	txt_buffer_set_modified(rt_doc_buffer(doc), true);
	rt_test_expect_true(run, rt_flow_save_active(saved) == DD_OK, dd_string_cstr("the save succeeds"));
	rt_test_expect_true(run, file_holds(run, saved, dd_string_cstr("second")),
	                    dd_string_cstr("the file holds the text"));
	rt_test_expect_true(run, rt_path_compare(rt_doc_path(doc), saved) == 0,
	                    dd_string_cstr("the document takes the path"));
	rt_test_expect_true(run, !txt_buffer_is_modified(rt_doc_buffer(doc)), dd_string_cstr("and it is no longer edited"));
	reset_flow();
}

// A Save As to a new file lists the folder again, so the file joins the listing and the indexes built from it.
static void should_list_the_folder_again_after_save_as(rt_test_run* run)
{
	reset_flow();
	dd_string copy;
	if (!rt_test_file(run, dd_string_cstr("copy.txt"), &copy))
	{
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(ld_string_make(NULL, 0), dd_string_cstr("listed"));
	if (doc == NULL)
	{
		reset_flow();
		return;
	}
	rt_app* app = rt_state();
	const dd_string root = app->workspace.root;
	app->workspace.root = rt_path_parent(copy);
	const uint32_t before = app->jobs.generation[RT_JOB_DISK];
	rt_test_expect_true(run, rt_flow_save_active(copy) == DD_OK, dd_string_cstr("the save as succeeds"));
	rt_test_expect_true(run, app->jobs.generation[RT_JOB_DISK] != before,
	                    dd_string_cstr("a save as lists the folder again"));
	app->workspace.root = root;
	reset_flow();
}

// A new document takes the requested name beside the one shown when that name is free, and the next free one when it is not.
static void should_name_a_new_document_with_the_first_free_name(rt_test_run* run)
{
	reset_flow();
	dd_string about;
	if (!file_with(run, "about.md", "about", &about))
	{
		reset_flow();
		return;
	}
	rt_doc* shown = open_doc(about, dd_string_cstr("about"));
	if (!rt_test_expect_true(run, shown != NULL, dd_string_cstr("the document shown opens")))
	{
		reset_flow();
		return;
	}
	const dd_string folder = rt_path_parent(about);
	dd_string requested = {0};
	(void)rt_path_join(rt_test_arena(run), folder, dd_string_cstr("new-file.md"), &requested);
	rt_test_expect_true(run, rt_flow_new_document() == DD_OK, dd_string_cstr("the new document is made"));
	rt_doc* made = rt_docs_active(&rt_state()->docs);
	rt_test_expect_true(run, made != NULL && rt_path_compare(rt_doc_path(made), requested) == 0,
	                    dd_string_cstr("a free requested name is used as it is, beside the document shown"));

	dd_string second = {0};
	(void)rt_path_join(rt_test_arena(run), folder, dd_string_cstr("new-file-2.md"), &second);
	rt_test_expect_true(run, rt_flow_new_document() == DD_OK, dd_string_cstr("another new document is made"));
	made = rt_docs_active(&rt_state()->docs);
	rt_test_expect_true(run, made != NULL && rt_path_compare(rt_doc_path(made), second) == 0,
	                    dd_string_cstr("a name an open document holds gives the next free one"));
	reset_flow();

	dd_string taken;
	if (!file_with(run, "new-file.md", "on disk", &taken) || open_doc(about, dd_string_cstr("about")) == NULL)
	{
		reset_flow();
		return;
	}
	rt_test_expect_true(run, rt_flow_new_document() == DD_OK, dd_string_cstr("a new document beside a file is made"));
	made = rt_docs_active(&rt_state()->docs);
	rt_test_expect_true(run, made != NULL && rt_path_compare(rt_doc_path(made), second) == 0,
	                    dd_string_cstr("a name a file on disk holds gives the next free one"));
	reset_flow();
}

// A save as is checked before any edit: another open document's path, a folder, and a folder that is not there are refused, and a
// free path, or one in a folder that is there, is allowed. Nothing is changed by the check.
static void should_check_a_save_as_path_before_the_edit(rt_test_run* run)
{
	reset_flow();
	dd_string draft;
	dd_string other;
	if (!rt_test_file(run, dd_string_cstr("draft.txt"), &draft) ||
	    !rt_test_file(run, dd_string_cstr("other.txt"), &other))
	{
		reset_flow();
		return;
	}
	(void)open_doc(other, dd_string_cstr("other"));
	rt_doc* doc = open_doc(draft, dd_string_cstr("draft"));
	if (!rt_test_expect_true(run, doc != NULL, dd_string_cstr("the document opens")))
	{
		reset_flow();
		return;
	}
	const dd_string folder = rt_path_parent(draft);
	dd_string missing_folder = {0};
	dd_string free_path = {0};
	(void)rt_path_join(rt_test_arena(run), folder, dd_string_cstr("no-such-folder"), &missing_folder);
	(void)rt_path_join(rt_test_arena(run), folder, dd_string_cstr("fresh.txt"), &free_path);
	(void)rt_path_join(rt_test_arena(run), missing_folder, dd_string_cstr("x.txt"), &missing_folder);

	rt_test_expect_true(run, rt_flow_save_preflight(other) == DD_EXISTS,
	                    dd_string_cstr("another open document's path is refused"));
	rt_test_expect_true(run, rt_flow_save_preflight(folder) == DD_IS_DIRECTORY, dd_string_cstr("a folder is refused"));
	rt_test_expect_true(run, rt_flow_save_preflight(missing_folder) == DD_NOT_FOUND,
	                    dd_string_cstr("a file in a folder that is not there is refused"));
	rt_test_expect_true(run, rt_flow_save_preflight(free_path) == DD_OK,
	                    dd_string_cstr("a free path in a folder that is there is allowed"));
	txt_buffer_set_read_only(rt_doc_buffer(doc), true);
	rt_test_expect_true(run, rt_flow_save_preflight(free_path) == DD_ACCESS_DENIED,
	                    dd_string_cstr("a read-only document is refused before it is saved"));
	txt_buffer_set_read_only(rt_doc_buffer(doc), false);
	rt_test_expect_true(run, txt_buffer_is_modified(rt_doc_buffer(doc)) == false,
	                    dd_string_cstr("the check leaves the document as it was"));
	reset_flow();
}

static void should_keep_edits_when_the_question_cannot_be_shown(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!file_with(run, "reload.txt", "disk text\n", &path))
	{
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(path, dd_string_cstr("edited"));
	if (doc == NULL)
	{
		reset_flow();
		return;
	}
	txt_buffer_set_modified(rt_doc_buffer(doc), true);
	rt_doc_set_disk_time(doc, 2);
	hold_question();
	rt_test_expect_true(run, rt_flow_reload_active() == DD_LIMIT, dd_string_cstr("the question is not asked"));
	rt_test_expect_true(run, txt_buffer_is_modified(rt_doc_buffer(doc)), dd_string_cstr("the edits are kept"));
	rt_test_expect_equal_string(run, dd_string_cstr("edited"), txt_buffer_line(rt_doc_buffer(doc), 0),
	                            dd_string_cstr("the text is unchanged"));
	reset_flow();
}

static void should_not_overwrite_a_changed_file_when_the_question_cannot_be_shown(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!file_with(run, "changed.txt", "original", &path))
	{
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(path, dd_string_cstr("mine"));
	if (doc == NULL)
	{
		reset_flow();
		return;
	}
	txt_buffer_set_modified(rt_doc_buffer(doc), true);
	rt_doc_set_disk_time(doc, 1000);
	hold_question();
	rt_test_expect_true(run, rt_flow_save_active(path) == DD_LIMIT, dd_string_cstr("the question is not asked"));
	rt_test_expect_true(run, file_holds(run, path, dd_string_cstr("original")),
	                    dd_string_cstr("the file is unchanged"));
	reset_flow();
}

static void should_not_close_an_edited_document(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("edited.txt"), &path))
	{
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(path, dd_string_cstr("edits"));
	if (doc == NULL)
	{
		reset_flow();
		return;
	}
	txt_buffer_set_modified(rt_doc_buffer(doc), true);
	rt_test_expect_true(run, rt_flow_close(slot_of(doc)) == DD_ACCESS_DENIED,
	                    dd_string_cstr("its edits are asked about first"));
	rt_test_expect_true(run, rt_docs_find(&rt_state()->docs, path) == doc, dd_string_cstr("and it stays open"));
	reset_flow();
}

static void should_stop_save_all_and_close_on_external_edits(rt_test_run* run)
{
	reset_flow();
	dd_string safe;
	dd_string changed;
	if (file_with(run, "safe.txt", "unchanged", &safe) && file_with(run, "changed.txt", "external", &changed))
	{
		rt_doc* first = open_doc(safe, dd_string_cstr("first draft"));
		rt_doc* second = open_doc(changed, dd_string_cstr("second draft"));
		dd_test* t = rt_test_of(run);
		if (DD_EXPECT(t, first != NULL && second != NULL))
		{
			txt_buffer_set_modified(rt_doc_buffer(first), true);
			txt_buffer_set_modified(rt_doc_buffer(second), true);
			rt_doc_set_disk_time(second, 1000);

			DD_EXPECT(t, rt_flow_save_all() == DD_ACCESS_DENIED);
			DD_EXPECT(t, file_holds(run, safe, dd_string_cstr("unchanged")));
			DD_EXPECT(t, file_holds(run, changed, dd_string_cstr("external")));

			const bool closing = rt_state()->shell.closing;
			rt_state()->shell.closing = false;
			rt_state()->flow.pending = RT_AFTER_CLOSE;
			rt_flow_answer_save(RT_ANSWER_YES);
			DD_EXPECT(t, !rt_state()->shell.closing);
			rt_state()->shell.closing = closing;
			DD_EXPECT(t, rt_docs_find(&rt_state()->docs, changed) == second);
			DD_EXPECT(t, rt_flow_any_modified());
			DD_EXPECT(t, file_holds(run, changed, dd_string_cstr("external")));
		}
	}
	reset_flow();
}

static void should_save_every_edited_document_when_yes_is_answered(rt_test_run* run)
{
	reset_flow();
	if (!open_offscreen(run))
	{
		reset_flow();
		return;
	}
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("yes.txt"), &path))
	{
		close_offscreen();
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(path, dd_string_cstr("first"));
	if (doc == NULL)
	{
		close_offscreen();
		reset_flow();
		return;
	}
	(void)txt_buffer_set_text(rt_doc_buffer(doc), dd_string_cstr("second"));
	txt_buffer_set_modified(rt_doc_buffer(doc), true);
	rt_test_expect_true(run, rt_flow_request_save(RT_AFTER_NONE), dd_string_cstr("the question is asked"));
	rt_test_expect_true(run, rt_main_question_open(), dd_string_cstr("and the shell holds it"));
	rt_main_answer(RT_ANSWER_YES);
	rt_test_expect_true(run, file_holds(run, path, dd_string_cstr("second")), dd_string_cstr("the edits are saved"));
	rt_test_expect_true(run, !rt_flow_any_modified(), dd_string_cstr("and nothing is edited"));
	close_offscreen();
	reset_flow();
}

static void should_keep_the_edits_when_the_save_question_is_cancelled(rt_test_run* run)
{
	reset_flow();
	if (!open_offscreen(run))
	{
		reset_flow();
		return;
	}
	dd_string path;
	if (!file_with(run, "cancel.txt", "original\n", &path))
	{
		close_offscreen();
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(path, dd_string_cstr("original\n"));
	if (doc == NULL)
	{
		close_offscreen();
		reset_flow();
		return;
	}
	rt_test_expect_true(run, !rt_flow_request_save(RT_AFTER_NONE),
	                    dd_string_cstr("an unedited document is not asked about"));
	(void)txt_buffer_set_text(rt_doc_buffer(doc), dd_string_cstr("edited\n"));
	txt_buffer_set_modified(rt_doc_buffer(doc), true);
	rt_test_expect_true(run, rt_flow_request_save(RT_AFTER_NONE), dd_string_cstr("an edit is asked about"));
	rt_main_answer(RT_ANSWER_CANCEL);
	rt_test_expect_true(run, file_holds(run, path, dd_string_cstr("original\n")),
	                    dd_string_cstr("the file is unchanged"));
	rt_test_expect_true(run, rt_flow_any_modified(), dd_string_cstr("the edits are kept"));
	rt_test_expect_true(run, rt_flow_pending() == RT_AFTER_NONE, dd_string_cstr("and nothing goes on"));
	close_offscreen();
	reset_flow();
}

// ---- Zoom -------------------------------------------------------------------------------------------------------------

static void should_zoom_within_the_font_limits(rt_test_run* run)
{
	reset_flow();
	rt_test_expect_equal_i64(run, 100, rt_flow_zoom_percent(RT_ZOOM_TEXT), dd_string_cstr("the usual size is 100%"));
	rt_flow_zoom_step(RT_ZOOM_TEXT, 1);
	rt_test_expect_equal_i64(run, RT_FONT_TEXT_DEFAULT + RT_FONT_STEP, rt_state()->settings.text_size,
	                         dd_string_cstr("one step larger"));
	rt_test_expect_equal_i64(run, 108, rt_flow_zoom_percent(RT_ZOOM_TEXT), dd_string_cstr("as a percent of the usual"));
	for (int i = 0; i < 40; ++i) rt_flow_zoom_step(RT_ZOOM_TEXT, 1);
	rt_test_expect_equal_i64(run, RT_FONT_MAX, rt_state()->settings.text_size,
	                         dd_string_cstr("kept within the largest"));
	rt_test_expect_true(run, !rt_flow_zoom_can(RT_ZOOM_TEXT, 1), dd_string_cstr("no larger than the largest"));
	for (int i = 0; i < 80; ++i) rt_flow_zoom_step(RT_ZOOM_TEXT, -1);
	rt_test_expect_equal_i64(run, RT_FONT_MIN, rt_state()->settings.text_size,
	                         dd_string_cstr("kept within the smallest"));
	rt_test_expect_true(run, !rt_flow_zoom_can(RT_ZOOM_TEXT, -1), dd_string_cstr("no smaller than the smallest"));
	rt_flow_zoom_reset(RT_ZOOM_TEXT);
	rt_test_expect_equal_i64(run, RT_FONT_TEXT_DEFAULT, rt_state()->settings.text_size,
	                         dd_string_cstr("reset to the usual"));
	reset_flow();
}

static void should_switch_markdown_between_the_source_and_rendered_views(rt_test_run* run)
{
	reset_flow();
	const bool navigate = rt_state()->settings.navigate;
	const rt_doc* doc = open_doc(dd_string_cstr("notes.md"), dd_string_cstr("# Notes\n"));
	if (rt_test_expect_true(run, doc != NULL, dd_string_cstr("the Markdown document opens")))
	{
		rt_flow_set_navigating(true);
		rt_test_expect_true(run, rt_state()->settings.navigate && rt_state()->flow.mode.content == RT_VIEW_MARKDOWN,
		                    dd_string_cstr("Read shows the rendered Markdown"));
		rt_flow_set_navigating(false);
		rt_test_expect_true(run, !rt_state()->settings.navigate && rt_state()->flow.mode.content == RT_VIEW_EDIT_TEXT,
		                    dd_string_cstr("Edit returns to the source document"));
	}
	rt_flow_set_navigating(navigate);
	reset_flow();
}

static void should_track_back_and_forward_case(dd_test* t)
{
	rt_test_case(t, should_track_back_and_forward);
}
static void should_drop_forward_places_on_a_new_place_case(dd_test* t)
{
	rt_test_case(t, should_drop_forward_places_on_a_new_place);
}
static void should_not_repeat_the_same_place_case(dd_test* t)
{
	rt_test_case(t, should_not_repeat_the_same_place);
}
static void should_keep_only_the_newest_back_places_case(dd_test* t)
{
	rt_test_case(t, should_keep_only_the_newest_back_places);
}
static void should_keep_places_valid_as_the_text_is_compacted_case(dd_test* t)
{
	rt_test_case(t, should_keep_places_valid_as_the_text_is_compacted);
}
static void should_select_the_range_of_an_open_document_case(dd_test* t)
{
	rt_test_case(t, should_select_the_range_of_an_open_document);
}
static void should_say_a_missing_file_was_not_found_case(dd_test* t)
{
	rt_test_case(t, should_say_a_missing_file_was_not_found);
}
static void should_read_a_file_through_a_load_job_case(dd_test* t)
{
	rt_test_case(t, should_read_a_file_through_a_load_job);
}
static void should_read_each_of_two_overlapping_documents_case(dd_test* t)
{
	rt_test_case(t, should_read_each_of_two_overlapping_documents);
}
static void should_keep_gutter_ranges_from_a_disk_reload_case(dd_test* t)
{
	rt_test_case(t, should_keep_gutter_ranges_from_a_disk_reload);
}
static void should_keep_the_newest_read_of_a_document_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_newest_read_of_a_document);
}
static void should_keep_recent_files_most_recent_first_case(dd_test* t)
{
	rt_test_case(t, should_keep_recent_files_most_recent_first);
}
static void should_remember_recent_root_folders_most_recent_first_case(dd_test* t)
{
	rt_test_case(t, should_remember_recent_root_folders_most_recent_first);
}
static void should_restore_a_session_document_without_moving_the_root_case(dd_test* t)
{
	rt_test_case(t, should_restore_a_session_document_without_moving_the_root);
}
static void should_write_a_generated_document_read_only_case(dd_test* t)
{
	rt_test_case(t, should_write_a_generated_document_read_only);
}
static void should_save_an_untitled_document_to_a_path_case(dd_test* t)
{
	rt_test_case(t, should_save_an_untitled_document_to_a_path);
}

static void should_list_the_folder_again_after_save_as_case(dd_test* t)
{
	rt_test_case(t, should_list_the_folder_again_after_save_as);
}

static void should_name_a_new_document_with_the_first_free_name_case(dd_test* t)
{
	rt_test_case(t, should_name_a_new_document_with_the_first_free_name);
}

static void should_check_a_save_as_path_before_the_edit_case(dd_test* t)
{
	rt_test_case(t, should_check_a_save_as_path_before_the_edit);
}
static void should_keep_edits_when_the_question_cannot_be_shown_case(dd_test* t)
{
	rt_test_case(t, should_keep_edits_when_the_question_cannot_be_shown);
}
static void should_not_overwrite_a_changed_file_when_the_question_cannot_be_shown_case(dd_test* t)
{
	rt_test_case(t, should_not_overwrite_a_changed_file_when_the_question_cannot_be_shown);
}
static void should_stop_save_all_and_close_on_external_edits_case(dd_test* t)
{
	rt_test_case(t, should_stop_save_all_and_close_on_external_edits);
}
static void should_not_close_an_edited_document_case(dd_test* t)
{
	rt_test_case(t, should_not_close_an_edited_document);
}
static void should_save_every_edited_document_when_yes_is_answered_case(dd_test* t)
{
	rt_test_case(t, should_save_every_edited_document_when_yes_is_answered);
}
static void should_keep_the_edits_when_the_save_question_is_cancelled_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_edits_when_the_save_question_is_cancelled);
}
static void should_zoom_within_the_font_limits_case(dd_test* t)
{
	rt_test_case(t, should_zoom_within_the_font_limits);
}
static void delete_file(rt_test_run* run, const dd_string path)
{
	sys_transfer_result result;
	memset(&result, 0, sizeof result);
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_string paths[] = {path};
	(void)sys_delete_items(ld_view_string_make(paths, 1), SYS_DELETE_PERMANENT, NULL, rt_test_arena(run), &result,
	                       &error);
}

// A reload of a file that can no longer be read says so, and keeps the document's text.
static void should_say_when_a_reload_cannot_read_the_file(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!file_with(run, "vanished.txt", "kept text\n", &path))
	{
		reset_flow();
		return;
	}
	flow_jobs fj;
	if (!jobs_start(&fj, run))
	{
		reset_flow();
		return;
	}
	if (rt_test_expect_true(run, rt_flow_open_path(path, -1, -1) == DD_OK && drain_loads(&fj, 1),
	                        dd_string_cstr("the document is read")))
	{
		rt_doc* doc = rt_docs_active(&rt_state()->docs);
		delete_file(run, path);
		if (rt_test_expect_true(run, doc != NULL && rt_flow_reload_active() == DD_OK && drain_loads(&fj, 1),
		                        dd_string_cstr("the reload is handled")))
		{
			rt_test_expect_equal_string(run,
			                            dd_string_cstr(
											"Could not read vanished.txt from disk; the document was not changed."),
			                            rt_chrome_message(), dd_string_cstr("the failure is said"));
			rt_test_expect_equal_string(run, dd_string_cstr("kept text"), txt_buffer_line(rt_doc_buffer(doc), 0),
			                            dd_string_cstr("the text is kept"));
		}
	}
	jobs_stop(&fj);
	reset_flow();
}

// A document never saved has no file to read again: reloading it is refused, and nothing is read.
static void should_not_reload_a_document_that_was_never_saved(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("never-saved.txt"), &path))
	{
		reset_flow();
		return;
	}
	rt_doc* doc = open_doc(path, dd_string_cstr("draft"));
	if (doc == NULL)
	{
		reset_flow();
		return;
	}
	rt_test_expect_true(run, rt_flow_reload_active() == DD_INVALID_ARGUMENT, dd_string_cstr("the reload is refused"));
	rt_test_expect_equal_string(run, dd_string_cstr("draft"), txt_buffer_line(rt_doc_buffer(doc), 0),
	                            dd_string_cstr("the text is unchanged"));
	reset_flow();
}

// Types text over the whole of doc, as one edit.
static void type_over(rt_doc* doc, const dd_string text)
{
	txt_buffer* buffer = rt_doc_buffer(doc);
	txt_group group;
	txt_selection result;
	if (txt_group_begin(buffer, &group) != DD_OK) return;
	(void)txt_buffer_replace_text(&group, txt_buffer_all(buffer), text, &result);
	txt_group_end(&group);
}

static void should_guard_save_targets(rt_test_run* run)
{
	reset_flow();
	dd_test* t = rt_test_of(run);
	dd_string path, other;
	if (!rt_test_file(run, dd_string_cstr("draft.txt"), &path) ||
	    !rt_test_file(run, dd_string_cstr("other.txt"), &other))
		return;
	rt_doc* owner = open_doc(other, dd_string_cstr("other"));
	rt_doc* doc = open_doc(path, dd_string_cstr("initial"));
	if (DD_EXPECT(t, doc != NULL && owner != NULL))
	{
		type_over(doc, dd_string_cstr("saved"));
		DD_EXPECT(t, rt_flow_save_active(other) == DD_EXISTS);
		DD_EXPECT(t, rt_docs_find(&rt_state()->docs, other) == owner);
		DD_EXPECT_OK(t, rt_flow_save_active(path));
		txt_location at = {0};
		DD_EXPECT_OK(t, txt_buffer_undo(rt_doc_buffer(doc), &at));
		DD_EXPECT(t, rt_flow_any_modified());
		DD_EXPECT_OK(t, txt_buffer_redo(rt_doc_buffer(doc), &at));
		DD_EXPECT(t, !rt_flow_any_modified());
		type_over(doc, dd_string_cstr("mine"));
		sys_file_info info = {0};
		dd_error error = {0};
		if (file_with(run, "draft.txt", "other", &path) && DD_EXPECT_OK(t, sys_path_info(path, &info, &error)))
		{
			rt_doc_set_disk_time(doc, (uint64_t)info.modified);
			hold_question();
			DD_EXPECT(t, rt_flow_save_active(path) == DD_LIMIT);
			DD_EXPECT(t, rt_flow_save_all() == DD_ACCESS_DENIED);
			DD_EXPECT(t, file_holds(run, path, dd_string_cstr("other")));
			DD_EXPECT(t, rt_flow_any_modified());
		}
	}
	reset_flow();
	doc = open_doc(other, dd_string_cstr("mine"));
	if (DD_EXPECT(t, doc != NULL) && file_with(run, "other.txt", "external", &other))
	{
		txt_buffer_set_modified(rt_doc_buffer(doc), true);
		hold_question();
		DD_EXPECT(t, rt_flow_save_active(other) == DD_LIMIT);
		DD_EXPECT(t, rt_flow_save_all() == DD_ACCESS_DENIED);
		DD_EXPECT(t, file_holds(run, other, dd_string_cstr("external")));
		close_question();
		if (open_offscreen(run))
		{
			DD_EXPECT(t, rt_flow_save_active(other) == DD_ACCESS_DENIED);
			DD_EXPECT(t, rt_main_question_open());
			if (file_with(run, "other.txt", "changed again", &other))
			{
				rt_main_answer(RT_ANSWER_YES);
				DD_EXPECT(t, file_holds(run, other, dd_string_cstr("changed again")));
				DD_EXPECT(t, rt_flow_any_modified());
				DD_EXPECT(t, rt_flow_save_active(other) == DD_ACCESS_DENIED);
				rt_main_answer(RT_ANSWER_YES);
				DD_EXPECT(t, file_holds(run, other, dd_string_cstr("mine")));
				DD_EXPECT(t, !rt_flow_any_modified());
			}
			close_offscreen();
		}
	}
	reset_flow();
}

static void should_guard_save_targets_case(dd_test* t)
{
	rt_test_case(t, should_guard_save_targets);
}

static void should_keep_unsaved_changes_in_the_edit_margin(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	if (!file_with(run, "margin.txt", "before\nsame\n", &path) || !open_offscreen(run)) return;
	rt_app* app = rt_state();
	dd_test* t = rt_test_of(run);
	const bool navigate = app->settings.navigate;
	const bool markers = app->settings.diff_markers;
	flow_jobs fj;
	if (jobs_start(&fj, run))
	{
		rt_flow_set_navigating(false);
		app->settings.diff_markers = false;
		if (DD_EXPECT_OK(t, rt_flow_open_path(path, -1, -1)) && DD_EXPECT(t, drain_loads(&fj, 1)))
		{
			rt_doc* doc = rt_docs_active(&app->docs);
			type_over(doc, dd_string_cstr("after\nsame\nnew\n"));
			rt_changes_sync_document();
			rt_ticket ticket;
			const dd_block* result = NULL;
			while (!rt_job_take(&app->jobs, RT_JOB_CHANGES, &ticket, &result))
				if (!DD_EXPECT_OK(t, sys_event_wait(&fj.announced, RT_FLOW_TEST_WAIT_MS))) break;
			if (DD_EXPECT(t, result != NULL))
			{
				rt_changes_job_done(ticket, result);
				rt_docview_sync(RT_INVALID_DOCUMENT);
				const ui_document* source = &app->docview.view.code.document;
				if (DD_EXPECT(t, !rt_changes_shown() && source->range_count == 2))
				{
					for (int32_t i = 0; i < 2; ++i)
					{
						const ui_text_range range = source->ranges[i];
						DD_EXPECT(t, range.kind == UI_RANGE_CHANGED && range.from.y == i * 2 &&
						                 range.to.y == range.from.y && range.from.x == 0 && range.to.x == 0);
					}
				}
				rt_flow_set_navigating(true);
				rt_changes_sync_document();
				DD_EXPECT(t, rt_changes_shown());
				rt_flow_set_navigating(false);
				DD_EXPECT(t, !rt_changes_shown() && rt_changes_current() != NULL);
				type_over(doc, dd_string_cstr("before\nsame\n"));
				rt_changes_sync_document();
				DD_EXPECT(t, app->changes.timer && rt_changes_current() == NULL);
				rt_changes_timer();
				DD_EXPECT(t, !app->changes.timer && app->changes.generation != 0);
			}
		}
		jobs_stop(&fj);
	}
	close_offscreen();
	rt_changes_free();
	app->settings.navigate = navigate;
	app->settings.diff_markers = markers;
	reset_flow();
}

static void should_keep_unsaved_changes_in_the_edit_margin_case(dd_test* t)
{
	rt_test_case(t, should_keep_unsaved_changes_in_the_edit_margin);
}

static void should_refresh_equal_time_edits_without_losing_local_work(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	flow_jobs fj;
	if (!file_with(run, "refresh.txt", "before\n", &path) || !jobs_start(&fj, run)) return;
	dd_test* t = rt_test_of(run);
	if (DD_EXPECT_OK(t, rt_flow_open_path(path, -1, -1)) && DD_EXPECT(t, drain_loads(&fj, 1)))
	{
		rt_doc* doc = rt_docs_active(&rt_state()->docs);
		txt_buffer* buffer = rt_doc_buffer(doc);
		const uint64_t revision = txt_buffer_revision(buffer);
		const uint64_t original_time = rt_doc_disk_time(doc);
		rt_doc_set_disk_time(doc, original_time + 1);
		rt_flow_refresh_focused();
		DD_EXPECT(t, drain_loads(&fj, 1));
		DD_EXPECT_EQ_U64(t, revision, txt_buffer_revision(buffer));
		DD_EXPECT_EQ_U64(t, original_time, rt_doc_disk_time(doc));

		sys_file_info info = {0};
		dd_error error = {0};
		if (file_with(run, "refresh.txt", "before\r\n", &path) && DD_EXPECT_OK(t, sys_path_info(path, &info, &error)))
		{
			rt_doc_set_disk_time(doc, (uint64_t)info.modified);
			rt_flow_refresh_focused();
			DD_EXPECT(t, drain_loads(&fj, 1));
			DD_EXPECT(t, rt_doc_line_ending(doc) == RT_EOL_DOS);
		}
		if (file_with(run, "refresh.txt", "second\n", &path) && DD_EXPECT_OK(t, sys_path_info(path, &info, &error)))
		{
			rt_doc_set_disk_time(doc, (uint64_t)info.modified);
			rt_flow_refresh_focused();
			DD_EXPECT(t, drain_loads(&fj, 1));
			DD_EXPECT(t, dd_string_eq(txt_buffer_line(buffer, 0), dd_string_cstr("second")));
		}
		if (file_with(run, "refresh.txt", "latest\n", &path) && DD_EXPECT_OK(t, sys_path_info(path, &info, &error)))
		{
			rt_doc_set_disk_time(doc, (uint64_t)info.modified);
			rt_flow_refresh_focused();
			type_over(doc, dd_string_cstr("mine"));
			DD_EXPECT(t, drain_loads(&fj, 1));
			DD_EXPECT(t, txt_buffer_is_modified(buffer) &&
			                 dd_string_eq(txt_buffer_line(buffer, 0), dd_string_cstr("mine")));
			DD_EXPECT(t, rt_flow_save_all() == DD_ACCESS_DENIED);
			DD_EXPECT(t, file_holds(run, path, dd_string_cstr("latest\n")));
		}
		delete_file(run, path);
		rt_flow_refresh_focused();
		DD_EXPECT(t, rt_docs_active(&rt_state()->docs) == doc && txt_buffer_is_modified(buffer));
		DD_EXPECT(t, rt_chrome_message().len != 0);
	}
	jobs_stop(&fj);
	reset_flow();
}

static void should_drop_a_refresh_read_after_a_save(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	flow_jobs fj;
	if (!file_with(run, "refresh-save.txt", "before\n", &path) || !jobs_start(&fj, run)) return;
	dd_test* t = rt_test_of(run);
	if (DD_EXPECT_OK(t, rt_flow_open_path(path, -1, -1)) && DD_EXPECT(t, drain_loads(&fj, 1)))
	{
		rt_doc* doc = rt_docs_active(&rt_state()->docs);
		rt_flow_refresh_focused();
		rt_ticket ticket;
		const dd_block* result = NULL;
		while (!rt_job_take(&rt_state()->jobs, RT_JOB_LOAD, &ticket, &result))
		{
			if (!DD_EXPECT_OK(t, sys_event_wait(&fj.announced, RT_FLOW_TEST_WAIT_MS))) break;
		}
		if (DD_EXPECT(t, result != NULL))
		{
			type_over(doc, dd_string_cstr("saved"));
			DD_EXPECT_OK(t, rt_flow_save_all());
			rt_flow_job_done(ticket, result);
			DD_EXPECT(t, dd_string_eq(txt_buffer_line(rt_doc_buffer(doc), 0), dd_string_cstr("saved")));
			DD_EXPECT(t, !txt_buffer_is_modified(rt_doc_buffer(doc)));
		}
	}
	jobs_stop(&fj);
	reset_flow();
}

// F5's read replaces the one an open waits for: the line the open asked for is still where the reader goes.
static void should_keep_the_line_an_open_asked_for_when_a_refresh_replaces_its_read(rt_test_run* run)
{
	reset_flow();
	dd_string path;
	flow_jobs fj;
	if (!file_with(run, "refresh-place.txt", "a\nb\nc\nd\n", &path) || !jobs_start(&fj, run)) return;
	dd_test* t = rt_test_of(run);
	if (DD_EXPECT_OK(t, rt_flow_open_path(path, -1, -1)) && DD_EXPECT(t, drain_loads(&fj, 1)))
	{
		rt_doc* doc = rt_docs_active(&rt_state()->docs);
		(void)file_with(run, "refresh-place.txt", "a\nb\nc\nd\ne\n", &path);
		rt_doc_set_disk_time(doc, rt_doc_disk_time(doc) + 1);
		DD_EXPECT_OK(t, rt_flow_open_path(path, 2, 0));
		rt_flow_refresh_focused();
		DD_EXPECT(t, drain_loads(&fj, 2));
		DD_EXPECT_EQ_I64(t, 2, txt_buffer_cursor(rt_doc_buffer(doc)).y);
		DD_EXPECT_EQ_U64(t, 0, rt_state()->flow.place_key);
	}
	jobs_stop(&fj);
	reset_flow();
}

// The load strand's job that holds the strand until gate is set: the reads queued behind it wait with it.
static void hold_work(void* ctx, const rt_ticket ticket)
{
	(void)sys_event_wait(ctx, RT_FLOW_TEST_WAIT_MS);
	rt_job_deliver(&rt_state()->jobs, ticket, NULL);
}

// Edits a document, confirms a discard reload of it while a held read is ahead of it, and optionally edits it again before the
// read can run. Returns the document once both reads have arrived; the offscreen window and the scheduler are down by then.
static rt_doc* held_discard_reload(rt_test_run* run, const char* name, const bool edit_while_read)
{
	dd_string path;
	if (!file_with(run, name, "disk text\n", &path) || !open_offscreen(run)) return NULL;
	flow_jobs fj;
	if (!jobs_start(&fj, run))
	{
		close_offscreen();
		return NULL;
	}
	sys_event gate;
	dd_error se;
	memset(&se, 0, sizeof se);
	const bool gated = sys_event_init(&gate, false, false, &se) == DD_OK;
	rt_doc* doc = NULL;
	if (gated && rt_flow_open_path(path, -1, -1) == DD_OK && drain_loads(&fj, 1))
	{
		doc = rt_docs_active(&rt_state()->docs);
		type_over(doc, dd_string_cstr("mine"));
		const rt_ticket hold = rt_job_begin(&rt_state()->jobs, RT_JOB_LOAD);
		rt_test_expect_true(run, rt_job_run(&rt_state()->jobs, hold, hold_work, &gate) == DD_OK,
		                    dd_string_cstr("the held job is queued"));
		(void)rt_flow_reload_active();
		if (rt_main_question_open()) rt_main_answer(RT_ANSWER_YES);
		if (edit_while_read) type_over(doc, dd_string_cstr("newer"));
		sys_event_set(&gate);
		if (!drain_loads(&fj, 2)) doc = NULL;
	}
	if (gated) sys_event_destroy(&gate);
	jobs_stop(&fj);
	close_offscreen();
	return doc;
}

// A discard confirmed for the edits made before the read is not undone by the edits made while the read waits.
static void should_not_discard_edits_made_while_a_discard_reload_reads(rt_test_run* run)
{
	reset_flow();
	rt_doc* doc = held_discard_reload(run, "held-edited.txt", true);
	if (rt_test_expect_true(run, doc != NULL, dd_string_cstr("the discard reload is handled")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("newer"), txt_buffer_line(rt_doc_buffer(doc), 0),
		                            dd_string_cstr("the newer edits are kept"));
		rt_test_expect_true(run, txt_buffer_is_modified(rt_doc_buffer(doc)), dd_string_cstr("and still edited"));
		rt_test_expect_equal_string(
			run,
			dd_string_cstr(
				"Reload dropped: held-edited.txt was edited while it was read again, so its edits are kept."),
			rt_chrome_message(), dd_string_cstr("the dropped read is said"));
	}
	reset_flow();
}

// A discard confirmed with no edits since still reads the file again.
static void should_discard_edits_when_a_discard_reload_is_confirmed(rt_test_run* run)
{
	reset_flow();
	rt_doc* doc = held_discard_reload(run, "held-clean.txt", false);
	if (rt_test_expect_true(run, doc != NULL, dd_string_cstr("the discard reload is handled")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("disk text"), txt_buffer_line(rt_doc_buffer(doc), 0),
		                            dd_string_cstr("the file is read again"));
		rt_test_expect_true(run, !txt_buffer_is_modified(rt_doc_buffer(doc)), dd_string_cstr("and no longer edited"));
	}
	reset_flow();
}

static void should_select_opened_file_in_the_files_tree(rt_test_run* run)
{
	reset_flow();
	dd_string header;
	if (!rt_test_file(run, dd_string_cstr("inc/hdr.h"), &header))
	{
		reset_flow();
		return;
	}
	const dd_string sub = rt_path_parent(header);
	const dd_string root = rt_path_parent(sub);
	if (sys_dir_create_chain(sub, NULL) != DD_OK ||
	    !rt_test_write_file(run, header, dd_string_bytes(dd_string_cstr("int hdr(void);\n"))))
	{
		reset_flow();
		return;
	}
	const rt_workspace_entry entries[] = {
		{.path = DD_STR("inc"),
	     .name = DD_STR("inc"),
	     .repo = RT_WORKSPACE_NO_REPO,
	     .flags = RT_WORKSPACE_ENTRY_FOLDER,
	     .below = 1},
		{.path = DD_STR("inc/hdr.h"), .name = DD_STR("hdr.h"), .repo = RT_WORKSPACE_NO_REPO},
	};
	const dd_block* listing = NULL;
	(void)rt_flow_set_root(root);
	if (rt_test_expect_true(run, rt_workspace_pack_listing(entries, 2, &listing) == DD_OK && listing != NULL,
	                        dd_string_cstr("the test listing packs")))
	{
		rt_workspace_set_files(listing);
		rt_doc* doc = open_doc(header, dd_string_cstr("int hdr(void);\n"));
		if (rt_test_expect_true(run, doc != NULL, dd_string_cstr("the header activates")))
		{
			rt_test_expect_true(run, rt_tree_populate() == DD_OK && rt_tree_row_count() == 2,
			                    dd_string_cstr("activating a nested file expands its parent folder in Files"));
			rt_tree_row_view row;
			rt_test_expect_true(run,
			                    rt_tree_row_at(1, &row) && row.key == rt_state()->tree.cursor &&
			                        rt_path_compare(row.path, dd_string_cstr("inc/hdr.h")) == 0,
			                    dd_string_cstr("and moves the Files tree selection to the opened file"));
		}
	}
	rt_workspace_reset();
	reset_flow();
}

static void should_switch_markdown_between_the_source_and_rendered_views_case(dd_test* t)
{
	rt_test_case(t, should_switch_markdown_between_the_source_and_rendered_views);
}
static void should_say_when_a_reload_cannot_read_the_file_case(dd_test* t)
{
	rt_test_case(t, should_say_when_a_reload_cannot_read_the_file);
}
static void should_not_reload_a_document_that_was_never_saved_case(dd_test* t)
{
	rt_test_case(t, should_not_reload_a_document_that_was_never_saved);
}
static void should_select_opened_file_in_the_files_tree_case(dd_test* t)
{
	rt_test_case(t, should_select_opened_file_in_the_files_tree);
}
static void should_not_discard_edits_made_while_a_discard_reload_reads_case(dd_test* t)
{
	rt_test_case(t, should_not_discard_edits_made_while_a_discard_reload_reads);
}
static void should_discard_edits_when_a_discard_reload_is_confirmed_case(dd_test* t)
{
	rt_test_case(t, should_discard_edits_when_a_discard_reload_is_confirmed);
}
static void should_refresh_equal_time_edits_without_losing_local_work_case(dd_test* t)
{
	rt_test_case(t, should_refresh_equal_time_edits_without_losing_local_work);
}
static void should_keep_the_line_an_open_asked_for_when_a_refresh_replaces_its_read_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_line_an_open_asked_for_when_a_refresh_replaces_its_read);
}

static void should_drop_a_refresh_read_after_a_save_case(dd_test* t)
{
	rt_test_case(t, should_drop_a_refresh_read_after_a_save);
}

static const dd_test_case cases[] = {
	{"should_guard_save_targets", should_guard_save_targets_case},
	{"should_track_back_and_forward", should_track_back_and_forward_case},
	{"should_drop_forward_places_on_a_new_place", should_drop_forward_places_on_a_new_place_case},
	{"should_not_repeat_the_same_place", should_not_repeat_the_same_place_case},
	{"should_keep_only_the_newest_back_places", should_keep_only_the_newest_back_places_case},
	{"should_keep_places_valid_as_the_text_is_compacted", should_keep_places_valid_as_the_text_is_compacted_case},
	{"should_select_the_range_of_an_open_document", should_select_the_range_of_an_open_document_case},
	{"should_say_a_missing_file_was_not_found", should_say_a_missing_file_was_not_found_case},
	{"should_read_a_file_through_a_load_job", should_read_a_file_through_a_load_job_case},
	{"should_read_each_of_two_overlapping_documents", should_read_each_of_two_overlapping_documents_case},
	{"should_keep_gutter_ranges_from_a_disk_reload", should_keep_gutter_ranges_from_a_disk_reload_case},
	{"should_keep_unsaved_changes_in_the_edit_margin", should_keep_unsaved_changes_in_the_edit_margin_case},
	{"should_keep_the_newest_read_of_a_document", should_keep_the_newest_read_of_a_document_case},
	{"should_refresh_equal_time_edits_without_losing_local_work",
     should_refresh_equal_time_edits_without_losing_local_work_case},
	{"should_drop_a_refresh_read_after_a_save", should_drop_a_refresh_read_after_a_save_case},
	{"should_keep_the_line_an_open_asked_for_when_a_refresh_replaces_its_read",
	 should_keep_the_line_an_open_asked_for_when_a_refresh_replaces_its_read_case},
	{"should_keep_recent_files_most_recent_first", should_keep_recent_files_most_recent_first_case},
	{"should_remember_recent_root_folders_most_recent_first",
     should_remember_recent_root_folders_most_recent_first_case},
	{"should_restore_a_session_document_without_moving_the_root",
     should_restore_a_session_document_without_moving_the_root_case},
	{"should_write_a_generated_document_read_only", should_write_a_generated_document_read_only_case},
	{"should_save_an_untitled_document_to_a_path", should_save_an_untitled_document_to_a_path_case},
	{"should_list_the_folder_again_after_save_as", should_list_the_folder_again_after_save_as_case},
	{"should_name_a_new_document_with_the_first_free_name", should_name_a_new_document_with_the_first_free_name_case},
	{"should_check_a_save_as_path_before_the_edit", should_check_a_save_as_path_before_the_edit_case},
	{"should_keep_edits_when_the_question_cannot_be_shown", should_keep_edits_when_the_question_cannot_be_shown_case},
	{"should_not_overwrite_a_changed_file_when_the_question_cannot_be_shown",
     should_not_overwrite_a_changed_file_when_the_question_cannot_be_shown_case},
	{"should_stop_save_all_and_close_on_external_edits", should_stop_save_all_and_close_on_external_edits_case},
	{"should_not_close_an_edited_document", should_not_close_an_edited_document_case},
	{"should_save_every_edited_document_when_yes_is_answered",
     should_save_every_edited_document_when_yes_is_answered_case},
	{"should_keep_the_edits_when_the_save_question_is_cancelled",
     should_keep_the_edits_when_the_save_question_is_cancelled_case},
	{"should_zoom_within_the_font_limits", should_zoom_within_the_font_limits_case},
	{"should_switch_markdown_between_the_source_and_rendered_views",
     should_switch_markdown_between_the_source_and_rendered_views_case},
	{"should_say_when_a_reload_cannot_read_the_file", should_say_when_a_reload_cannot_read_the_file_case},
	{"should_not_reload_a_document_that_was_never_saved", should_not_reload_a_document_that_was_never_saved_case},
	{"should_not_discard_edits_made_while_a_discard_reload_reads",
     should_not_discard_edits_made_while_a_discard_reload_reads_case},
	{"should_discard_edits_when_a_discard_reload_is_confirmed",
     should_discard_edits_when_a_discard_reload_is_confirmed_case},
	{"should_select_opened_file_in_the_files_tree", should_select_opened_file_in_the_files_tree_case},
};

const dd_test_suite rt_flow_suite = {"flow", cases, sizeof cases / sizeof cases[0]};
