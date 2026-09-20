// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_job.h"

#include "rt_app.h"
#include "rt_seams.h"
#include "rt_sys.h"

#include "rt_ui.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/pool.h"

#include <string.h>

// What a task carries: the work, its context and the ticket. It is copied in at the post. The job's input reference is
// kept in its mailbox record, not here: only the UI thread releases it.
typedef struct rt_job_payload
{
	rt_job_work_fn work;
	void* ctx;
	rt_ticket ticket;
} rt_job_payload;

_Static_assert(sizeof(rt_job_payload) <= SYS_TASK_PAYLOAD, "a job's payload fits a task");

// Under the mailbox's lock: the record of ticket, or NULL once it has been taken.
static rt_job_record* find_record(rt_mailbox* mailbox, const rt_ticket ticket)
{
	for (uint32_t i = 0; i < mailbox->count; ++i)
	{
		rt_job_record* record = &mailbox->records[(mailbox->head + i) % RT_JOB_QUEUE_MAX];
		if (record->ticket.generation == ticket.generation) return record;
	}
	return NULL;
}

// The strand's task. It marks the job working, runs its work, and delivers null if the work returned without a result.
static void run_job(void* ctx, dd_view_u8 payload)
{
	rt_jobs* jobs = ctx;
	rt_job_payload job;
	memcpy(&job, payload.p, sizeof job);
	rt_mailbox* mailbox = &jobs->mailbox[job.ticket.kind];

	sys_mutex_lock_exclusive(&mailbox->lock);
	rt_job_record* record = find_record(mailbox, job.ticket);
	if (record != NULL) record->phase = RT_JOB_WORKING;
	sys_mutex_unlock_exclusive(&mailbox->lock);

	job.work(job.ctx, job.ticket);

	sys_mutex_lock_exclusive(&mailbox->lock);
	record = find_record(mailbox, job.ticket);
	const bool undelivered = record != NULL && record->phase == RT_JOB_WORKING;
	sys_mutex_unlock_exclusive(&mailbox->lock);
	if (undelivered) rt_job_deliver(jobs, job.ticket, NULL);
}

// The scheduler's order for a kind: what the user waits on first, the index behind it, and the checks that can wait.
static sys_priority priority_of(const rt_job_kind kind)
{
	switch (kind)
	{
	case RT_JOB_SEARCH:
	case RT_JOB_QUICK:
	case RT_JOB_LOAD:
	case RT_JOB_FORMAT:
	case RT_JOB_TIMELINE:
	case RT_JOB_CHANGES: return SYS_PRIORITY_INTERACTIVE;
	case RT_JOB_INDEX:
	case RT_JOB_REVERSE:
	case RT_JOB_TRENDS:
	case RT_JOB_HISTORY:
	case RT_JOB_EXPLORE: return SYS_PRIORITY_BACKGROUND;
	case RT_JOB_DEPENDENCIES:
	case RT_JOB_UPDATES:
	case RT_JOB_CRASH: return SYS_PRIORITY_BULK;
	case RT_JOB_SYMBOLS:
	case RT_JOB_GIT:
	case RT_JOB_REVIEW:
	case RT_JOB_DISK:
	case RT_JOB_PROJECTS:
	case RT_JOB_CHECKPOINT:
	case RT_JOB_COUNT: return SYS_PRIORITY_NORMAL;
	}
	return SYS_PRIORITY_NORMAL;
}

static void set_error(dd_error* error, const dd_status status, const char* text)
{
	if (error == NULL) return;
	error->status = status;
	size_t n = strlen(text);
	if (n >= sizeof error->text) n = sizeof error->text - 1;
	memcpy(error->text, text, n);
	error->text[n] = 0;
}

