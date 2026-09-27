// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The tests of rt_main.c: the shell's questions, the job deliveries, the About text and the close decision.

#include "rt_main.h"

#include "rt_app.h"
#include "rt_flow.h"
#include "rt_test_support.h"
#include "rt_ui.h"

#include "libdesktop/platform.h"
#include "libdesktop/text/buffer.h"

#include <string.h>

typedef struct answer_record
{
	rt_answer answers[4];
	size_t count;
	bool open_during_answer;
	bool asked_next;
	struct answer_record* next;
} answer_record;

static void record_answer(void* ctx, const rt_answer answer)
{
	answer_record* record = ctx;
	record->open_during_answer = rt_main_question_open();
	if (record->count < 4) record->answers[record->count] = answer;
	++record->count;
	if (record->next != NULL)
	{
		record->asked_next = rt_main_ask(dd_string_cstr("Then?"), RT_ASK_OK, record_answer, record->next);
	}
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

typedef struct set_aside
{
	rt_docs docs;
	rt_after pending;
	bool full_screen;
} set_aside;

static void set_aside_state(set_aside* saved)
{
	rt_app* app = rt_state();
	saved->docs = app->docs;
	saved->pending = app->flow.pending;
	saved->full_screen = app->flow.full_screen;
	memset(&app->docs, 0, sizeof app->docs);
	app->docs.active = RT_RESIDENT_DOCUMENTS;
}

static void restore_state(const set_aside* saved)
{
	rt_app* app = rt_state();
	app->docs = saved->docs;
	app->flow.pending = saved->pending;
	app->flow.full_screen = saved->full_screen;
}

static rt_doc* open_modified(rt_test_run* run)
{
	dd_string path = dd_string_make(NULL, 0);
	if (!rt_test_file(run, dd_string_cstr("modified.md"), &path)) return NULL;
	rt_doc* doc = NULL;
	if (rt_doc_new(path, &doc) != DD_OK) return NULL;
	txt_buffer_set_modified(rt_doc_buffer(doc), true);
	rt_docs_add(&rt_state()->docs, doc);
	return doc;
}

static void close_document(rt_doc* doc)
{
	if (doc == NULL) return;
	rt_doc* removed = rt_docs_remove(&rt_state()->docs, doc);
	if (removed != NULL) rt_doc_free(removed);
}

static bool text_has(const dd_string text, const char* part)
{
	const size_t n = strlen(part);
	if (text.len < n) return false;
	for (size_t i = 0; i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, part, n) == 0) return true;
	}
	return false;
}

static void should_ask_one_question_at_a_time(rt_test_run* run)
{
	if (!open_offscreen(run)) return;
	answer_record record;
	memset(&record, 0, sizeof record);
	if (!rt_test_expect_true(run, rt_main_ask(dd_string_cstr("Save changes?"), RT_ASK_YES_NO, record_answer, &record),
	                         dd_string_cstr("the first question is asked")))
	{
		close_offscreen();
		return;
	}
	const bool second = rt_main_ask(dd_string_cstr("Again?"), RT_ASK_OK, record_answer, &record);
	rt_test_expect_true(run, !second, dd_string_cstr("a second question is refused while one is open"));
	rt_test_expect_true(run, rt_main_question_open(), dd_string_cstr("the first question stays open"));
	rt_main_answer(RT_ANSWER_NO);
	rt_test_expect_equal_size(run, 1, record.count, dd_string_cstr("only the first question is answered"));
	rt_test_expect_true(run, !rt_main_question_open(), dd_string_cstr("the answer closes the question"));
	close_offscreen();
}

static void should_answer_with_the_button_id(rt_test_run* run)
{
	if (!open_offscreen(run)) return;
	answer_record record;
	memset(&record, 0, sizeof record);
	if (!rt_test_expect_true(run, rt_main_ask(dd_string_cstr("Keep?"), RT_ASK_YES_NO_CANCEL, record_answer, &record),
	                         dd_string_cstr("the question is asked")))
	{
		close_offscreen();
		return;
	}
	rt_main_answer(RT_ANSWER_NO);
	rt_test_expect_equal_size(run, 1, record.count, dd_string_cstr("the answer reaches the continuation once"));
	rt_test_expect_true(run, record.answers[0] == RT_ANSWER_NO,
	                    dd_string_cstr("the continuation gets the button's id"));
	rt_main_answer(RT_ANSWER_YES);
	rt_test_expect_equal_size(run, 1, record.count,
	                          dd_string_cstr("an answer with no question open is given to none"));
	rt_test_expect_true(run, !rt_state()->address.open, dd_string_cstr("the keyboard does not go to the address box"));
	close_offscreen();
}

