// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The search module's cases: before any answer there are no results, and an empty query clears them; a query that extends
// the shown one reads every file again once the content changes or the answer was capped, a refused search is tried
// again, and the query's text stays the size of the texts in use. The cases that search run the job scheduler.

#include "rt_search.h"

#include "rt_app.h"
#include "rt_disk.h"
#include "rt_doc.h"
#include "rt_job.h"
#include "rt_seams.h"
#include "rt_test_support.h"
#include "rt_workspace.h"

#include "libdesktop/sys/sync.h"
#include "libdesktop/text/buffer.h"

#include <stdio.h>
#include <string.h>

#define RT_SEARCH_TEST_WAIT_MS 10000

static void reset_search(void)
{
	rt_search_state* ss = &rt_state()->search;
	if (ss->text_ready) dd_arena_free(&ss->text);
	if (ss->rows_ready) dd_arena_free(&ss->rows);
	rt_block_free(ss->hits);
	memset(ss, 0, sizeof *ss);
}

static void should_have_no_results_before_a_search_answers(rt_test_run* run)
{
	reset_search();
	rt_search_hit hit;
	rt_test_expect_equal_size(run, 0, rt_search_count(), dd_string_cstr("no hits before a search"));
	rt_test_expect_true(run, !rt_search_capped(), dd_string_cstr("the scan is not capped before it starts"));
	rt_test_expect_true(run, !rt_search_at(0, &hit), dd_string_cstr("there is no hit to read"));
	reset_search();
}

static void should_clear_the_results_when_the_query_is_empty(rt_test_run* run)
{
	reset_search();
	rt_test_expect_true(run, rt_search_request(ld_string_make(NULL, 0)) == DD_OK,
	                    dd_string_cstr("an empty query is accepted"));
	rt_test_expect_equal_size(run, 0, rt_search_count(), dd_string_cstr("the results are cleared"));
	rt_test_expect_true(run, !rt_state()->search.pending, dd_string_cstr("nothing is due for an empty query"));
	reset_search();
}

// ---- The job scheduler, for the cases that search ---------------------------------------------------------------------

typedef struct search_jobs
{
	rt_seams saved;
	rt_seams installed;
	sys_event announced;
} search_jobs;

static dd_status quiet_post(void* ctx, uint64_t token, int64_t value)
{
	(void)token;
	(void)value;
	sys_event_set(ctx);
	return DD_OK;
}

