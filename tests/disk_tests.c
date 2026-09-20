// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The disk module's cases: the settle delay, open documents, the bounded reader, and applying a listing.

#include "rt_disk.h"

#include "rt_app.h"
#include "rt_path.h"
#include "rt_seams.h"
#include "rt_test_support.h"

#include <string.h>

static void should_settle_once_the_changes_are_quiet_for_the_delay(rt_test_run* run)
{
	const uint64_t changed = 1000;
	rt_test_expect_true(run, !rt_disk_settle_due(changed, changed + (uint64_t)RT_DISK_SETTLE_MS - 1),
	                    dd_string_cstr("a settle is not due before the delay"));
	rt_test_expect_true(run, rt_disk_settle_due(changed, changed + (uint64_t)RT_DISK_SETTLE_MS),
	                    dd_string_cstr("it is due once the delay has passed"));
	rt_test_expect_true(run, !rt_disk_settle_due(changed, 500),
	                    dd_string_cstr("a clock that ran back settles nothing"));
}

static void should_decide_each_open_document_by_its_file(rt_test_run* run)
{
	rt_disk_mark mark;
	memset(&mark, 0, sizeof mark);
	rt_disk_facts facts =
		{.gone = false, .found = true, .file_time = 200, .doc_time = 100, .modified = false, .active = true};

	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_RELOAD,
	                    dd_string_cstr("an unedited document whose file changed is read again"));

	facts.modified = true;
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_CONFLICT,
	                    dd_string_cstr("an edited document whose file changed keeps its edits and is said of"));
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_NONE,
	                    dd_string_cstr("the same change is said once"));
	facts.file_time = 300;
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_CONFLICT,
	                    dd_string_cstr("a further change is said again"));

	facts.file_time = facts.doc_time;
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_NONE && mark.conflict == 0,
	                    dd_string_cstr("when the file matches the document again nothing is said"));

	facts.found = false;
	facts.gone = true;
	facts.modified = false;
	facts.active = false;
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_CLOSE,
	                    dd_string_cstr("an unedited, inactive document whose file went is closed"));

	facts.active = true;
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_MISSING && mark.missing,
	                    dd_string_cstr("a shown document whose file went is kept, and said so once"));
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_NONE,
	                    dd_string_cstr("a missing file is not said again"));

	facts.gone = false;
	facts.found = false;
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_NONE,
	                    dd_string_cstr("a file that cannot be read now is left as it was"));
	facts.found = true;
	facts.file_time = facts.doc_time;
	rt_test_expect_true(run, rt_disk_decide(&facts, &mark) == RT_DISK_NONE && !mark.missing,
	                    dd_string_cstr("a file that is back clears the missing mark"));
}

static void should_read_a_file_whole_and_refuse_a_larger_one(rt_test_run* run)
{
	dd_string path;
	rt_test_expect_true(run, rt_test_file(run, dd_string_cstr("disk-read.txt"), &path),
	                    dd_string_cstr("a test file is named"));
	const char text[] = "hello world";
	rt_test_expect_true(run, rt_test_write_file(run, path, ld_view_u8_make((const uint8_t*)text, 11)),
	                    dd_string_cstr("the test file is written"));

	dd_arena* arena = rt_test_arena(run);
	dd_view_u8 bytes = ld_view_u8_make(NULL, 0);
	bool too_large = true;
	rt_test_expect_true(run, rt_disk_read_file(path, 1024, arena, &bytes, &too_large) == DD_OK && !too_large,
	                    dd_string_cstr("a file within the limit is read"));
	rt_test_expect_equal_size(run, 11, bytes.len, dd_string_cstr("all of it"));
	rt_test_expect_true(run, bytes.len == 11 && memcmp(bytes.p, text, 11) == 0, dd_string_cstr("and its bytes"));

	too_large = false;
	bytes = ld_view_u8_make(NULL, 0);
	rt_test_expect_true(run,
	                    rt_disk_read_file(path, 4, arena, &bytes, &too_large) == DD_OK && too_large && bytes.len == 0,
	                    dd_string_cstr("a file over the limit is refused, and nothing is read"));

	rt_test_expect_true(run,
	                    rt_disk_read_file(dd_string_cstr("no-such-folder\\no-such-file.txt"), 1024, arena, &bytes,
	                                      &too_large) == DD_NOT_FOUND,
	                    dd_string_cstr("a file that is not there answers not found"));
}

