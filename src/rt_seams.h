// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the seams - what reaches outside the program: a child process, a console opened for a project, the network
// and the window's mailbox.
// They are one table of functions. The production table is what the program uses; a test installs
// its fakes through rt_seams_set and restores the table it took with rt_seams_get, so no test starts a process, opens a
// console, reaches the network or posts to a real window. Every seam is called from the thread its caller is on, as the
// function it replaces was. The C++ program's seams that wait for an answer (ask_user, pick_folder) are actions in C
// (c-desktop.md): a question is a modal view and its answer comes back as an event, so they have no seam here.

#ifndef RT_SEAMS_H
#define RT_SEAMS_H

#include "rt_base.h"

#include "rt_proc.h"

#include "libdesktop/platform.h"
#include "libdesktop/sys/transfer.h"

#include <stdint.h>

typedef struct rt_seams
{
	// The context every function of the table is given.
	void* ctx;

	// Runs a program and reads its output a line at a time (rt_proc_run). Production: rt_proc_run.
	dd_status (*run_process)(void* ctx, const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code,
	                         dd_error* error);

	// Opens a console on folder that runs command, titled title (sys_open_terminal). Production: sys_open_terminal.
	dd_status (*open_terminal)(void* ctx, dd_string folder, dd_string command, dd_string title, dd_error* error);

	// Fetches JSON for the registry and release checks: status is HTTP, body is copied into arena. A transfer failure
	// returns its status with HTTP status 0. The transfer ends early, failing, once cancel (may be null) is requested.
	// Production bounds the response's size and the whole transfer's time.
	dd_status (*fetch_text)(void* ctx, dd_string url, const sys_cancel* cancel, dd_arena* arena, int32_t* status,
	                        dd_string* body, dd_error* error);

	// Posts token with value to the main window's documents view from any thread (rt_ui_post, on pf_post): the job
	// mailbox's way back to the UI thread. token is an rt_post (rt_ui.h). Production: rt_ui_post.
	dd_status (*post)(void* ctx, uint64_t token, int64_t value);
} rt_seams;

// The table in use. The pointer is valid for the run; its contents change with rt_seams_set.
const rt_seams* rt_seams_get(void);

// Installs a copy of seams as the table in use. UI thread, or the one thread a test runs on.
void rt_seams_set(const rt_seams* seams);

// The production table, as the program starts with it.
const rt_seams* rt_seams_production(void);

#endif