static void should_close_the_question_before_its_answer_runs(rt_test_run* run)
{
	if (!open_offscreen(run)) return;
	answer_record first;
	answer_record second;
	memset(&first, 0, sizeof first);
	memset(&second, 0, sizeof second);
	first.next = &second;
	if (!rt_test_expect_true(run, rt_main_ask(dd_string_cstr("First?"), RT_ASK_YES_NO, record_answer, &first),
	                         dd_string_cstr("the first question is asked")))
	{
		close_offscreen();
		return;
	}
	rt_main_answer(RT_ANSWER_YES);
	rt_test_expect_true(run, !first.open_during_answer, dd_string_cstr("the question is closed when its answer runs"));
	rt_test_expect_true(run, first.asked_next, dd_string_cstr("an answer may ask another question"));
	rt_test_expect_true(run, rt_main_question_open(), dd_string_cstr("the other question is open"));
	rt_main_answer(RT_ANSWER_OK);
	rt_test_expect_equal_size(run, 1, second.count,
	                          dd_string_cstr("the other question's answer reaches its continuation"));
	rt_test_expect_true(run, second.answers[0] == RT_ANSWER_OK, dd_string_cstr("the other answer is its button's id"));
	rt_test_expect_true(run, !rt_main_question_open(), dd_string_cstr("no question is left open"));
	close_offscreen();
}

static void should_copy_the_question_text(rt_test_run* run)
{
	if (!open_offscreen(run)) return;
	char buffer[16];
	memcpy(buffer, "Save this?", 10);
	const dd_string text = {(const uint8_t*)buffer, 10};
	answer_record record;
	memset(&record, 0, sizeof record);
	if (!rt_test_expect_true(run, rt_main_ask(text, RT_ASK_YES_NO, record_answer, &record),
	                         dd_string_cstr("the question is asked")))
	{
		close_offscreen();
		return;
	}
	memset(buffer, 'x', sizeof buffer);
	rt_test_expect_equal_string(run, dd_string_cstr("Save this?"),
	                            dd_string_cstr(rt_state()->shell.question.text_buffer),
	                            dd_string_cstr("the question keeps its own copy of its text"));
	rt_main_answer(RT_ANSWER_YES);
	close_offscreen();
}

static void should_ask_before_closing_a_modified_document(rt_test_run* run)
{
	if (!open_offscreen(run)) return;
	set_aside saved;
	set_aside_state(&saved);
	rt_doc* doc = open_modified(run);
	if (doc != NULL)
	{
		rt_state()->flow.full_screen = true;
		rt_test_expect_true(run, rt_flow_request_save(RT_AFTER_CLOSE),
		                    dd_string_cstr("closing a modified document asks the save question"));
		rt_test_expect_true(run, rt_main_question_open(), dd_string_cstr("the save question opens"));
		rt_main_answer(RT_ANSWER_CANCEL);
		rt_test_expect_true(run, !rt_main_question_open(), dd_string_cstr("the answer closes the question"));
		rt_test_expect_true(run, rt_state()->flow.full_screen, dd_string_cstr("Cancel keeps the window"));
	}
	if (rt_main_question_open()) rt_main_answer(RT_ANSWER_CANCEL);
	close_document(doc);
	restore_state(&saved);
	close_offscreen();
}

static void should_close_when_no_document_is_modified(rt_test_run* run)
{
	if (!open_offscreen(run)) return;
	set_aside saved;
	set_aside_state(&saved);
	rt_app* app = rt_state();
	const rt_settings before = app->settings;
	const bool started = app->flow.started;
	sys_settings* original = app->ini;
	const sys_settings_config config = {.max_entries = 512, .max_bytes = 65536};
	const dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), sys_settings_size(&config));
	sys_settings* ini = NULL;
	rt_test_expect_true(run, sys_settings_open_overlay(storage, &config, NULL, &ini) == DD_OK,
	                    dd_string_cstr("private settings"));
	app->ini = ini;
	app->flow.started = true;
	app->settings.inline_diff = false;
	app->docview.view.diff.split = 0.375f;
	rt_state()->flow.full_screen = true;
	rt_test_expect_true(run, !rt_flow_request_save(RT_AFTER_CLOSE),
	                    dd_string_cstr("no question is asked when nothing is modified"));
	rt_flow_run_after(RT_AFTER_CLOSE);
	rt_test_expect_true(run, !rt_state()->flow.full_screen, dd_string_cstr("the close runs and leaves full screen"));
	double split = 0;
	bool inline_diff = true;
	rt_test_expect_true(run, ini != NULL &&
	                         sys_settings_get_f64(ini, dd_string_cstr("Splitter"), dd_string_cstr("DiffRatio"), &split) &&
	                         split == 0.375 &&
	                         sys_settings_get_bool(ini, dd_string_cstr("View"), dd_string_cstr("InlineDiff"), &inline_diff) &&
	                         !inline_diff, dd_string_cstr("the layout is saved before the window disappears"));
	app->ini = original;
	app->flow.started = started;
	app->settings = before;
	restore_state(&saved);
	(void)pf_end();
}