dd_status rt_jobs_start(rt_jobs* jobs, uint32_t participants, dd_error* error)
{
	if (jobs->started) return DD_OK;

	const sys_tasks_config config = {.threads = RT_JOB_COUNT, .max_strands = RT_JOB_COUNT};
	dd_status status = sys_tasks_create(&config, rt_alloc(), &jobs->tasks, error);
	if (status != DD_OK) return status;

	if (participants == 0) participants = sys_cpu_count();
	if (participants > SYS_POOL_MAX_PARTICIPANTS) participants = SYS_POOL_MAX_PARTICIPANTS;
	if (participants == 0) participants = 1;
	dd_error se;
	const dd_status pool = sys_pool_start(&jobs->pool, participants, &se);
	if (pool != DD_OK)
	{
		sys_tasks_stop(jobs->tasks);
		sys_tasks_destroy(jobs->tasks, rt_alloc());
		jobs->tasks = NULL;
		rt_ld_error(&se, error);
		return rt_ld_status(pool);
	}
	jobs->started = true;

	for (size_t k = 0; k < RT_JOB_COUNT; ++k)
	{
		const sys_task_slice items = {jobs->items[k], RT_JOB_QUEUE_MAX};
		sys_queue_init(&jobs->queues[k], jobs->tasks, items);
		jobs->queue_ptrs[k] = &jobs->queues[k];
	}
	for (size_t k = 0; k < RT_JOB_COUNT && status == DD_OK; ++k)
	{
		const sys_strand_options options = {.priority = priority_of((rt_job_kind)k), .max_concurrency = 1};
		const sys_queue_list queues = {&jobs->queue_ptrs[k], 1};
		status = sys_strand_start(jobs->tasks, queues, &options, &jobs->strands[k]);
	}
	if (status != DD_OK)
	{
		rt_jobs_stop(jobs);
		set_error(error, status, "The job strands could not start.");
		return status;
	}
	return DD_OK;
}

void rt_jobs_stop(rt_jobs* jobs)
{
	if (jobs->started)
	{
		sys_cancel_request(&jobs->stopping);
		for (size_t k = 0; k < RT_JOB_COUNT; ++k)
		{
			if (jobs->strands[k].started) sys_strand_stop(&jobs->strands[k]);
		}
		sys_tasks_stop(jobs->tasks);
		sys_pool_stop(&jobs->pool);
		sys_tasks_destroy(jobs->tasks, rt_alloc());
		jobs->tasks = NULL;
		jobs->started = false;
		jobs->stopping.requested = 0;
	}
	// The strands and the scheduler have stopped, so no work runs and no input is read: the jobs not yet taken give up
	// their inputs and results here, on the UI thread.
	for (size_t k = 0; k < RT_JOB_COUNT; ++k)
	{
		rt_mailbox* mailbox = &jobs->mailbox[k];
		for (uint32_t i = 0; i < mailbox->count; ++i)
		{
			rt_job_record* record = &mailbox->records[(mailbox->head + i) % RT_JOB_QUEUE_MAX];
			if (record->input != NULL) rt_input_release(record->input);
			rt_block_free(record->result);
		}
		mailbox->head = 0;
		mailbox->count = 0;
		jobs->running[k] = false;
	}
}

rt_ticket rt_job_begin(rt_jobs* jobs, const rt_job_kind kind)
{
	uint32_t next = jobs->generation[kind] + 1;
	if (next == 0) next = 1; // generation 0 is never issued: it marks an empty mailbox
	jobs->generation[kind] = next;
	jobs->running[kind] = true;
	const rt_ticket ticket = {kind, next};
	return ticket;
}

bool rt_job_is_current(const rt_jobs* jobs, const rt_ticket ticket)
{
	return ticket.generation != 0 && ticket.kind < RT_JOB_COUNT && ticket.generation == jobs->generation[ticket.kind];
}

bool rt_job_running(const rt_jobs* jobs, const rt_job_kind kind)
{
	return jobs->running[kind];
}

// A refused run of the kind's current ticket ends the kind's run: no result of it will come.
static dd_status refuse(rt_jobs* jobs, const rt_ticket ticket, const dd_status status)
{
	if (rt_job_is_current(jobs, ticket)) jobs->running[ticket.kind] = false;
	return status;
}

