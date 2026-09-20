// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_seams.h"

#include "rt_alloc.h"
#include "rt_sys.h"
#include "rt_ui.h"

#include "libdesktop/sys/launch.h"
#include "libdesktop/web/client.h"

#include <string.h>

static dd_status production_run_process(void* ctx, const rt_proc_request* request, dd_arena* scratch,
                                        int32_t* exit_code, dd_error* error)
{
	(void)ctx;
	return rt_proc_run(request, scratch, exit_code, error);
}

static dd_status production_open_terminal(void* ctx, const dd_string folder, const dd_string command,
                                          const dd_string title, dd_error* error)
{
	(void)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	const dd_status st = sys_open_terminal(folder, command, title, &scratch, error);
	dd_arena_free(&scratch);
	return st;
}

// The most a registry or release answer may hold, and the longest its whole transfer may take: npm's larger package
// documents run to tens of megabytes, and a peer that trickles past either is given up on.
#define RT_FETCH_MAX_BYTES ((size_t)64 * 1024 * 1024)
#define RT_FETCH_MAX_HEADER_BYTES ((size_t)64 * 1024)
#define RT_FETCH_TOTAL_MS 120000u

// Registry and release checks read the HTTP status and a copy of the response body.
static dd_status production_fetch_text(void* ctx, const dd_string url, const sys_cancel* cancel, dd_arena* arena,
                                       int32_t* status, dd_string* body, dd_error* error)
{
	(void)ctx;
	*status = 0;
	*body = dd_string_make(NULL, 0);
	const web_param headers[] = {
		{dd_string_cstr("User-Agent"), dd_string_cstr("rethinkify (https://rethinkify.com)")},
		{dd_string_cstr("Accept"), dd_string_cstr("application/json")},
	};
	web_request request;
	memset(&request, 0, sizeof request);
	request.verb = WEB_GET;
	request.headers.p = headers;
	request.headers.len = sizeof headers / sizeof headers[0];
	request.max_response_bytes = RT_FETCH_MAX_BYTES;
	request.max_header_bytes = RT_FETCH_MAX_HEADER_BYTES;
	request.total_timeout_ms = RT_FETCH_TOTAL_MS;
	request.cancel = cancel;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 16 * 1024);
	dd_pack pack = dd_pack_alloc(rt_alloc());
	const web_response* response = NULL;
	const dd_status fetched = web_fetch(url, &request, &scratch, &pack, &response, error);
	dd_arena_free(&scratch);
	if (fetched != DD_OK) return fetched;

	const dd_view_u8 text = web_response_body(response);
	dd_status copied = DD_OK;
	if (text.len != 0)
	{
		const dd_slice_u8 storage = dd_arena_bytes(arena, text.len);
		copied = storage.p == NULL ? DD_NO_MEMORY : DD_OK;
		if (copied == DD_OK)
		{
			memcpy(storage.p, text.p, text.len);
			*body = dd_string_make(storage.p, storage.len);
		}
	}
	if (copied == DD_OK) *status = response->status;
	if (pack.allocated && response != NULL) dd_block_free(&response->block, rt_alloc());
	return copied;
}

static dd_status production_post(void* ctx, const uint64_t token, const int64_t value)
{
	(void)ctx;
	return rt_ui_post(token, value);
}

static const rt_seams production_table = {
	.ctx = NULL,
	.run_process = production_run_process,
	.open_terminal = production_open_terminal,
	.fetch_text = production_fetch_text,
	.post = production_post,
};

// The table in use is the production one until rt_seams_set copies another into installed. The pointer is written on
// the UI thread only, before any job starts or any test runs.
static rt_seams installed;
static const rt_seams* in_use = &production_table;

const rt_seams* rt_seams_get(void)
{
	return in_use;
}

void rt_seams_set(const rt_seams* seams)
{
	installed = *seams;
	in_use = &installed;
}

const rt_seams* rt_seams_production(void)
{
	return &production_table;
}
