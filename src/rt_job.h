// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: background work. The window's thread (the UI thread) starts a job with a ticket - a generation per kind -
// and may hand it an input snapshot: a packed block the UI thread built, whose reference the job takes. The job runs on
// its kind's strand (a serial queue of sys's task scheduler) and reads only its snapshot. Its result is a packed block,
// queued under a lock with its ticket and announced with a posted action. The UI thread takes the results of a kind in
// the order they were delivered, one per call, and releases each job's input with it. A module frees a result whose
// ticket is no longer current. Blocks and inputs are freed on the UI thread, bar a second delivery (rt_job_deliver).

#ifndef RT_JOB_H
#define RT_JOB_H

#include "rt_base.h"

#include "libdesktop/sys/pool.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/tasks.h"
#include "libdesktop/sys/transfer.h"

#include <stdbool.h>
#include <stdint.h>

// One kind per strand. A kind runs one job at a time, in the order its jobs were started.
typedef enum rt_job_kind
{
	RT_JOB_INDEX = 0,    // the symbol index (rt_index.h)
	RT_JOB_REVERSE,      // the reverse index (rt_rindex.h)
	RT_JOB_SEARCH,       // search in files (rt_search.h)
	RT_JOB_QUICK,        // reserved: quick open answers on the UI thread (design §9)
	RT_JOB_LOAD,         // a document read from disk (rt_flow.h)
	RT_JOB_SYMBOLS,      // 	declarations of active and modified documents: the symbols panel and overlay (rt_cparse.h)
	RT_JOB_GIT,          // git status, numstat and show runs of the workspace (rt_workspace.h)
	RT_JOB_TRENDS,       // trends from history (rt_trends.h)
	RT_JOB_EXPLORE,      // Explore's models (rt_explore.h)
	RT_JOB_REVIEW,       // the review model and its inputs (rt_review.h, rt_reviewinputs.h)
	RT_JOB_CHANGES,      // side-by-side baselines (rt_changes.h)
	RT_JOB_DISK,         // folder listings after a disk change (rt_disk.h)
	RT_JOB_PROJECTS,     // project detection and CMake reads (rt_projects.h, rt_cmake.h)
	RT_JOB_DEPENDENCIES, // registry checks (rt_deps.h)
	RT_JOB_UPDATES,      // the release check (rt_updates.h)
	RT_JOB_HISTORY,      // git log histories (rt_git.h)
	RT_JOB_TIMELINE,     // user-selected commits, files and diffs
	RT_JOB_CHECKPOINT,   // checkpoint status-file reads (rt_review.h)
	RT_JOB_FORMAT,       // clang-format on an editor snapshot (rt_edit.h)
	RT_JOB_CRASH,        // the crash reports earlier runs left, sent (rt_updates.h)
	RT_JOB_COUNT,
} rt_job_kind;

// The ticket of one job: the kind and the generation it was started with. Generation 0 is never issued.
typedef struct rt_ticket
{
	rt_job_kind kind;
	uint32_t generation;
} rt_ticket;

// An input snapshot a job reads, counted. The UI thread creates it with one reference. A job started with it owns that
// reference until rt_job_take releases it, so the block stays valid for the whole run. A module that keeps the input
// too retains a second reference before the run, and releases it on the UI thread. The block is freed when the count
// reaches zero. UI thread only.
typedef struct rt_input
{
	uint32_t refs;
	const dd_block* block;
} rt_input;

// Jobs of one kind that may be started and not yet taken at once. A job started beyond it is refused with DD_LIMIT, and
// the caller keeps the input it passed.
#define RT_JOB_QUEUE_MAX 16

// The phase of a started job. A strand runs the jobs of a kind one at a time, in order, so they are delivered in order.
typedef enum rt_job_phase
{
	RT_JOB_WAITING,   // queued on the kind's strand
	RT_JOB_WORKING,   // its work is running
	RT_JOB_DELIVERED, // its result waits for rt_job_take
} rt_job_phase;

// A started job, from its start until its take: its ticket, the input reference it owns, and its result once delivered.
typedef struct rt_job_record
{
	rt_ticket ticket;
	rt_input* input;
	const dd_block* result;
	rt_job_phase phase;
} rt_job_record;

// One per kind: the jobs started and not yet taken, in a ring of RT_JOB_QUEUE_MAX records with the oldest at head.
// Guarded by lock, which the worker and the UI thread both take.
typedef struct rt_mailbox
{
	sys_mutex lock;
	rt_job_record records[RT_JOB_QUEUE_MAX];
	uint32_t head;
	uint32_t count;
} rt_mailbox;

