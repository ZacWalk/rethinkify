// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The job protocol's cases on the real scheduler: tickets, the mailbox, stale results, the strand's queue limit, and a
// pool dispatch made from a job's thread. Announcements go to a fake post seam, not a window.

#include "rt_job.h"

#include "rt_seams.h"
#include "rt_sys.h"
#include "rt_test_support.h"
#include "rt_util.h"

#include "libdesktop/sys/pool.h"
#include "libdesktop/sys/sync.h"

#include <string.h>

#define RT_TEST_WAIT_MS 10000

typedef struct probe
{
	rt_jobs* jobs;
	sys_event announced;
	sys_event started;
	sys_event release;
	sys_mutex lock;
	uint32_t count;
	uint32_t tasks;
	rt_job_kind last_kind;
} probe;

static dd_status fake_post(void* ctx, uint64_t token, int64_t value)
{
	(void)token;
	probe* p = ctx;
	sys_mutex_lock_exclusive(&p->lock);
	++p->count;
	p->last_kind = (rt_job_kind)value;
	sys_mutex_unlock_exclusive(&p->lock);
	sys_event_set(&p->announced);
	return DD_OK;
}

static void layout_word(dd_packer* p, const void* draft)
{
	const uint32_t* value = draft;
	dd_pack_space(p, sizeof(dd_block), 8);
	dd_pack_bytes(p, ld_view_u8_make((const uint8_t*)value, sizeof *value));
}

static const dd_block* word_result(const uint32_t value)
{
	return rt_pack(layout_word, &value, 0x4A4F4252, 1);
}

static uint32_t word_of(const dd_block* result)
{
	uint32_t value = 0;
	const dd_view_u8 bytes = dd_block_bytes(result, (dd_ref){(uint32_t)sizeof(dd_block), 4});
	if (bytes.len == sizeof value) memcpy(&value, bytes.p, sizeof value);
	return value;
}

typedef struct fixture
{
	rt_seams saved;
	rt_seams installed;
	rt_jobs jobs;
	probe p;
} fixture;

