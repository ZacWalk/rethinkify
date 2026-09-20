// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_projview.h"

#include "rt_alloc.h"
#include "rt_flow.h"
#include "rt_seams.h"

dd_status rt_projview_run(size_t index, rt_project_action action)
{
	rt_project project;
	if (!rt_projects_at(index, &project)) return DD_NOT_FOUND;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 4096);
	dd_string command = {0};
	dd_status status = rt_projects_command(index, action, &arena, &command);
	if (status == DD_OK && action != RT_PROJECT_CONSOLE && command.len == 0) status = DD_NOT_FOUND;
	dd_error error = {0};
	const rt_seams* seams = rt_seams_get();
	if (status == DD_OK) status = seams->open_terminal(seams->ctx, project.folder, command, project.name, &error);
	if (status != DD_OK)
	{
		ld_string_buf b = ld_string_buf_make(dd_arena_bytes(&arena, 512));
		ld_string_buf_add(&b, status == DD_NOT_FOUND ? dd_string_cstr("Nothing to run for ")
		                                             : dd_string_cstr("Could not start "));
		ld_string_buf_add(&b, project.name);
		if (error.text[0] != 0)
		{
			ld_string_buf_add(&b, dd_string_cstr(": "));
			ld_string_buf_add(&b, dd_string_cstr(error.text));
		}
		rt_flow_message(ld_string_buf_text(&b));
	}
	dd_arena_free(&arena);
	return status;
}