static void should_close_when_the_save_question_answers_no(rt_test_run* run)
{
	if (!open_offscreen(run)) return;
	set_aside saved;
	set_aside_state(&saved);
	rt_doc* doc = open_modified(run);
	if (doc != NULL)
	{
		rt_state()->flow.full_screen = true;
		rt_test_expect_true(run, rt_flow_request_save(RT_AFTER_CLOSE),
		                    dd_string_cstr("closing a modified document asks the save question"));
		rt_test_expect_true(run, rt_main_question_open(), dd_string_cstr("the save question opens"));
		rt_main_answer(RT_ANSWER_NO);
		rt_test_expect_true(run, !rt_main_question_open(), dd_string_cstr("the answer closes the question"));
		rt_test_expect_true(run, !rt_state()->flow.full_screen, dd_string_cstr("No lets the close run"));
	}
	if (rt_main_question_open()) rt_main_answer(RT_ANSWER_CANCEL);
	close_document(doc);
	restore_state(&saved);
	(void)pf_end();
}

static void should_give_every_job_kind_a_module(rt_test_run* run)
{
	for (uint32_t kind = 0; kind < (uint32_t)RT_JOB_COUNT; ++kind)
	{
		if (!rt_test_expect_true(run, rt_main_job_done_of((rt_job_kind)kind) != NULL,
		                         dd_string_cstr("every job kind has the module that takes its results")))
		{
			return;
		}
	}
	rt_test_expect_true(run, rt_main_job_done_of(RT_JOB_COUNT) == NULL,
	                    dd_string_cstr("no job kind past the last has one"));
}

static void should_write_each_shortcut_as_its_keys(rt_test_run* run)
{
	dd_string text = dd_string_make(NULL, 0);
	if (!rt_test_expect_true(run, rt_main_about_text(rt_test_arena(run), &text) == DD_OK,
	                         dd_string_cstr("the About text is made")))
	{
		return;
	}
	const char head[] = "# Rethinkify\n\nVersion ";
	const char shortcuts[] = "\n## Keyboard Shortcuts\n\n- **";
	const char chord[] = "- **ctrl+K ctrl+O** ";
	const char tail[] = "\n\n*Hold Shift with navigation keys to extend selection.*\n";
	rt_test_expect_true(run, text.len >= strlen(head) && memcmp(text.p, head, strlen(head)) == 0,
	                    dd_string_cstr("the About text opens with its name and version"));
	rt_test_expect_true(run, text_has(text, shortcuts), dd_string_cstr("the shortcuts follow their heading"));
	rt_test_expect_true(run, text_has(text, chord), dd_string_cstr("a chord is written as its two keys"));
	rt_test_expect_true(run, text_has(text, "- **ctrl+K ctrl+O** Open Folder\n"),
	                    dd_string_cstr("a shortcut is followed by its command's name, without the menu's marks"));
	rt_test_expect_true(run, text_has(text, "- **alt+left** Back\n"),
	                    dd_string_cstr("a key the system does not name is left out"));
	rt_test_expect_true(
		run, text.len >= strlen(tail) && memcmp(text.p + text.len - strlen(tail), tail, strlen(tail)) == 0,
		dd_string_cstr("the About text ends with its note on Shift"));
}

