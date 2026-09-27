// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_proc.h"

#include "libdesktop/sys/program.h"
#include "libdesktop/sys/sync.h"

#include <string.h>

// The two streams share the splitter's storage, half to each, so the storage is twice a line.
enum
{
	RT_PROC_STORAGE = 2 * RT_PROC_LINE_MAX
};

typedef struct proc_lines
{
	const rt_proc_request* request;
} proc_lines;

static void deliver(void* ctx, sys_stream stream, dd_view_u8 line)
{
	const proc_lines* lines = ctx;
	void (*callback)(void*, dd_string) = stream == SYS_STREAM_OUT ? lines->request->on_line
	                                                              : lines->request->on_error_line;
	if (callback != NULL) callback(lines->request->ctx, ld_string_make(line.p, line.len));
}

// Runs the program with the request's input, and hands over all it wrote at once.
static dd_status run_whole(const rt_proc_request* request, const sys_process_options options, dd_arena* scratch,
                           int32_t* exit_code, dd_error* error)
{
	dd_pack pack = dd_pack_alloc(rt_alloc());
	const dd_block* capture = NULL;
	const uint32_t timeout = request->timeout_ms == 0 ? SYS_WAIT_INFINITE : request->timeout_ms;
	const dd_status status = sys_process_capture(options, dd_string_bytes(request->input), timeout, scratch, &pack,
	                                             &capture, error);
	if (status != DD_OK) return status;
	*exit_code = (int32_t)sys_capture_exit_code(capture);
	request->on_output(request->ctx, sys_capture_out(capture));
	rt_block_free(capture);
	return DD_OK;
}

static dd_status run(const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code, dd_error* error)
{
	const size_t argc = request->args.len + 1;
	dd_string* argv = dd_arena_array(scratch, argc, sizeof *argv, _Alignof(dd_string));
	const bool whole = request->on_output != NULL;
	uint8_t* storage = whole ? NULL : dd_arena_alloc_uninit(scratch, RT_PROC_STORAGE, 1);
	dd_view_string environment = {NULL, 0};
	const dd_status prepared = argv == NULL || (!whole && storage == NULL) ? DD_NO_MEMORY
	                                                                       : rt_proc_environment(scratch, &environment);
	if (prepared != DD_OK)
	{
		if (error != NULL)
		{
			error->status = prepared;
			error->text[0] = 0;
		}
		return prepared;
	}
	argv[0] = request->program;
	for (size_t i = 0; i < request->args.len; ++i) argv[i + 1] = request->args.p[i];

	sys_process_options options;
	memset(&options, 0, sizeof options);
	options.argv = ld_view_string_make(argv, argc);
	options.working_dir = request->folder;
	options.environment = environment;
	options.no_window = true;
	options.kill_tree = true;
	if (whole) return run_whole(request, options, scratch, exit_code, error);
	options.async_output = true;

	proc_lines lines = {request};
	uint32_t code = 0;
	const uint32_t timeout = request->timeout_ms == 0 ? SYS_WAIT_INFINITE : request->timeout_ms;
	const dd_status status = sys_process_run_lines(options, ld_slice_u8_make(storage, RT_PROC_STORAGE), deliver, &lines,
	                                               timeout, scratch, &code, NULL, error);
	if (status == DD_TIMEOUT)
	{
		*exit_code = -1;
		return DD_TIMEOUT;
	}
	if (status != DD_OK) return status;
	*exit_code = (int32_t)code;
	return DD_OK;
}

dd_status rt_proc_run(const rt_proc_request* request, dd_arena* scratch, int32_t* exit_code, dd_error* error)
{
	*exit_code = -1;
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = run(request, scratch, exit_code, error);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status rt_proc_environment(dd_arena* arena, dd_view_string* environment)
{
	static const dd_string overrides[] = {DD_STR("GIT_NO_LAZY_FETCH=1")};
	return sys_environment_with(dd_view_string_make(overrides, sizeof overrides / sizeof overrides[0]), arena,
	                            environment);
}