static bool fixture_start(fixture* f, rt_test_run* run)
{
	memset(f, 0, sizeof *f);
	f->saved = *rt_seams_get();
	f->installed = f->saved;
	f->installed.ctx = &f->p;
	f->installed.post = fake_post;
	f->p.jobs = &f->jobs;
	dd_error se;
	if (sys_event_init(&f->p.announced, false, false, &se) != DD_OK ||
	    sys_event_init(&f->p.started, false, false, &se) != DD_OK ||
	    sys_event_init(&f->p.release, false, false, &se) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the probe's events do not start"));
		return false;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	if (rt_jobs_start(&f->jobs, 2, &error) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the scheduler does not start"));
		return false;
	}
	rt_seams_set(&f->installed);
	return true;
}

static void fixture_stop(fixture* f)
{
	rt_jobs_stop(&f->jobs);
	rt_seams_set(&f->saved);
	sys_event_destroy(&f->p.announced);
	sys_event_destroy(&f->p.started);
	sys_event_destroy(&f->p.release);
}

static bool wait_for_announcements(probe* p, uint32_t want)
{
	for (;;)
	{
		sys_mutex_lock_exclusive(&p->lock);
		const uint32_t have = p->count;
		sys_mutex_unlock_exclusive(&p->lock);
		if (have >= want) return true;
		if (sys_event_wait(&p->announced, RT_TEST_WAIT_MS) != DD_OK) return false;
	}
}

static void deliver_word_work(void* ctx, rt_ticket ticket)
{
	rt_job_deliver(ctx, ticket, word_result((uint32_t)ticket.generation * 10));
}

static void should_run_a_job_and_take_its_result_with_its_ticket(rt_test_run* run)
{
	static fixture f;
	if (!fixture_start(&f, run)) return;
	const rt_ticket ticket = rt_job_begin(&f.jobs, RT_JOB_INDEX);
	rt_test_expect_true(run, rt_job_running(&f.jobs, RT_JOB_INDEX), dd_string_cstr("running once begun"));
	dd_status queued = rt_job_run(&f.jobs, ticket, deliver_word_work, &f.jobs);
	rt_test_expect_true(run, queued == DD_OK, dd_string_cstr("the job queued"));
	if (queued == DD_OK)
	{
		rt_test_expect_true(run, wait_for_announcements(&f.p, 1), dd_string_cstr("the announcement"));
	}
	rt_ticket taken;
	const dd_block* result = NULL;
	rt_test_expect_true(run, rt_job_take(&f.jobs, RT_JOB_INDEX, &taken, &result), dd_string_cstr("a result waits"));
	rt_test_expect_equal_i64(run, (int64_t)ticket.generation, (int64_t)taken.generation,
	                         dd_string_cstr("the ticket it came with"));
	rt_test_expect_true(run, rt_job_is_current(&f.jobs, taken), dd_string_cstr("the newest ticket is current"));
	rt_test_expect_equal_i64(run, (int64_t)ticket.generation * 10, (int64_t)word_of(result),
	                         dd_string_cstr("the result"));
	rt_test_expect_true(run, !rt_job_running(&f.jobs, RT_JOB_INDEX),
	                    dd_string_cstr("taking the current result ends the run"));
	rt_block_free(result);
	fixture_stop(&f);
}

typedef struct input_job
{
	rt_jobs* jobs;
	const rt_input* input;
} input_job;

static void doubling_work(void* ctx, rt_ticket ticket)
{
	const input_job* job = ctx;
	rt_job_deliver(job->jobs, ticket, word_result(2 * word_of(job->input->block)));
}

static uint32_t take_all(rt_jobs* jobs, const rt_job_kind kind)
{
	uint32_t count = 0;
	rt_ticket ticket;
	const dd_block* result = NULL;
	while (rt_job_take(jobs, kind, &ticket, &result))
	{
		++count;
		rt_block_free(result);
	}
	return count;
}

static void should_take_overtaken_results_oldest_first(rt_test_run* run)
{
	static fixture f;
	static rt_input older_input;
	static rt_input newer_input;
	static input_job older_job;
	static input_job newer_job;
	if (!fixture_start(&f, run)) return;
	rt_input_init(&older_input, word_result(1));
	rt_input_init(&newer_input, word_result(2));
	older_job = (input_job){&f.jobs, &older_input};
	newer_job = (input_job){&f.jobs, &newer_input};
	const rt_ticket older = rt_job_begin(&f.jobs, RT_JOB_SEARCH);
	const rt_ticket newer = rt_job_begin(&f.jobs, RT_JOB_SEARCH);
	rt_test_expect_true(run, rt_job_run_input(&f.jobs, older, &older_input, doubling_work, &older_job) == DD_OK,
	                    dd_string_cstr("the older job queued"));
	rt_test_expect_true(run, rt_job_run_input(&f.jobs, newer, &newer_input, doubling_work, &newer_job) == DD_OK,
	                    dd_string_cstr("the newer job queued"));
	rt_test_expect_true(run, wait_for_announcements(&f.p, 2), dd_string_cstr("both announcements"));

	rt_ticket taken;
	const dd_block* result = NULL;
	rt_test_expect_true(run, rt_job_take(&f.jobs, RT_JOB_SEARCH, &taken, &result),
	                    dd_string_cstr("the older result waits"));
	rt_test_expect_true(run, taken.generation == older.generation && !rt_job_is_current(&f.jobs, taken),
	                    dd_string_cstr("the older result comes first, and it is stale"));
	rt_test_expect_equal_i64(run, 2, (int64_t)word_of(result), dd_string_cstr("the older result's value"));
	rt_test_expect_equal_i64(run, 0, older_input.refs, dd_string_cstr("the take released the older job's input"));
	rt_test_expect_true(run, rt_job_running(&f.jobs, RT_JOB_SEARCH),
	                    dd_string_cstr("a stale result does not end the run"));
	rt_block_free(result);

	rt_test_expect_true(run, rt_job_take(&f.jobs, RT_JOB_SEARCH, &taken, &result),
	                    dd_string_cstr("the newer result waits"));
	rt_test_expect_true(run, taken.generation == newer.generation && rt_job_is_current(&f.jobs, taken),
	                    dd_string_cstr("the newer result is current"));
	rt_test_expect_equal_i64(run, 4, (int64_t)word_of(result), dd_string_cstr("the newer result's value"));
	rt_test_expect_equal_i64(run, 0, newer_input.refs, dd_string_cstr("the take released the newer job's input"));
	rt_block_free(result);
	rt_test_expect_true(run, !rt_job_running(&f.jobs, RT_JOB_SEARCH),
	                    dd_string_cstr("taking the current result ends the run"));
	rt_test_expect_true(run, !rt_job_take(&f.jobs, RT_JOB_SEARCH, &taken, &result),
	                    dd_string_cstr("nothing else waits"));
	fixture_stop(&f);
}

static void block_work(void* ctx, rt_ticket ticket)
{
	probe* p = ctx;
	sys_event_set(&p->started);
	sys_event_wait(&p->release, RT_TEST_WAIT_MS);
	rt_job_deliver(p->jobs, ticket, NULL);
}

static void empty_work(void* ctx, rt_ticket ticket)
{
	rt_job_deliver(ctx, ticket, NULL);
}

static void should_refuse_a_job_past_the_queue_limit(rt_test_run* run)
{
	static fixture f;
	if (!fixture_start(&f, run)) return;
	const rt_ticket blocker = rt_job_begin(&f.jobs, RT_JOB_REVIEW);
	rt_test_expect_true(run, rt_job_run(&f.jobs, blocker, block_work, &f.p) == DD_OK,
	                    dd_string_cstr("the blocker queued"));
	sys_event_wait(&f.p.started, RT_TEST_WAIT_MS);

	uint32_t queued = 0;
	for (uint32_t i = 1; i < RT_JOB_QUEUE_MAX; ++i)
	{
		const rt_ticket t = rt_job_begin(&f.jobs, RT_JOB_REVIEW);
		if (rt_job_run(&f.jobs, t, empty_work, &f.jobs) == DD_OK) ++queued;
	}
	rt_test_expect_equal_size(run, RT_JOB_QUEUE_MAX - 1, queued, dd_string_cstr("the jobs that wait"));

	rt_input refused;
	rt_input_init(&refused, word_result(9));
	const rt_ticket refused_ticket = rt_job_begin(&f.jobs, RT_JOB_REVIEW);
	rt_test_expect_true(run, rt_job_run_input(&f.jobs, refused_ticket, &refused, empty_work, &f.jobs) == DD_LIMIT,
	                    dd_string_cstr("one more is refused with DD_LIMIT"));
	rt_test_expect_equal_i64(run, 1, refused.refs, dd_string_cstr("the refused job's input keeps its reference"));
	rt_test_expect_true(run, !rt_job_running(&f.jobs, RT_JOB_REVIEW),
	                    dd_string_cstr("a refused run ends the kind's run"));
	rt_input_release(&refused);

	sys_event_set(&f.p.release);
	rt_test_expect_true(run, wait_for_announcements(&f.p, RT_JOB_QUEUE_MAX), dd_string_cstr("the queue drains"));
	rt_test_expect_equal_size(run, RT_JOB_QUEUE_MAX, take_all(&f.jobs, RT_JOB_REVIEW),
	                          dd_string_cstr("every job is taken"));
	rt_test_expect_true(run, rt_job_run(&f.jobs, rt_job_begin(&f.jobs, RT_JOB_REVIEW), empty_work, &f.jobs) == DD_OK,
	                    dd_string_cstr("the taken jobs free their places"));
	fixture_stop(&f);
}

static void pool_task(void* ctx, size_t task, uint32_t worker)
{
	(void)task;
	(void)worker;
	probe* p = ctx;
	sys_mutex_lock_exclusive(&p->lock);
	++p->tasks;
	sys_mutex_unlock_exclusive(&p->lock);
}

static void pool_work(void* ctx, rt_ticket ticket)
{
	probe* p = ctx;
	sys_pool_run(&p->jobs->pool, pool_task, p, 8);
	rt_job_deliver(p->jobs, ticket, word_result(p->tasks));
}

static void should_run_a_pool_dispatch_from_a_job(rt_test_run* run)
{
	static fixture f;
	if (!fixture_start(&f, run)) return;
	const rt_ticket ticket = rt_job_begin(&f.jobs, RT_JOB_INDEX);
	rt_test_expect_true(run, rt_job_run(&f.jobs, ticket, pool_work, &f.p) == DD_OK, dd_string_cstr("the job queued"));
	rt_test_expect_true(run, wait_for_announcements(&f.p, 1), dd_string_cstr("the announcement"));
	rt_ticket taken;
	const dd_block* result = NULL;
	rt_test_expect_true(run, rt_job_take(&f.jobs, RT_JOB_INDEX, &taken, &result), dd_string_cstr("the result waits"));
	rt_test_expect_equal_i64(run, 8, (int64_t)word_of(result), dd_string_cstr("every pool task ran once"));
	rt_block_free(result);
	fixture_stop(&f);
}

static void should_start_again_after_a_stop(rt_test_run* run)
{
	static fixture f;
	if (!fixture_start(&f, run)) return;
	rt_jobs_stop(&f.jobs);
	dd_error error;
	memset(&error, 0, sizeof error);
	rt_test_expect_true(run, rt_jobs_start(&f.jobs, 2, &error) == DD_OK,
	                    dd_string_cstr("a stopped scheduler starts again"));
	const rt_ticket ticket = rt_job_begin(&f.jobs, RT_JOB_LOAD);
	rt_test_expect_true(run, rt_job_run(&f.jobs, ticket, empty_work, &f.jobs) == DD_OK,
	                    dd_string_cstr("a job runs again"));
	rt_test_expect_true(run, wait_for_announcements(&f.p, 1), dd_string_cstr("its announcement"));
	fixture_stop(&f);
}

static void should_count_input_references(rt_test_run* run)
{
	const dd_block* block = word_result(7);
	rt_input input;
	rt_input_init(&input, block);
	rt_test_expect_true(run, !rt_input_is_free(&input), dd_string_cstr("a held input is busy"));
	rt_input_retain(&input);
	rt_input_release(&input);
	rt_test_expect_equal_i64(run, 1, input.refs, dd_string_cstr("one reference is left"));
	rt_input_release(&input);
	rt_test_expect_true(run, input.block == NULL && input.refs == 0,
	                    dd_string_cstr("the last release frees the block"));
	rt_test_expect_true(run, rt_input_is_free(&input), dd_string_cstr("a released input is free"));
}

static void silent_work(void* ctx, rt_ticket ticket)
{
	(void)ctx;
	(void)ticket;
}

static void should_deliver_null_for_a_job_that_returns_without_a_result(rt_test_run* run)
{
	static fixture f;
	static rt_input input;
	if (!fixture_start(&f, run)) return;
	rt_input_init(&input, word_result(5));
	const rt_ticket ticket = rt_job_begin(&f.jobs, RT_JOB_LOAD);
	rt_test_expect_true(run, rt_job_run_input(&f.jobs, ticket, &input, silent_work, NULL) == DD_OK,
	                    dd_string_cstr("the job queued"));
	rt_test_expect_true(run, wait_for_announcements(&f.p, 1), dd_string_cstr("the announcement"));
	rt_ticket taken;
	const dd_block* result = NULL;
	rt_test_expect_true(run, rt_job_take(&f.jobs, RT_JOB_LOAD, &taken, &result),
	                    dd_string_cstr("the delivery waits"));
	rt_test_expect_true(run, result == NULL && taken.generation == ticket.generation,
	                    dd_string_cstr("the delivery is null, with its ticket"));
	rt_test_expect_equal_i64(run, 0, input.refs, dd_string_cstr("the take released the input"));
	fixture_stop(&f);
}

static void should_release_the_inputs_of_untaken_jobs_at_stop(rt_test_run* run)
{
	static fixture f;
	static rt_input inputs[2];
	if (!fixture_start(&f, run)) return;
	const rt_ticket blocker = rt_job_begin(&f.jobs, RT_JOB_REVIEW);
	rt_test_expect_true(run, rt_job_run(&f.jobs, blocker, block_work, &f.p) == DD_OK,
	                    dd_string_cstr("the blocker queued"));
	sys_event_wait(&f.p.started, RT_TEST_WAIT_MS);

	rt_input_init(&inputs[0], word_result(1));
	rt_input_init(&inputs[1], word_result(2));
	const rt_ticket first = rt_job_begin(&f.jobs, RT_JOB_REVIEW);
	const rt_ticket second = rt_job_begin(&f.jobs, RT_JOB_REVIEW);
	const rt_ticket plain = rt_job_begin(&f.jobs, RT_JOB_REVIEW);
	rt_test_expect_true(run, rt_job_run_input(&f.jobs, first, &inputs[0], empty_work, &f.jobs) == DD_OK,
	                    dd_string_cstr("the first job queued with its input"));
	rt_test_expect_true(run, rt_job_run_input(&f.jobs, second, &inputs[1], empty_work, &f.jobs) == DD_OK,
	                    dd_string_cstr("the second job queued with its input"));
	rt_test_expect_true(run, rt_job_run(&f.jobs, plain, empty_work, &f.jobs) == DD_OK,
	                    dd_string_cstr("the third job queued with no input"));
	sys_event_set(&f.p.release);
	fixture_stop(&f);
	rt_test_expect_true(run, inputs[0].refs == 0 && inputs[1].refs == 0,
	                    dd_string_cstr("the stop released both inputs"));
}

static void should_run_a_job_and_take_its_result_with_its_ticket_case(dd_test* t) { rt_test_case(t, should_run_a_job_and_take_its_result_with_its_ticket); }
static void should_take_overtaken_results_oldest_first_case(dd_test* t) { rt_test_case(t, should_take_overtaken_results_oldest_first); }
static void should_deliver_null_for_a_job_that_returns_without_a_result_case(dd_test* t) { rt_test_case(t, should_deliver_null_for_a_job_that_returns_without_a_result); }
static void should_refuse_a_job_past_the_queue_limit_case(dd_test* t) { rt_test_case(t, should_refuse_a_job_past_the_queue_limit); }
static void should_release_the_inputs_of_untaken_jobs_at_stop_case(dd_test* t) { rt_test_case(t, should_release_the_inputs_of_untaken_jobs_at_stop); }
static void should_run_a_pool_dispatch_from_a_job_case(dd_test* t) { rt_test_case(t, should_run_a_pool_dispatch_from_a_job); }
static void should_start_again_after_a_stop_case(dd_test* t) { rt_test_case(t, should_start_again_after_a_stop); }
static void should_count_input_references_case(dd_test* t) { rt_test_case(t, should_count_input_references); }

static const dd_test_case cases[] = {
	{"should_run_a_job_and_take_its_result_with_its_ticket",
	 should_run_a_job_and_take_its_result_with_its_ticket_case},
	{"should_take_overtaken_results_oldest_first", should_take_overtaken_results_oldest_first_case},
	{"should_deliver_null_for_a_job_that_returns_without_a_result",
	 should_deliver_null_for_a_job_that_returns_without_a_result_case},
	{"should_refuse_a_job_past_the_queue_limit", should_refuse_a_job_past_the_queue_limit_case},
	{"should_release_the_inputs_of_untaken_jobs_at_stop", should_release_the_inputs_of_untaken_jobs_at_stop_case},
	{"should_run_a_pool_dispatch_from_a_job", should_run_a_pool_dispatch_from_a_job_case},
	{"should_start_again_after_a_stop", should_start_again_after_a_stop_case},
	{"should_count_input_references", should_count_input_references_case},
};

const dd_test_suite rt_job_suite = {"job", cases, sizeof cases / sizeof cases[0]};