typedef struct rt_jobs
{
	sys_tasks* tasks;               // the scheduler: its threads serve the strands; made by rt_jobs_start
	sys_pool pool;                  // the pool a job's parallel parts run on (sys_pool_run); zeroed: the caller alone
	sys_queue queues[RT_JOB_COUNT]; // one per kind: the jobs waiting on its strand, in order
	sys_task items[RT_JOB_COUNT][RT_JOB_QUEUE_MAX];
	sys_queue* queue_ptrs[RT_JOB_COUNT]; // a strand names its queues by pointer
	sys_strand strands[RT_JOB_COUNT];
	uint32_t generation[RT_JOB_COUNT]; // the newest ticket issued per kind; UI thread only
	bool running[RT_JOB_COUNT];        // a job of the kind is started and its result not yet taken; UI thread only
	rt_mailbox mailbox[RT_JOB_COUNT];
	// Requested by rt_jobs_stop while the strands stop, so a job waiting on the network gives up rather than holding the
	// exit; cleared once they have. Any thread reads it.
	sys_cancel stopping;
	bool started;
} rt_jobs;

// Starts the scheduler, the worker pool and one strand per kind. participants is the pool's size, the caller included,
// for a job's parallel parts; 0 chooses the system's count. UI thread, once.
dd_status rt_jobs_start(rt_jobs* jobs, uint32_t participants, dd_error* error);

// Stops the strands, which drop the jobs still waiting and wait for the work in flight, then the scheduler and pool.
// It requests stopping first, so a fetch in flight ends rather than holding the exit.
// A work that returns without delivering is delivered null first, so once the stops return no work runs. Only then
// does the UI thread release the input of each job not yet taken and free its result: a work reads its input until it
// delivers. The module's own retains are not released here, since no delivery reaches it: it releases them itself.
// The UI thread calls it once, at exit.
void rt_jobs_stop(rt_jobs* jobs);

// UI thread. Issues the next ticket of kind and marks the kind running.
rt_ticket rt_job_begin(rt_jobs* jobs, rt_job_kind kind);

// UI thread. True while ticket is the newest issued for its kind.
bool rt_job_is_current(const rt_jobs* jobs, rt_ticket ticket);

// UI thread. True from rt_job_begin of the kind until rt_job_take has given the current result, or until the current
// job's run is refused.
bool rt_job_running(const rt_jobs* jobs, rt_job_kind kind);

// UI thread. Queues work on the kind's strand, which runs a kind's jobs one at a time, in the order they were started.
// work runs on a worker with its ctx and the ticket. It reads its input through ctx, and calls rt_job_deliver once,
// with a result or with null for none; a work that returns without delivering is delivered null. The input, if any,
// stays valid until rt_job_take. On DD_OK the job owns the input's reference. On any failure the caller keeps it:
// DD_LIMIT when RT_JOB_QUEUE_MAX jobs of the kind are started and not yet taken, DD_INVALID_ARGUMENT before
// rt_jobs_start. A ticket runs once. A refused run gives no delivery: the caller releases what it retained for the run.
typedef void (*rt_job_work_fn)(void* ctx, rt_ticket ticket);
dd_status rt_job_run_input(rt_jobs* jobs, rt_ticket ticket, rt_input* input, rt_job_work_fn work, void* ctx);
// rt_job_run_input with no input.
dd_status rt_job_run(rt_jobs* jobs, rt_ticket ticket, rt_job_work_fn work, void* ctx);

// Worker thread. The job's work gives its result as its last use of its input. Queues the result of ticket under the
// kind's lock and posts RT_POST_JOB_DONE (rt_ui.h), with the kind as its value, through the post seam. A
// refused post leaves the result for the shell's periodic mailbox drain. The UI thread frees results, except for
// a second delivery for one job: a bug, which debug builds stop on, and which a release build frees where it arrives,
// since no reader can take it. Any thread may call it.
void rt_job_deliver(rt_jobs* jobs, rt_ticket ticket, const dd_block* result);

// UI thread, after RT_POST_JOB_DONE for kind; the shell calls it until it returns false. Takes the oldest delivery
// of kind, one per call: ticket receives the job's ticket and result its block, which is null for none. It releases the
// job's input reference, for current and stale deliveries alike. Every result goes to its module, which frees one whose
// ticket is not current (rt_job_is_current) with ld_block_free. The caller must not free it itself.
bool rt_job_take(rt_jobs* jobs, rt_job_kind kind, rt_ticket* ticket, const dd_block** result);

// UI thread. An input snapshot with one reference. rt_input_retain adds one and rt_input_release drops one, freeing the
// block when the count reaches zero.
void rt_input_init(rt_input* input, const dd_block* block);
void rt_input_retain(rt_input* input);
void rt_input_release(rt_input* input);
// UI thread. True when no reference holds the input: a slot ring checks this before rt_input_init (design §9).
bool rt_input_is_free(const rt_input* input);

#endif
