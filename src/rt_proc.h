// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: running a program and reading its output, for git, vswhere and clang-format. The process is run by
// the thread that calls, which is always a job's worker or a console mode, never the window's thread. Standard output is
// handed over a line at a time, in order, as it arrives; the call returns when the program has exited. The arguments are
// passed as a list of UTF-8 strings: no shell is involved. Every program runs with GIT_NO_LAZY_FETCH=1 added to the
// environment it inherits (rt_proc_environment), so git only reads.

#ifndef RT_PROC_H
#define RT_PROC_H

#include "rt_base.h"

#include <stdbool.h>
#include <stdint.h>

// A line of a program's output longer than this is discarded and not handed over, as the C++ program's line splitter does
// (line_splitter's default_max_line_bytes).
#define RT_PROC_LINE_MAX (1024 * 1024)

typedef struct rt_proc_request
{
	dd_string program;
	dd_view_string args; // program arguments, each one string, in order; nothing is quoted or expanded
	dd_string folder;    // the working directory; empty for the process's own
	// Called for each line of standard output, without its line break, until the program ends. The text lasts for the
	// call only. Null: the output is discarded.
	void (*on_line)(void* ctx, dd_string line);
	void* ctx;
	uint32_t timeout_ms;                              // 0: no limit; a program still running at the limit is killed
	void (*on_error_line)(void* ctx, dd_string line); // standard error, with the same lifetime as on_line
	dd_string input;                                  // written to standard input; only with on_output
	// Set instead of on_line for output that is not lines: called once, with all of standard output, when the program has
	// ended. The bytes last for the call only.
	void (*on_output)(void* ctx, dd_view_u8 output);
} rt_proc_request;

// Runs the program and waits for it. Standard input is empty unless on_output is set; streams without callbacks are drained and discarded.
// Output written after the program has ended is read for up to a mebibyte more, and then the call returns. The scratch arena
// holds the line buffer (RT_PROC_LINE_MAX bytes), the read buffer and the environment, and is restored by the call.
// exit_code receives the program's exit code, or -1 when it was killed at its timeout. Returns DD_OK when the program ran
// to its end, even when its exit code is not zero; DD_TIMEOUT when the timeout ran out and the program was killed;
// DD_NOT_FOUND or DD_IO when it could not be started; DD_NO_MEMORY when scratch cannot hold the buffers or the
// environment.
dd_status rt_proc_run(const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code, dd_error* error);

// The calling process's environment with GIT_NO_LAZY_FETCH=1 added, each entry a copy in arena: a partial clone's git
// then fails on an object it lacks rather than fetch it from its remote and write it into the repository. Other programs
// ignore it, and a git older than 2.44 does too. rt_proc_run passes it to every program; a caller that starts git itself
// passes it as sys_process_options.environment.
dd_status rt_proc_environment(dd_arena* arena, dd_view_string* environment);

#endif
