// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's entry point. Kept apart from rt_main.c so rethinkify_tests links rt_main.c with its own main.

#include "rt_alloc.h"
#include "rt_app.h"
#include "rt_main.h"
#include "rt_mcp.h"
#include "rt_ui.h"

#include "libdesktop/platform.h"
#include "libdesktop/sys/resources.h"

#include <string.h>

int main(void)
{
	pf_config config;
	memset(&config, 0, sizeof config);
	config.name = dd_string_cstr("rethinkify");
	config.crash_reports = true;
	config.app_id = dd_string_cstr("rethinkify");
	config.alloc = rt_alloc();
	config.ui = rt_ui_app();
	config.agent = rt_mcp_table();
	config.render = PF_RENDER_SOFTWARE_DEFAULT;
	config.data_place = PF_DATA_BESIDE_PROGRAM;
	// The icon font the chrome's glyphs are drawn in: the one the build embeds, named for its internal family.
	config.fonts.icon_font = sys_resource_bytes(dd_string_cstr("icons.ttf"));
	config.fonts.icons = dd_string_cstr("FluentSystemIcons-Resizable");
	pf_app app;
	memset(&app, 0, sizeof app);
	app.start = rt_start;
	app.stop = rt_stop;
	const int code = pf_run(&config, &app);
	return rt_state()->shell.console_mode ? rt_state()->shell.console_exit_code : code;
}