// Stopping frees what the modules hold once the jobs have stopped: here a document and the place it was left, a search,
// the listing and the tree's rows, the address box, a find of references and a version of the index. The test's tally
// finds whatever is left. The shell is stopped for good, so this case runs last.
static void should_free_what_the_modules_hold_when_it_stops(rt_test_run* run)
{
	rt_app* app = rt_state();
	rt_source source = {0};
	const dd_string code = dd_string_cstr("void held() {}\n");
	if (!rt_test_file(run, dd_string_cstr("held.cpp"), &source.path) ||
	    !rt_test_write_file(run, source.path, dd_string_bytes(code)))
	{
		return;
	}
	source.size = code.len;

	rt_doc* doc = NULL;
	if (!rt_test_expect_true(run, rt_doc_new(source.path, &doc) == DD_OK, dd_string_cstr("a document opens"))) return;
	rt_doc_free(rt_docs_add(&app->docs, doc));
	for (size_t slot = 0; slot < RT_RESIDENT_DOCUMENTS; ++slot)
	{
		if (app->docs.slot[slot] == doc) rt_flow_activate(slot);
	}
	rt_flow_record();
	rt_test_expect_true(run, rt_flow_can_back(), dd_string_cstr("the flow keeps the place"));

	rt_test_expect_true(run, rt_search_request(dd_string_cstr("held")) == DD_OK,
	                    dd_string_cstr("the search keeps its query"));

	const rt_workspace_entry entries[] = {
		{.path = DD_STR("held.cpp"), .name = DD_STR("held.cpp"), .repo = RT_WORKSPACE_NO_REPO},
	};
	const dd_block* listing = NULL;
	if (rt_test_expect_true(run, rt_workspace_pack_listing(entries, 1, &listing) == DD_OK && listing != NULL,
	                        dd_string_cstr("the listing packs")))
	{
		rt_workspace_set_files(listing);
	}
	rt_test_expect_true(run, rt_tree_populate() == DD_OK && rt_tree_row_count() == 1,
	                    dd_string_cstr("the tree has the file's row"));

	rt_address_open(RT_PREFIX_COMMAND);
	rt_test_expect_equal_string(run, dd_string_cstr(">"), app->address.text, dd_string_cstr("the address box is open"));

	rt_test_expect_true(run, rt_refs_find(dd_string_cstr("held")) == DD_OK, dd_string_cstr("references are found"));

	const dd_block* index = NULL;
	if (rt_test_expect_true(run, rt_index_scan((rt_source_view){&source, 1}, NULL, &index) == DD_OK && index != NULL,
	                        dd_string_cstr("the index is built")))
	{
		rt_input* version = &app->index.versions[0];
		if (rt_test_expect_true(run, app->index.input == NULL && rt_input_is_free(version),
		                        dd_string_cstr("no index has landed before")))
		{
			rt_input_init(version, index);
			app->index.input = version;
		}
		else
		{
			rt_block_free(index);
		}
		rt_test_expect_true(run, rt_index_file_count() == 1, dd_string_cstr("the index holds the file"));
	}

	rt_stop(NULL);
	rt_test_expect_true(run, app->docs.count == 0 && app->index.input == NULL && rt_search_count() == 0 &&
	                             rt_workspace_files() == NULL && app->address.text.len == 0,
	                    dd_string_cstr("each state is left empty"));
}

static void should_ask_one_question_at_a_time_case(dd_test* t) { rt_test_case(t, should_ask_one_question_at_a_time); }
static void should_answer_with_the_button_id_case(dd_test* t) { rt_test_case(t, should_answer_with_the_button_id); }
static void should_close_the_question_before_its_answer_runs_case(dd_test* t) { rt_test_case(t, should_close_the_question_before_its_answer_runs); }
static void should_copy_the_question_text_case(dd_test* t) { rt_test_case(t, should_copy_the_question_text); }
static void should_ask_before_closing_a_modified_document_case(dd_test* t) { rt_test_case(t, should_ask_before_closing_a_modified_document); }
static void should_close_when_no_document_is_modified_case(dd_test* t) { rt_test_case(t, should_close_when_no_document_is_modified); }
static void should_close_when_the_save_question_answers_no_case(dd_test* t) { rt_test_case(t, should_close_when_the_save_question_answers_no); }
static void should_give_every_job_kind_a_module_case(dd_test* t) { rt_test_case(t, should_give_every_job_kind_a_module); }
static void should_write_each_shortcut_as_its_keys_case(dd_test* t) { rt_test_case(t, should_write_each_shortcut_as_its_keys); }
static void should_free_what_the_modules_hold_when_it_stops_case(dd_test* t) { rt_test_case(t, should_free_what_the_modules_hold_when_it_stops); }

static const dd_test_case cases[] = {
	{"should_ask_one_question_at_a_time", should_ask_one_question_at_a_time_case},
	{"should_answer_with_the_button_id", should_answer_with_the_button_id_case},
	{"should_close_the_question_before_its_answer_runs", should_close_the_question_before_its_answer_runs_case},
	{"should_copy_the_question_text", should_copy_the_question_text_case},
	{"should_ask_before_closing_a_modified_document", should_ask_before_closing_a_modified_document_case},
	{"should_close_when_no_document_is_modified", should_close_when_no_document_is_modified_case},
	{"should_close_when_the_save_question_answers_no", should_close_when_the_save_question_answers_no_case},
	{"should_give_every_job_kind_a_module", should_give_every_job_kind_a_module_case},
	{"should_write_each_shortcut_as_its_keys", should_write_each_shortcut_as_its_keys_case},
	// Stops the shell: last.
	{"should_free_what_the_modules_hold_when_it_stops", should_free_what_the_modules_hold_when_it_stops_case},
};

const dd_test_suite rt_main_suite = {"main", cases, sizeof cases / sizeof cases[0]};