dd_status rt_job_run_input(rt_jobs* jobs, const rt_ticket ticket, rt_input* input, rt_job_work_fn work, void* ctx)
{
	if (!jobs->started) return refuse(jobs, ticket, DD_INVALID_ARGUMENT);
	rt_mailbox* mailbox = &jobs->mailbox[ticket.kind];
	sys_mutex_lock_exclusive(&mailbox->lock);
	if (mailbox->count == RT_JOB_QUEUE_MAX)
	{
		sys_mutex_unlock_exclusive(&mailbox->lock);
		return refuse(jobs, ticket, DD_LIMIT);
	}
	const uint32_t slot = (mailbox->head + mailbox->count) % RT_JOB_QUEUE_MAX;
	mailbox->records[slot] = (rt_job_record){ticket, input, NULL, RT_JOB_WAITING};
	++mailbox->count;
	sys_mutex_unlock_exclusive(&mailbox->lock);

	const rt_job_payload job = {work, ctx, ticket};
	const dd_status status = sys_queue_post(&jobs->queues[ticket.kind], run_job, jobs,
	                                        dd_view_u8_make((const uint8_t*)&job, sizeof job));
	if (status != DD_OK)
	{
		// The strand did not take the job, so it never runs: its record goes, and the caller keeps its input.
		sys_mutex_lock_exclusive(&mailbox->lock);
		mailbox->records[slot] = (rt_job_record){0};
		--mailbox->count;
		sys_mutex_unlock_exclusive(&mailbox->lock);
		return refuse(jobs, ticket, status);
	}
	return DD_OK;
}

dd_status rt_job_run(rt_jobs* jobs, const rt_ticket ticket, rt_job_work_fn work, void* ctx)
{
	return rt_job_run_input(jobs, ticket, NULL, work, ctx);
}

// The worker's announcement: RT_POST_JOB_DONE for kind, posted to the main window. A post the window refuses leaves
// the result waiting for the shell's periodic mailbox drain.
static void announce(const rt_job_kind kind)
{
	const rt_seams* seams = rt_seams_get();
	(void)seams->post(seams->ctx, RT_POST_JOB_DONE, (int64_t)kind);
}

void rt_job_deliver(rt_jobs* jobs, const rt_ticket ticket, const dd_block* result)
{
	rt_mailbox* mailbox = &jobs->mailbox[ticket.kind];
	sys_mutex_lock_exclusive(&mailbox->lock);
	rt_job_record* record = find_record(mailbox, ticket);
	const bool second = record == NULL || record->phase != RT_JOB_WORKING;
#ifndef NDEBUG
	// A job delivers once, from its work: a second delivery is a bug, and debug builds stop on it.
	if (second) ld_trap("a job delivers once, from its work", __FILE__, __LINE__);
#endif
	if (second)
	{
		// A release build frees the result where it arrives: no reader can take it, and it touches no shared state.
		sys_mutex_unlock_exclusive(&mailbox->lock);
		rt_block_free(result);
		return;
	}
	record->phase = RT_JOB_DELIVERED;
	record->result = result;
	sys_mutex_unlock_exclusive(&mailbox->lock);
	announce(ticket.kind);
}

bool rt_job_take(rt_jobs* jobs, const rt_job_kind kind, rt_ticket* ticket, const dd_block** result)
{
	rt_mailbox* mailbox = &jobs->mailbox[kind];
	sys_mutex_lock_exclusive(&mailbox->lock);
	if (mailbox->count == 0 || mailbox->records[mailbox->head].phase != RT_JOB_DELIVERED)
	{
		// Jobs of a kind run in order: a delivery behind the oldest job not yet taken waits for that job.
		sys_mutex_unlock_exclusive(&mailbox->lock);
		return false;
	}
	rt_job_record* record = &mailbox->records[mailbox->head];
	*ticket = record->ticket;
	*result = record->result;
	rt_input* input = record->input;
	*record = (rt_job_record){0};
	mailbox->head = (mailbox->head + 1) % RT_JOB_QUEUE_MAX;
	--mailbox->count;
	sys_mutex_unlock_exclusive(&mailbox->lock);

	// The worker's last use of the input was its delivery, so the UI thread releases the job's reference here.
	if (input != NULL) rt_input_release(input);
	if (rt_job_is_current(jobs, *ticket)) jobs->running[kind] = false;
	return true;
}

bool rt_input_is_free(const rt_input* input)
{
	return input->refs == 0;
}

void rt_input_init(rt_input* input, const dd_block* block)
{
	input->refs = 1;
	input->block = block;
}

void rt_input_retain(rt_input* input)
{
	++input->refs;
}

void rt_input_release(rt_input* input)
{
	if (input->refs == 0) return;
	if (--input->refs == 0)
	{
		rt_block_free(input->block);
		input->block = NULL;
	}
}