static dd_status quiet_post(void* ctx, uint64_t token, int64_t value)
{
	(void)ctx;
	(void)token;
	(void)value;
	return DD_OK;
}

static void check_index_collection(rt_test_run* run, uint64_t refuse)
{
	dd_test* t = rt_test_of(run);
	rt_app* app = rt_state();
	if (!rt_test_expect_true(run,
	                         !app->jobs.started && app->workspace.files == NULL && app->workspace.repo_count == 0 &&
	                             app->index.input == NULL && app->rindex.input == NULL,
	                         dd_string_cstr("the case starts without a workspace or jobs")))
		return;
	dd_string first = {0};
	static const uint8_t text[] = "int first;\n";
	const size_t size = sizeof text - 1;
	if (!rt_test_file(run, dd_string_cstr("first.c"), &first) ||
	    !rt_test_write_file(run, first, dd_view_u8_make(text, size)))
		return;

	rt_workspace_entry entries[2] = {{.path = DD_STR("first.c"), .name = DD_STR("first.c"), .size = size}};
	size_t count = refuse != 0 ? 1 : 0;
	if (refuse == 2)
	{
		// The first path fits; joining this path requires another chunk.
		dd_slice_u8 path = dd_arena_bytes(rt_test_arena(run), 64 * 1024);
		DD_EXPECT(t, path.p != NULL);
		if (path.p == NULL) return;
		memset(path.p, 'a', path.len);
		memcpy(path.p + path.len - 2, ".c", 2);
		entries[count++].path = dd_string_make(path.p, path.len);
	}
	const dd_block* listing = NULL;
	const dd_block* index = NULL;
	const dd_block* reverse = NULL;
	const rt_source source = {first, size};
	const rt_source_view sources = {&source, 1};
	rt_rindex_builder* builder = dd_arena_alloc(rt_test_arena(run), sizeof *builder, _Alignof(rt_rindex_builder));
	if (!DD_EXPECT(t, builder != NULL)) return;
	const bool packed = rt_workspace_pack_listing(entries, count, &listing) == DD_OK &&
	                    rt_index_scan(sources, NULL, &index) == DD_OK &&
	                    rt_rindex_build_in(builder, sources, NULL, &reverse) == DD_OK;
	rt_rindex_builder_free(builder);
	const bool started = packed && rt_jobs_start(&app->jobs, 1, NULL) == DD_OK;
	if (!rt_test_expect_true(run, started,
	                         dd_string_cstr("the catalog, two previous snapshots and scheduler are ready")))
	{
		rt_block_free(listing);
		rt_block_free(index);
		rt_block_free(reverse);
		return;
	}
	DD_EXPECT_EQ_U64(t, 1, rt_index_file_count_in(index));
	DD_EXPECT_EQ_U64(t, 1, rt_rindex_file_count_in(reverse));

	const rt_seams saved = *rt_seams_get();
	rt_seams seams = saved;
	seams.post = quiet_post;
	rt_seams_set(&seams);
	const dd_string root = app->workspace.root;
	const uint32_t invalid = app->flow.invalid;
	const uint32_t disk_table = app->disk.table_generation;
	const uint32_t files_version = app->workspace.files_version;
	const uint32_t search_content = app->search.content_generation;
	const uint32_t index_generation = app->index.generation;
	const uint32_t reverse_generation = app->rindex.generation;
	const uint32_t projects_generation = app->projects.generation;
	const uint32_t projects_started = app->projects.started;
	uint32_t job_generations[RT_JOB_COUNT];
	memcpy(job_generations, app->jobs.generation, sizeof job_generations);
	const uint32_t index_ticket = app->jobs.generation[RT_JOB_INDEX];
	const uint32_t reverse_ticket = app->jobs.generation[RT_JOB_REVERSE];
	app->workspace.root = rt_path_parent(first);
	app->disk.table_generation = app->workspace.generation;
	rt_input_init(&app->index.versions[0], index);
	rt_input_init(&app->rindex.versions[0], reverse);
	app->index.input = &app->index.versions[0];
	app->rindex.input = &app->rindex.versions[0];

	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_DISK);
	const uint64_t refused = t->tally.refused;
	dd_tally_refuse_nth(&t->tally, refuse);
	rt_disk_job_done(ticket, listing);
	DD_EXPECT(t, app->workspace.files == listing && app->workspace.files_version != files_version);
	DD_EXPECT(t, app->index.input == &app->index.versions[0] && app->index.input->block == index &&
	                 app->index.input->refs == 1);
	DD_EXPECT(t, app->rindex.input == &app->rindex.versions[0] && app->rindex.input->block == reverse &&
	                 app->rindex.input->refs == 1);
	if (refuse != 0)
	{
		DD_EXPECT_EQ_U64(t, index_ticket, app->jobs.generation[RT_JOB_INDEX]);
		DD_EXPECT_EQ_U64(t, reverse_ticket, app->jobs.generation[RT_JOB_REVERSE]);
	}
	else
	{
		const dd_block* index_input = app->index.jobs[0].input.block;
		const dd_block* reverse_input = app->rindex.jobs[0].input.block;
		DD_EXPECT(t, rt_job_running(&app->jobs, RT_JOB_INDEX) && index_input != NULL &&
		                 rt_index_sources_count(index_input) == 0);
		DD_EXPECT(t, rt_job_running(&app->jobs, RT_JOB_REVERSE) && reverse_input != NULL &&
		                 rt_index_sources_count(reverse_input) == 0);
	}

	rt_jobs_stop(&app->jobs);
	dd_tally_refuse_nth(&t->tally, 0);
	DD_EXPECT_EQ_U64(t, refuse == 0 ? 0 : 1, t->tally.refused - refused);
	rt_seams_set(&saved);
	if (app->workspace.files != listing) rt_block_free(listing);
	rt_workspace_set_files(NULL);
	rt_index_stop();
	rt_rindex_stop();
	app->index.building = false;
	app->rindex.building = false;
	app->index.generation = index_generation;
	app->rindex.generation = reverse_generation;
	app->projects.generation = projects_generation;
	app->projects.started = projects_started;
	memcpy(app->jobs.generation, job_generations, sizeof job_generations);
	app->workspace.root = root;
	app->workspace.files_version = files_version;
	app->disk.table_generation = disk_table;
	app->flow.invalid = invalid;
	app->search.content_generation = search_content;
}