static bool jobs_start(search_jobs* sj, rt_test_run* run)
{
	memset(sj, 0, sizeof *sj);
	sj->saved = *rt_seams_get();
	sj->installed = sj->saved;
	sj->installed.ctx = &sj->announced;
	sj->installed.post = quiet_post;
	dd_error se;
	memset(&se, 0, sizeof se);
	if (sys_event_init(&sj->announced, false, false, &se) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the announcement does not start"));
		return false;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	if (rt_jobs_start(&rt_state()->jobs, 2, &error) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the scheduler does not start"));
		sys_event_destroy(&sj->announced);
		return false;
	}
	rt_seams_set(&sj->installed);
	return true;
}

static void jobs_stop(search_jobs* sj)
{
	rt_jobs_stop(&rt_state()->jobs);
	rt_seams_set(&sj->saved);
	sys_event_destroy(&sj->announced);
}

// Takes the answer of the search started last and shows it.
static bool take_answer(search_jobs* sj, rt_test_run* run)
{
	rt_ticket ticket;
	const dd_block* result = NULL;
	while (!rt_job_take(&rt_state()->jobs, RT_JOB_SEARCH, &ticket, &result))
	{
		if (!rt_test_expect_true(run, sys_event_wait(&sj->announced, RT_SEARCH_TEST_WAIT_MS) == DD_OK,
		                         dd_string_cstr("the search answers")))
		{
			return false;
		}
	}
	rt_search_job_done(ticket, result);
	return true;
}

// Searches for text as the debounce would once it is due, and shows the answer.
static bool search_now(search_jobs* sj, rt_test_run* run, const char* text)
{
	if (!rt_test_expect_true(run, rt_search_request(dd_string_cstr(text)) == DD_OK,
	                         dd_string_cstr("the query is taken")))
	{
		return false;
	}
	rt_state()->search.due_ms = 0;
	rt_search_timer();
	if (!rt_test_expect_true(run, !rt_state()->search.pending, dd_string_cstr("the search starts")))
	{
		return false;
	}
	return take_answer(sj, run);
}

// ---- The workspace the cases search -------------------------------------------------------------------------------------

// Writes text to the file name in the case's folder, and answers its path.
static bool write_file(rt_test_run* run, const char* name, const char* text, dd_string* path)
{
	if (!rt_test_file(run, dd_string_cstr(name), path)) return false;
	return rt_test_write_file(run, *path, dd_view_u8_make((const uint8_t*)text, strlen(text)));
}

// Makes the two files the listing: the workspace the search reads.
static bool list_files(rt_test_run* run, const dd_string first, const dd_string second)
{
	rt_workspace_entry entries[2];
	memset(entries, 0, sizeof entries);
	entries[0].path = first;
	entries[0].name = first;
	entries[0].repo = RT_WORKSPACE_NO_REPO;
	entries[1].path = second;
	entries[1].name = second;
	entries[1].repo = RT_WORKSPACE_NO_REPO;
	const dd_block* listing = NULL;
	if (!rt_test_expect_true(run, rt_workspace_pack_listing(entries, 2, &listing) == DD_OK,
	                         dd_string_cstr("the listing is packed")))
	{
		return false;
	}
	rt_workspace_set_files(listing);
	return true;
}

// Opens path as a document holding text, never read from its file.
static txt_buffer* open_document(rt_test_run* run, const dd_string path, const char* text)
{
	rt_doc* doc = NULL;
	if (!rt_test_expect_true(run, rt_doc_new(path, &doc) == DD_OK, dd_string_cstr("the document is made"))) return NULL;
	txt_buffer* buffer = rt_doc_buffer(doc);
	if (!rt_test_expect_true(run, txt_buffer_set_text(buffer, dd_string_cstr(text)) == DD_OK,
	                         dd_string_cstr("the document takes its text")))
	{
		rt_doc_free(doc);
		return NULL;
	}
	txt_buffer_set_modified(buffer, false);
	rt_doc_set_disk_time(doc, RT_DISK_TIME_FAILED);
	rt_doc_free(rt_docs_add(&rt_state()->docs, doc));
	return buffer;
}

// Closes the documents and forgets the listing, the search and the change the cases leave.
static void reset_workspace(const uint32_t invalid)
{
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
	rt_workspace_set_files(NULL);
	app->flow.invalid = invalid;
	reset_search();
}

static void should_search_past_a_capped_prefix(rt_test_run* run)
{
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	const size_t cap = 5000;
	const char line[] = "fo\n";
	const size_t line_bytes = sizeof line - 1;
	const dd_slice_u8 text = dd_arena_bytes(rt_test_arena(run), cap * line_bytes);
	if (!rt_test_expect_true(run, text.p != NULL, dd_string_cstr("the first file's text is made"))) return;
	for (size_t i = 0; i < cap; ++i)
	{
		memcpy(text.p + i * line_bytes, line, line_bytes);
	}
	dd_string first = {0};
	dd_string later = {0};
	search_jobs sj;
	if (rt_test_file(run, dd_string_cstr("first.txt"), &first) &&
	    rt_test_write_file(run, first, dd_view_u8_make(text.p, text.len)) &&
	    write_file(run, "later.txt", "foo\n", &later) && list_files(run, first, later) && jobs_start(&sj, run))
	{
		if (search_now(&sj, run, "fo"))
		{
			rt_search_hit hit;
			rt_test_expect_equal_size(run, cap, rt_search_count(), dd_string_cstr("the prefix stops at the cap"));
			rt_test_expect_true(run, rt_search_capped(), dd_string_cstr("the prefix answer is capped"));
			if (rt_test_expect_true(run, rt_search_at(cap - 1, &hit), dd_string_cstr("the last hit is present")))
			{
				rt_test_expect_equal_string(run, first, rt_search_file_path(hit.file),
				                            dd_string_cstr("the first file fills the answer"));
				rt_test_expect_equal_size(run, cap - 1, hit.line, dd_string_cstr("the first file's last line"));
			}
			rt_test_expect_true(run, !rt_search_at(cap, &hit), dd_string_cstr("no hit lies past the cap"));
			if (search_now(&sj, run, "foo"))
			{
				rt_test_expect_equal_size(run, 1, rt_search_count(),
				                          dd_string_cstr("the longer query finds the match beyond the cap"));
				if (rt_search_at(0, &hit))
				{
					rt_test_expect_equal_string(run, later, rt_search_file_path(hit.file),
					                            dd_string_cstr("the match is in the later file"));
				}
				rt_test_expect_true(run, !rt_search_capped(), dd_string_cstr("the longer answer is complete"));
			}
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

static void should_reuse_a_complete_current_prefix(rt_test_run* run)
{
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	dd_string first = {0};
	dd_string other = {0};
	search_jobs sj;
	if (write_file(run, "first.txt", "foo\n", &first) && write_file(run, "other.txt", "bar\n", &other) &&
	    list_files(run, first, other) && jobs_start(&sj, run))
	{
		if (search_now(&sj, run, "fo"))
		{
			rt_test_expect_equal_size(run, 1, rt_search_count(), dd_string_cstr("the prefix hits one file"));
			rt_test_expect_true(run, !rt_search_capped(), dd_string_cstr("the prefix answer is complete"));
			// Make an otherwise excluded file reveal a reread without reporting a change to the search.
			if (write_file(run, "other.txt", "foo\n", &other) && search_now(&sj, run, "foo"))
			{
				rt_search_hit hit;
				rt_test_expect_equal_size(run, 1, rt_search_count(),
				                          dd_string_cstr("only files in the complete prefix answer are read"));
				if (rt_search_at(0, &hit))
				{
					rt_test_expect_equal_string(run, first, rt_search_file_path(hit.file),
					                            dd_string_cstr("the prefix's file still matches"));
				}
			}
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

static void should_search_utf16_text(rt_test_run* run)
{
	static const uint8_t le[] = {0xFF, 0xFE, 'a', 0, '\r', 0, '\n', 0, 'x', 0, 0xE9, 0, 'f', 0, 'o', 0, 'o', 0};
	static const uint8_t be[] = {0xFE, 0xFF, 0, 'f', 0, 'o', 0, 'o', 0, '\n'};
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	dd_string first = {0};
	dd_string second = {0};
	search_jobs sj;
	if (rt_test_file(run, dd_string_cstr("little.rc"), &first) &&
	    rt_test_file(run, dd_string_cstr("large.rc"), &second) &&
	    rt_test_write_file(run, first, dd_view_u8_make(le, sizeof le)) &&
	    rt_test_write_file(run, second, dd_view_u8_make(be, sizeof be)) && list_files(run, first, second) &&
	    jobs_start(&sj, run))
	{
		if (search_now(&sj, run, "foo"))
		{
			rt_test_expect_equal_size(run, 2, rt_search_count(), dd_string_cstr("both byte orders are searched"));
			rt_search_hit hit;
			if (rt_search_at(0, &hit))
			{
				rt_test_expect_equal_size(run, 1, hit.line, dd_string_cstr("the line is counted in the decoded text"));
				rt_test_expect_equal_size(run, 3, hit.column, dd_string_cstr("the column is a UTF-8 byte"));
			}
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

static void should_search_an_edited_document_again_when_the_query_grows(rt_test_run* run)
{
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	dd_string hit = {0};
	dd_string edited = {0};
	search_jobs sj;
	if (write_file(run, "hit.txt", "foo\n", &hit) && write_file(run, "edited.txt", "bar\n", &edited) &&
	    list_files(run, hit, edited) && jobs_start(&sj, run))
	{
		txt_buffer* buffer = open_document(run, edited, "bar\n");
		if (buffer != NULL && search_now(&sj, run, "fo"))
		{
			rt_test_expect_equal_size(run, 1, rt_search_count(), dd_string_cstr("the shorter query hits one file"));
			// The edit makes the open document match a query the shown results narrow to
			if (rt_test_expect_true(run, txt_buffer_set_text(buffer, dd_string_cstr("food\n")) == DD_OK,
			                        dd_string_cstr("the document is edited")) &&
			    search_now(&sj, run, "foo"))
			{
				rt_test_expect_equal_size(run, 2, rt_search_count(),
				                          dd_string_cstr("the longer query reads the edited document again"));
			}
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

static void should_search_a_file_again_when_it_changes_on_disk(rt_test_run* run)
{
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	dd_string hit = {0};
	dd_string changed = {0};
	search_jobs sj;
	if (write_file(run, "hit.txt", "foo\n", &hit) && write_file(run, "changed.txt", "bar\n", &changed) &&
	    list_files(run, hit, changed) && jobs_start(&sj, run))
	{
		if (search_now(&sj, run, "fo"))
		{
			rt_test_expect_equal_size(run, 1, rt_search_count(), dd_string_cstr("the shorter query hits one file"));
			// A refresh invalidates the narrowed result set.
			if (write_file(run, "changed.txt", "food\n", &changed))
			{
				rt_search_note_changed();
				if (search_now(&sj, run, "foo"))
				{
					rt_test_expect_equal_size(run, 2, rt_search_count(),
					                          dd_string_cstr("the longer query reads the changed file again"));
				}
			}
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

static void should_drop_a_stale_answer_and_repeat_the_query(rt_test_run* run)
{
	reset_search();
	rt_app* app = rt_state();
	const uint32_t invalid = app->flow.invalid;
	dd_string first = {0};
	dd_string second = {0};
	search_jobs sj;
	if (write_file(run, "first.txt", "match\n", &first) && write_file(run, "second.txt", "other\n", &second) &&
	    list_files(run, first, second) && jobs_start(&sj, run))
	{
		dd_test* t = rt_test_of(run);
		DD_EXPECT_OK(t, rt_search_request(dd_string_cstr("match")));
		app->search.due_ms = 0;
		rt_search_timer();
		rt_search_note_changed();
		if (take_answer(&sj, run))
		{
			DD_EXPECT(t, app->search.pending && rt_search_count() == 0);
			if (write_file(run, "second.txt", "match\n", &second))
			{
				app->search.due_ms = 0;
				rt_search_timer();
				if (take_answer(&sj, run)) DD_EXPECT_EQ_U64(t, 2, rt_search_count());
			}
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

static void should_search_again_when_a_search_is_refused(rt_test_run* run)
{
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	dd_string hit = {0};
	dd_string other = {0};
	search_jobs sj;
	if (write_file(run, "hit.txt", "foo\n", &hit) && write_file(run, "other.txt", "bar\n", &other) &&
	    list_files(run, hit, other))
	{
		// The scheduler is not running, so the search due now is refused
		rt_test_expect_true(run, rt_search_request(dd_string_cstr("foo")) == DD_OK,
		                    dd_string_cstr("the query is taken"));
		rt_state()->search.due_ms = 0;
		rt_search_timer();
		rt_test_expect_true(run, rt_state()->search.pending, dd_string_cstr("the refused search is still due"));
		if (jobs_start(&sj, run))
		{
			rt_state()->search.due_ms = 0;
			rt_search_timer();
			if (rt_test_expect_true(run, !rt_state()->search.pending,
			                        dd_string_cstr("the search starts once it can")) &&
			    take_answer(&sj, run))
			{
				rt_test_expect_equal_size(run, 1, rt_search_count(), dd_string_cstr("the query is searched"));
			}
			jobs_stop(&sj);
		}
	}
	reset_workspace(invalid);
}

static void should_hold_no_more_text_however_long_the_box_is_typed_in(rt_test_run* run)
{
	reset_search();
	const dd_tally* tally = &rt_test_of(run)->tally;
	char text[32];
	rt_test_expect_true(run, rt_search_typed(dd_string_cstr("query 0")) == DD_OK,
	                    dd_string_cstr("the first text is taken"));
	const uint64_t first_count = tally->live_count;
	const uint64_t first_bytes = tally->live_bytes;
	dd_status status = DD_OK;
	for (int i = 1; i <= 50000 && status == DD_OK; ++i)
	{
		(void)snprintf(text, sizeof text, "query %d", i);
		status = rt_search_typed(dd_string_cstr(text));
	}
	rt_test_expect_true(run, status == DD_OK, dd_string_cstr("every text is taken"));
	rt_test_expect_equal_string(run, dd_string_cstr("query 50000"), rt_state()->search.query,
	                            dd_string_cstr("the box's text is the last typed"));
	// The arena holds the texts in use: one chunk, and a second only until the next text moves them to a new arena
	rt_test_expect_true(run, tally->live_count <= first_count + 1, dd_string_cstr("the texts take no more chunks"));
	rt_test_expect_true(run, tally->live_bytes <= first_bytes * 2, dd_string_cstr("the texts take no more bytes"));
	reset_search();
}

static void should_distinguish_text_word_and_refs_modes(rt_test_run* run)
{
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	dd_string code = {0};
	dd_string notes = {0};
	search_jobs sj;
	const char* c_text = "// alpha comment and \"alpha\" string\n"
						 "int alpha_extra = 1;\n"
						 "int alpha = 2;\n"
						 "int use_it(void) { return alpha + alpha_extra; }\n";
	if (write_file(run, "code.c", c_text, &code) && write_file(run, "notes.txt", "alpha in plain notes\n", &notes) &&
	    list_files(run, code, notes) && jobs_start(&sj, run))
	{
		if (rt_test_expect_true(run, rt_search_run(dd_string_cstr("alpha"), RT_SEARCH_TEXT, true) == DD_OK,
		                        dd_string_cstr("Text search starts")) &&
		    take_answer(&sj, run))
		{
			rt_test_expect_equal_size(run, 7, rt_search_count(),
			                          dd_string_cstr("Text matches comment, string, alpha_extra, alpha, and notes"));
		}
		if (rt_test_expect_true(run, rt_search_set_mode(RT_SEARCH_WORD) == DD_OK,
		                        dd_string_cstr("Word search starts")) &&
		    take_answer(&sj, run))
		{
			rt_test_expect_equal_size(run, 5, rt_search_count(),
			                          dd_string_cstr("Word skips alpha_extra while matching whole words everywhere"));
		}
		if (rt_test_expect_true(run, rt_search_set_mode(RT_SEARCH_REFS) == DD_OK,
		                        dd_string_cstr("Refs search starts")) &&
		    take_answer(&sj, run))
		{
			rt_test_expect_equal_size(run, 2, rt_search_count(),
			                          dd_string_cstr(
										  "Refs matches only C identifier tokens, skipping comments/strings/notes"));
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

// Enough files for several rounds of the pool's batches: the hits come in file order, on the lines their line ends give.
static void should_answer_many_files_in_order(rt_test_run* run)
{
	enum
	{
		FILES = 300
	};
	reset_search();
	const uint32_t invalid = rt_state()->flow.invalid;
	rt_workspace_entry* entries = dd_arena_array(rt_test_arena(run), FILES, sizeof *entries,
	                                             _Alignof(rt_workspace_entry));
	bool written = rt_test_expect_true(run, entries != NULL, dd_string_cstr("the entries are made"));
	for (size_t i = 0; i < FILES && written; ++i)
	{
		char name[32];
		snprintf(name, sizeof name, "many-%03zu.txt", i);
		memset(&entries[i], 0, sizeof entries[i]);
		written = write_file(run, name, i % 3 == 0 ? "a quiz\r\nqui\n\n  Quiz, QUIZ" : "qui z\n", &entries[i].path);
		entries[i].name = entries[i].path;
		entries[i].repo = RT_WORKSPACE_NO_REPO;
	}
	const dd_block* listing = NULL;
	search_jobs sj;
	if (written && rt_workspace_pack_listing(entries, FILES, &listing) == DD_OK && jobs_start(&sj, run))
	{
		rt_workspace_set_files(listing);
		if (search_now(&sj, run, "qUiz"))
		{
			static const uint32_t lines[] = {0, 3, 3};
			static const uint32_t columns[] = {2, 2, 8};
			rt_test_expect_equal_size(run, FILES, rt_search_count(), dd_string_cstr("three hits in every third file"));
			bool same = true;
			for (size_t i = 0; i < FILES && same; ++i)
			{
				rt_search_hit hit;
				same = rt_search_at(i, &hit) && hit.line == lines[i % 3] && hit.column == columns[i % 3] &&
				       dd_string_eq(rt_search_file_path(hit.file), entries[i / 3 * 3].path);
			}
			rt_test_expect_true(run, same, dd_string_cstr("the hits are in file, line and column order"));
		}
		jobs_stop(&sj);
	}
	reset_workspace(invalid);
}

static void should_answer_many_files_in_order_case(dd_test* t)
{
	rt_test_case(t, should_answer_many_files_in_order);
}

static void should_have_no_results_before_a_search_answers_case(dd_test* t)
{
	rt_test_case(t, should_have_no_results_before_a_search_answers);
}

static void should_clear_the_results_when_the_query_is_empty_case(dd_test* t)
{
	rt_test_case(t, should_clear_the_results_when_the_query_is_empty);
}

static void should_search_past_a_capped_prefix_case(dd_test* t)
{
	rt_test_case(t, should_search_past_a_capped_prefix);
}

static void should_reuse_a_complete_current_prefix_case(dd_test* t)
{
	rt_test_case(t, should_reuse_a_complete_current_prefix);
}

static void should_search_utf16_text_case(dd_test* t)
{
	rt_test_case(t, should_search_utf16_text);
}

static void should_search_an_edited_document_again_when_the_query_grows_case(dd_test* t)
{
	rt_test_case(t, should_search_an_edited_document_again_when_the_query_grows);
}

static void should_search_a_file_again_when_it_changes_on_disk_case(dd_test* t)
{
	rt_test_case(t, should_search_a_file_again_when_it_changes_on_disk);
}

static void should_search_again_when_a_search_is_refused_case(dd_test* t)
{
	rt_test_case(t, should_search_again_when_a_search_is_refused);
}

static void should_drop_a_stale_answer_and_repeat_the_query_case(dd_test* t)
{
	rt_test_case(t, should_drop_a_stale_answer_and_repeat_the_query);
}

static void should_hold_no_more_text_however_long_the_box_is_typed_in_case(dd_test* t)
{
	rt_test_case(t, should_hold_no_more_text_however_long_the_box_is_typed_in);
}

static void should_distinguish_text_word_and_refs_modes_case(dd_test* t)
{
	rt_test_case(t, should_distinguish_text_word_and_refs_modes);
}

static const dd_test_case cases[] = {
	{"should_have_no_results_before_a_search_answers", should_have_no_results_before_a_search_answers_case},
	{"should_clear_the_results_when_the_query_is_empty", should_clear_the_results_when_the_query_is_empty_case},
	{"should_search_past_a_capped_prefix", should_search_past_a_capped_prefix_case},
	{"should_reuse_a_complete_current_prefix", should_reuse_a_complete_current_prefix_case},
	{"should_search_utf16_text", should_search_utf16_text_case},
	{"should_search_an_edited_document_again_when_the_query_grows",
     should_search_an_edited_document_again_when_the_query_grows_case},
	{"should_search_a_file_again_when_it_changes_on_disk", should_search_a_file_again_when_it_changes_on_disk_case},
	{"should_drop_a_stale_answer_and_repeat_the_query", should_drop_a_stale_answer_and_repeat_the_query_case},
	{"should_search_again_when_a_search_is_refused", should_search_again_when_a_search_is_refused_case},
	{"should_hold_no_more_text_however_long_the_box_is_typed_in",
     should_hold_no_more_text_however_long_the_box_is_typed_in_case},
	{"should_answer_many_files_in_order", should_answer_many_files_in_order_case},
	{"should_distinguish_text_word_and_refs_modes", should_distinguish_text_word_and_refs_modes_case},
};

const dd_test_suite rt_search_suite = {"search", cases, sizeof cases / sizeof cases[0]};