static void source_array_refusal(rt_test_run* run)
{
	check_index_collection(run, 1);
}

static void path_join_refusal(rt_test_run* run)
{
	check_index_collection(run, 2);
}

static void genuine_empty_catalog(rt_test_run* run)
{
	check_index_collection(run, 0);
}

static void should_keep_indexes_when_the_source_array_is_refused(dd_test* t)
{
	rt_test_case(t, source_array_refusal);
}

static void should_keep_indexes_when_a_source_path_cannot_be_joined(dd_test* t)
{
	rt_test_case(t, path_join_refusal);
}

static void should_submit_a_genuinely_empty_index_catalog(dd_test* t)
{
	rt_test_case(t, genuine_empty_catalog);
}

static void should_settle_once_the_changes_are_quiet_for_the_delay_case(dd_test* t)
{
	rt_test_case(t, should_settle_once_the_changes_are_quiet_for_the_delay);
}

static void should_decide_each_open_document_by_its_file_case(dd_test* t)
{
	rt_test_case(t, should_decide_each_open_document_by_its_file);
}

static void should_read_a_file_whole_and_refuse_a_larger_one_case(dd_test* t)
{
	rt_test_case(t, should_read_a_file_whole_and_refuse_a_larger_one);
}

static const dd_test_case cases[] = {
	{"should_settle_once_the_changes_are_quiet_for_the_delay",
     should_settle_once_the_changes_are_quiet_for_the_delay_case},
	{"should_decide_each_open_document_by_its_file", should_decide_each_open_document_by_its_file_case},
	{"should_read_a_file_whole_and_refuse_a_larger_one", should_read_a_file_whole_and_refuse_a_larger_one_case},
	{"should_keep_indexes_when_the_source_array_is_refused", should_keep_indexes_when_the_source_array_is_refused},
	{"should_keep_indexes_when_a_source_path_cannot_be_joined",
     should_keep_indexes_when_a_source_path_cannot_be_joined},
	{"should_submit_a_genuinely_empty_index_catalog", should_submit_a_genuinely_empty_index_catalog},
};

const dd_test_suite rt_disk_suite = {"disk", cases, sizeof cases / sizeof cases[0]};
