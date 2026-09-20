// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the program's entry point and its callbacks. main runs the platform's loop with rt_start and rt_stop: start
// reads the command line and opens the window (rt_ui.h), and stop saves what the window holds. The timers and the job
// deliveries reach their modules from here, and the shell's question is a modal dialog of its own view. The console modes'
// start and the window's place and settings at start and exit are here too.

#include "rt_main.h"

#include "rt_app.h"
#include "rt_cli.h"
#include "rt_explore_view.h"
#include "rt_explore_wire.h"
#include "rt_path.h"
#include "rt_queue.h"
#include "rt_sys.h"
#include "rt_ui.h"
#include "rt_util.h"

#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/resources.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/web/crash.h"

#include <ctype.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum
{
	// An activation asks git again once its last status run is older than this (C++ activate's five seconds).
	RT_MAIN_GIT_STALE_MS = 5000,
	// The About document's text: well above what the shortcuts take.
	RT_MAIN_ABOUT_BYTES = 64 * 1024,
	// The Windows placement the C++ program saves: a WINDOWPLACEMENT, 44 bytes on 64-bit Windows.
	RT_MAIN_PLACEMENT_BYTES = 44,
	// The screens a placement is read against, and the largest coordinate a saved place may hold (anything beyond is garbage).
	RT_MAIN_MONITORS = 16,
	RT_MAIN_COORD_MAX = 1000000,
	// The crash report's text, and the storage its system and user fields are read into.
	RT_MAIN_CRASH_CHUNK = 4096,
	RT_MAIN_CRASH_RUN_BYTES = 512,
	RT_MAIN_CRASH_TEXT_BYTES = 1024,
	RT_MAIN_CRASH_FIELD_BYTES = 64,
	RT_MAIN_USER_NAME_BYTES = 1024,
};
// ---- The window's place and the settings it starts with -------------------------------------------------------------------

static uint32_t get_u32(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_u32(uint8_t* p, const uint32_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

// A 32-bit field of a placement, as the signed value its bytes hold.
static int64_t get_signed(const uint8_t* p)
{
	const uint32_t u = get_u32(p);
	return u <= INT32_MAX ? (int64_t)u : (int64_t)u - ((int64_t)UINT32_MAX + 1);
}

// The area two rectangles share, or 0 where they do not meet.
static int64_t rect_overlap(const ld_rect a, const ld_rect b)
{
	const int64_t width = (int64_t)(a.right < b.right ? a.right : b.right) - (a.left > b.left ? a.left : b.left);
	const int64_t height = (int64_t)(a.bottom < b.bottom ? a.bottom : b.bottom) - (a.top > b.top ? a.top : b.top);
	return width > 0 && height > 0 ? width * height : 0;
}

// The squared distance between two rectangles: 0 where they touch or overlap.
static int64_t rect_gap(const ld_rect a, const ld_rect b)
{
	int64_t dx = (int64_t)b.left - a.right;
	if ((int64_t)a.left - b.right > dx) dx = (int64_t)a.left - b.right;
	if (dx < 0) dx = 0;
	int64_t dy = (int64_t)b.top - a.bottom;
	if ((int64_t)a.top - b.bottom > dy) dy = (int64_t)a.top - b.bottom;
	if (dy < 0) dy = 0;
	return dx * dx + dy * dy;
}

// The screen a rectangle is on most of, or else the one nearest it: where Windows' MonitorFromRect puts a window.
static bool monitor_on(const ld_rect rect, pf_monitor* out)
{
	pf_monitor monitors[RT_MAIN_MONITORS];
	size_t count = 0;
	pf_monitor_slice slice = {monitors, RT_MAIN_MONITORS};
	const dd_status status = pf_monitors(slice, &count);
	if ((status != DD_OK && status != DD_TOO_SMALL) || count == 0) return false;
	if (count > RT_MAIN_MONITORS) count = RT_MAIN_MONITORS;
	size_t best = count;
	int64_t best_overlap = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const int64_t overlap = rect_overlap(rect, monitors[i].bounds);
		if (overlap > best_overlap)
		{
			best_overlap = overlap;
			best = i;
		}
	}
	if (best == count)
	{
		int64_t best_gap = 0;
		for (size_t i = 0; i < count; ++i)
		{
			const int64_t gap = rect_gap(rect, monitors[i].bounds);
			if (best == count || gap < best_gap)
			{
				best_gap = gap;
				best = i;
			}
		}
	}
	*out = monitors[best];
	return true;
}

// Windows keeps a place in workspace coordinates: the screen's, less the work area's offset on the screen it is on.
static void workspace_offset(const ld_rect rect, int32_t* dx, int32_t* dy)
{
	pf_monitor screen;
	*dx = 0;
	*dy = 0;
	if (!monitor_on(rect, &screen)) return;
	*dx = screen.work.left - screen.bounds.left;
	*dy = screen.work.top - screen.bounds.top;
}

// The scale of the primary screen, which a place saved in points is read at.
static double primary_scale(void)
{
	pf_monitor primary[1];
	size_t count = 0;
	pf_monitor_slice slice = {primary, 1};
	const dd_status status = pf_monitors(slice, &count);
	return (status == DD_OK || status == DD_TOO_SMALL) && count != 0 && primary[0].scale > 0.0 ? primary[0].scale : 1.0;
}

// A length in points as pixels at a scale, and back, each rounded half away from zero.
static int32_t to_pixels(const int32_t points, const double scale)
{
	const double value = points * scale;
	return (int32_t)(value < 0.0 ? value - 0.5 : value + 0.5);
}

static int32_t to_points(const int32_t pixels, const double scale)
{
	const double value = pixels / scale;
	return (int32_t)(value < 0.0 ? value - 0.5 : value + 0.5);
}

// Five whole numbers, separated by spaces, as the text placement writes them. False for any other text.
static bool parse_numbers(const dd_string text, int64_t* values, const size_t count)
{
	size_t at = 0;
	for (size_t n = 0; n < count; ++n)
	{
		while (at < text.len && text.p[at] == ' ') ++at;
		const bool negative = at < text.len && text.p[at] == '-';
		if (negative) ++at;
		if (at >= text.len || text.p[at] < '0' || text.p[at] > '9') return false;
		int64_t value = 0;
		while (at < text.len && text.p[at] >= '0' && text.p[at] <= '9')
		{
			const int64_t digit = text.p[at] - '0';
			if (value > (RT_MAIN_COORD_MAX - digit) / 10) return false;
			value = value * 10 + digit;
			++at;
		}
		values[n] = negative ? -value : value;
	}
	while (at < text.len && text.p[at] == ' ') ++at;
	return at == text.len;
}

// The place a Windows placement holds: its restore rectangle, in the workspace's coordinates, which GetWindowPlacement gives.
static bool read_windows_placement(const sys_settings* settings, pf_placement* out)
{
	uint8_t storage[RT_MAIN_PLACEMENT_BYTES];
	dd_view_u8 value = {NULL, 0};
	if (sys_settings_get_bytes(settings, dd_string_cstr(""), dd_string_cstr("window_rect"),
	                           dd_slice_u8_make(storage, sizeof storage), &value, NULL) != DD_OK ||
	    value.len != RT_MAIN_PLACEMENT_BYTES || get_u32(value.p) != RT_MAIN_PLACEMENT_BYTES)
		return false;
	const uint32_t show = get_u32(value.p + 8);
	const int64_t left = get_signed(value.p + 28);
	const int64_t top = get_signed(value.p + 32);
	const int64_t right = get_signed(value.p + 36);
	const int64_t bottom = get_signed(value.p + 40);
	if (left >= right || top >= bottom || right > RT_MAIN_COORD_MAX || bottom > RT_MAIN_COORD_MAX) return false;
	if (left < -RT_MAIN_COORD_MAX || top < -RT_MAIN_COORD_MAX) return false;
	const ld_rect saved = {(int32_t)left, (int32_t)top, (int32_t)right, (int32_t)bottom};
	int32_t dx = 0;
	int32_t dy = 0;
	workspace_offset(saved, &dx, &dy);
	out->bounds = (ld_rect){saved.left + dx, saved.top + dy, saved.right + dx, saved.bottom + dy};
	out->maximised = show == 3; // SW_SHOWMAXIMIZED
	out->valid = true;
	return true;
}

// The place a text placement holds, "x y width height maximised", in points, read at the primary screen's scale.
static bool read_text_placement(const sys_settings* settings, pf_placement* out)
{
	uint8_t storage[256];
	dd_string value = dd_string_make(NULL, 0);
	if (sys_settings_get_text(settings, dd_string_cstr(""), dd_string_cstr("window_placement"),
	                          dd_slice_u8_make(storage, sizeof storage), &value, NULL) != DD_OK)
		return false;
	int64_t numbers[5];
	if (!parse_numbers(value, numbers, 5) || numbers[2] <= 0 || numbers[3] <= 0) return false;
	const double scale = primary_scale();
	const int32_t x = to_pixels((int32_t)numbers[0], scale);
	const int32_t y = to_pixels((int32_t)numbers[1], scale);
	out->bounds = (ld_rect){x, y, x + to_pixels((int32_t)numbers[2], scale), y + to_pixels((int32_t)numbers[3], scale)};
	out->maximised = numbers[4] != 0;
	out->valid = true;
	return true;
}

// The window's place as the store keeps it: Windows' placement bytes, and elsewhere the place in points.
static bool read_placement(pf_placement* out)
{
	sys_settings* settings = pf_settings();
	if (settings == NULL) return false;
	return rt_host_is_windows() ? read_windows_placement(settings, out) : read_text_placement(settings, out);
}

// The settings a missing value gives, as rt_settings.c reads them.
static void settings_defaults(rt_settings* s)
{
	s->text_size = RT_FONT_TEXT_DEFAULT;
	s->list_size = RT_FONT_LIST_DEFAULT;
	s->panel_ratio = 0.2;
	s->review_ratio = 0.28;
	s->sidebar_overview = false;
	s->projects_expanded = true;
	s->check_dependencies_online = false;
	s->send_crash_reports = true;
	s->word_wrap = true;
	s->navigate = true;
	s->spell_check = RT_SPELL_AUTO;
}

// Reads the settings and the session from the platform's store. A store that cannot be read leaves the defaults.
static dd_status load_settings(rt_app* app)
{
	settings_defaults(&app->settings);
	if (app->ini == NULL) return DD_OK;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (rt_settings_load(app->ini, &app->settings, &app->session, &error) == DD_OK) return DD_OK;
	settings_defaults(&app->settings);
	rt_session_free(&app->session);
	return rt_session_init(&app->session);
}

// The view state the settings give at start, as C++'s load_settings sets it. Word wrap and Navigate are read from the settings
// by the views, so only the sidebar's state and the Navigate mode are set here.
static void settings_to_state(rt_app* app)
{
	app->sidebar.projects_expanded = app->settings.projects_expanded;
	rt_flow_set_navigating(app->settings.navigate);
}

// Whether word is text, ignoring the case of its letters, as the command line's words are read.
static bool icase_equal(const dd_string word, const char* text)
{
	const size_t n = strlen(text);
	if (word.len != n) return false;
	for (size_t i = 0; i < n; ++i)
		if (tolower(word.p[i]) != tolower((unsigned char)text[i])) return false;
	return true;
}

// A self-test run is started by /test or --test, and its crash reports are not sent (C++ _self_test).
static bool self_test_args(const dd_view_string args)
{
	for (size_t i = 0; i < args.len; ++i)
		if (icase_equal(args.p[i], "/test") || icase_equal(args.p[i], "--test")) return true;
	return false;
}

// NDEBUG's configuration, as C++'s crash_report_text reads it: the build defines RETHINKIFY_CONFIG for each configuration.
static const char* crash_config(void)
{
	return RETHINKIFY_CONFIG;
}

// The text a crash report carries about this run: the release and whether reports are sent, then the system and an id of the
// user, the CRC-32C of the user's name in hex.
static dd_status crash_text(dd_arena* arena, const bool reports, dd_string* out)
{
	size_t run_len = 0;
	dd_slice_u8 run_storage = dd_arena_bytes(arena, RT_MAIN_CRASH_RUN_BYTES);
	if (run_storage.p == NULL) return DD_NO_MEMORY;
	dd_status status = web_crash_run_text(dd_string_cstr(RETHINKIFY_VERSION), dd_string_cstr(""), reports, run_storage,
	                                      &run_len);
	if (status == DD_TOO_SMALL)
	{
		run_storage = dd_arena_bytes(arena, run_len);
		if (run_storage.p == NULL) return DD_NO_MEMORY;
		status = web_crash_run_text(dd_string_cstr(RETHINKIFY_VERSION), dd_string_cstr(""), reports, run_storage,
		                            &run_len);
	}
	if (status != DD_OK) return status;
	const dd_string run = dd_string_make(run_storage.p, run_len);

	uint8_t os_storage[RT_MAIN_CRASH_FIELD_BYTES];
	dd_string os = dd_string_make(NULL, 0);
	if (sys_os_version(dd_slice_u8_make(os_storage, sizeof os_storage), &os) != DD_OK) os = dd_string_make(NULL, 0);

	uint8_t name_storage[RT_MAIN_USER_NAME_BYTES];
	dd_string name = dd_string_make(NULL, 0);
	if (sys_user_name(dd_slice_u8_make(name_storage, sizeof name_storage), &name) != DD_OK)
		name = dd_string_make(NULL, 0);
	const uint32_t crc = txt_number_crc32c(dd_view_u8_make(name.p, name.len));
	uint8_t id_storage[16];
	size_t id_len = 0;
	status = txt_str_to_hex_u32(crc, false, dd_slice_u8_make(id_storage, sizeof id_storage), &id_len);
	if (status != DD_OK) return status;
	const dd_string id = dd_string_make(id_storage, id_len);

	const dd_slice_u8 storage = dd_arena_bytes(arena, RT_MAIN_CRASH_TEXT_BYTES + run_len);
	if (storage.p == NULL) return DD_NO_MEMORY;
	ld_string_buf b = ld_string_buf_make(storage);
	ld_string_buf_add(&b, run);
	ld_string_buf_add(&b, dd_string_cstr("\nSystem: "));
	ld_string_buf_add(&b, os);
	ld_string_buf_add(&b, dd_string_cstr(sizeof(void*) == 8 ? " 64-bit " : " 32-bit "));
	ld_string_buf_add(&b, dd_string_cstr(crash_config()));
	ld_string_buf_add(&b, dd_string_cstr("\nId: "));
	ld_string_buf_add(&b, id);
	if (b.truncated) return DD_LIMIT;
	*out = ld_string_buf_text(&b);
	return DD_OK;
}

// Gives the platform this run's crash report text; the platform copies it.
static void set_crash_text(const bool reports)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_MAIN_CRASH_CHUNK);
	dd_string text = dd_string_make(NULL, 0);
	if (crash_text(&arena, reports, &text) == DD_OK) sys_crash_set_text(text);
	dd_arena_free(&arena);
}

dd_status rt_start(void* ctx, const pf_start* start)
{
	(void)ctx;
	rt_app* app = rt_state();
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_status status = rt_jobs_start(&app->jobs, 0, &error);
	if (status != DD_OK) return status;
	status = rt_session_init(&app->session);
	if (status != DD_OK) return status;

	ui_agent_command_line line;
	ui_agent_command_line_parse(start->args, &line);
	ui_agent_options options;
	memset(&options, 0, sizeof options);
	ui_agent_command_line_options(&line, &options);
	const bool agent = start->agent || rt_cli_is_agent(start->args);
	app->shell.self_test = self_test_args(start->args);
	// Set before any work, as C++'s run_console_mode and init set it, so that a crash in this run is reported with it.
	set_crash_text(!app->shell.self_test && (!agent || options.allow.network));

	// libdesktop serves a -tool: call once the program has started, with no window of its own.
	if (line.tool.len != 0) return DD_OK;

	const int32_t console = rt_cli_run(start->args);
	if (console >= 0)
	{
		app->shell.console_mode = true;
		app->shell.console_exit_code = console;
		pf_quit(console);
		return DD_OK;
	}

	app->ini = pf_settings();
	status = load_settings(app);
	if (status != DD_OK) return status;

	// An agent's window is out of sight unless its session asks to see it, and it is drawn by the software renderer then.
	const bool unseen = agent && options.presence != UI_AGENT_PRESENCE_VISIBLE;
	pf_placement placement;
	memset(&placement, 0, sizeof placement);
	const bool placed = !agent && read_placement(&placement);
	status = rt_ui_open(unseen, placed ? &placement : NULL);
	if (status != DD_OK) return status;

	// No path argument is an empty argument: the flow then starts on the session's own folder and document.
	dd_string argument = dd_string_make(NULL, 0);
	(void)rt_cli_path_argument(start->args, &argument);
	status = rt_flow_start(argument, agent);
	if (status != DD_OK) return status;
	settings_to_state(app);
	rt_flow_set_focus(RT_FOCUS_TEXT);

	if (agent)
	{
		app->agent.allow = options.allow;
		app->agent.started = true;
	}
	else
	{
		const dd_status queued = rt_crash_start();
		if (queued != DD_OK)
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("queue crash reports"), dd_status_name(queued));
	}
	(void)rt_updates_startup(agent);
	rt_ui_request_sync();
	return DD_OK;
}

// The monotonic clock, in milliseconds.
static uint64_t now_ms(void)
{
	return sys_monotonic_ns() / UINT64_C(1000000);
}

void rt_main_activated(void)
{
	rt_shell_state* shell = &rt_state()->shell;
	const uint64_t now = now_ms();
	if (now - shell->git_refreshed_ms <= (uint64_t)RT_MAIN_GIT_STALE_MS) return;
	if (rt_workspace_status() == DD_OK) shell->git_refreshed_ms = now;
}
// The place as Windows keeps one: the restore rectangle in the workspace's coordinates, with the show command. A store that
// refuses the bytes keeps the place it had.
static void save_windows_placement(sys_settings* settings, const pf_placement* placement)
{
	int32_t dx = 0;
	int32_t dy = 0;
	workspace_offset(placement->bounds, &dx, &dy);
	const ld_rect rect = {placement->bounds.left - dx, placement->bounds.top - dy, placement->bounds.right - dx,
	                      placement->bounds.bottom - dy};
	uint8_t bytes[RT_MAIN_PLACEMENT_BYTES];
	memset(bytes, 0, sizeof bytes);
	put_u32(bytes + 0, RT_MAIN_PLACEMENT_BYTES);
	put_u32(bytes + 8, placement->maximised ? 3u : 1u); // SW_SHOWMAXIMIZED, else SW_SHOWNORMAL
	// The minimised and maximised positions, which a window that was never either keeps as none.
	put_u32(bytes + 12, UINT32_MAX);
	put_u32(bytes + 16, UINT32_MAX);
	put_u32(bytes + 20, UINT32_MAX);
	put_u32(bytes + 24, UINT32_MAX);
	put_u32(bytes + 28, (uint32_t)rect.left);
	put_u32(bytes + 32, (uint32_t)rect.top);
	put_u32(bytes + 36, (uint32_t)rect.right);
	put_u32(bytes + 40, (uint32_t)rect.bottom);
	const dd_view_u8 value = {bytes, sizeof bytes};
	(void)sys_settings_set_bytes(settings, dd_string_cstr(""), dd_string_cstr("window_rect"), value);
}

// The place as text, "x y width height maximised", in points at the scale of the screen it is on. A store that refuses the
// text keeps the place it had.
static void save_text_placement(sys_settings* settings, const pf_placement* placement)
{
	pf_monitor screen;
	const double scale = monitor_on(placement->bounds, &screen) && screen.scale > 0.0 ? screen.scale : 1.0;
	const ld_rect rect = placement->bounds;
	char text[64];
	snprintf(text, sizeof text, "%" PRId32 " %" PRId32 " %" PRId32 " %" PRId32 " %d", to_points(rect.left, scale),
	         to_points(rect.top, scale), to_points(rect.right - rect.left, scale),
	         to_points(rect.bottom - rect.top, scale), placement->maximised ? 1 : 0);
	(void)sys_settings_set_text(settings, dd_string_cstr(""), dd_string_cstr("window_placement"), dd_string_cstr(text));
}

// Keeps the window's place in the store, where the next run opens it. Nothing is kept for a place the window does not have.
static void save_placement(const pf_placement* placement)
{
	sys_settings* settings = pf_settings();
	if (settings == NULL || !placement->valid) return;
	if (rt_host_is_windows()) save_windows_placement(settings, placement);
	else save_text_placement(settings, placement);
}

// The startup folder and document, as C++'s save_config keeps them: the workspace's folder, and the active document's path
// when it has one. A failed copy keeps what the session held.
static void remember_startup(rt_app* app)
{
	const dd_string root = rt_flow_root();
	if (root.len != 0) (void)rt_text_list_push(&app->session.startup_folder, root);
	const rt_doc* active = rt_docs_active(&app->docs);
	if (active != NULL && rt_path_is_usable(rt_doc_path(active)))
		(void)rt_text_list_push(&app->session.startup_document, rt_doc_path(active));
}

// Writes the settings and the session to the platform's store. A store that refuses the write keeps the values it had, which
// the next run reads.
static void save_settings(rt_app* app)
{
	if (app->ini == NULL) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	(void)rt_settings_save(app->ini, &app->settings, &app->session, &error);
}

// What the window holds at its close, saved as C++'s can_exit and save_config save it: out of full screen, the place, the
// sidebar's split and its flags, the startup folder and document, and the settings. An agent's session keeps them in memory.
static void save_at_exit(rt_app* app)
{
	if (app->flow.full_screen) rt_flow_set_full_screen(false);
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(RT_WINDOW_MAIN, &info) == DD_OK) save_placement(&info.placement);
	const double ratio = rt_ui_sidebar_ratio();
	if (ratio > 0.0) rt_chrome_set_split_ratio(app->sidebar.tab == RT_TAB_REVIEW, ratio);
	app->settings.projects_expanded = app->sidebar.projects_expanded;
	remember_startup(app);
	save_settings(app);
}
// Frees the open documents, which the process holds until it ends.
static void free_documents(rt_docs* docs)
{
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = docs->slot[i];
		if (doc != NULL) rt_doc_free(rt_docs_remove(docs, doc));
	}
}

// Frees what the modules hold for the session, once the jobs have stopped and no job reads it. Each state is left empty
// rather than pointing at what was freed. The review lets go of the indexes' versions here, before rt_index_stop and
// rt_rindex_stop release their own, so the last release frees each.
static void free_module_memory(rt_app* app)
{
	rt_review_stop();
	rt_changes_free();
	rt_flow_free();
	rt_queue_free();
	rt_mcp_free();
	rt_address_free();
	rt_search_free();
	rt_tree_free();
	rt_workspace_reset();
	rt_git_reset();
	dd_arena_free(&app->history.text);
	app->history.git = (dd_string){0};
	app->history.located = false;
	rt_block_free(app->projects.block);
	app->projects.block = NULL;
	app->projects.count = 0;
	dd_arena_free(&app->cmake.cache);
	app->cmake.vs_install = (dd_string){0};
	app->cmake.vs_searched = false;
	dd_arena_free(&app->deps.verdicts);
	app->deps.cached = NULL;
	app->deps.pending = NULL;
	app->deps.spare = NULL;
	app->deps.verdict_count = 0;
	dd_arena_free(&app->disk.expanded_text);
	app->disk.expanded = NULL;
	app->disk.expanded_count = 0;
	app->disk.expanded_cap = 0;
	dd_arena_free(&app->refs.answer);
	app->refs.hits = (rt_ref_list){0};
}

// Ends the open question: closes its state before the answer runs, so that an answer may ask another.
static void question_finish(rt_answer answer)
{
	rt_shell_state* shell = &rt_state()->shell;
	if (!shell->question_open) return;
	const rt_answer_fn answer_fn = shell->question_answer;
	void* const ctx = shell->question_ctx;
	shell->question_open = false;
	shell->question_answered = false;
	shell->question_answer = NULL;
	shell->question_ctx = NULL;
	rt_ui_set_modal(false);
	if (answer_fn != NULL) answer_fn(ctx, answer);
}

void rt_stop(void* ctx)
{
	(void)ctx;
	rt_app* app = rt_state();
	// A question still open is answered as a close from outside answers it, before the window's state is read. An answer that
	// asks another leaves it unshown, so it is closed here.
	if (app->shell.question_open)
	{
		ui_view_close(&app->shell.question.view);
		rt_main_answer(RT_ANSWER_CANCEL);
		if (app->shell.question_open) question_finish(RT_ANSWER_CANCEL);
	}
	if (!app->shell.console_mode && pf_window_exists(RT_WINDOW_MAIN)) save_at_exit(app);
	rt_jobs_stop(&app->jobs);
	free_module_memory(app);
	dd_arena_free(&app->updates.text);
	dd_arena_free(&app->updates.messages);
	if (!rt_input_is_free(&app->edit.format_input)) rt_input_release(&app->edit.format_input);
	dd_arena_free(&app->edit.scratch);
	rt_explore_free();
	rt_history_free();
	rt_explore_view_free();
	rt_sidebar_free();
	rt_explore_wire_free();
	rt_cparse_free();
	rt_index_stop();
	rt_rindex_stop();
	rt_resolve_stop();
	rt_find_stop();
	rt_quick_free();
	rt_cli_free();
	dd_arena_free(&app->docview.hooks);
	free_documents(&app->docs);
	rt_session_free(&app->session);
	app->ini = NULL;
}
void rt_on_timer(const uint32_t timer)
{
	switch (timer)
	{
	case RT_ACT_SHELL_TIMER_SEARCH: rt_search_timer(); break;
	case RT_ACT_SHELL_TIMER_REVIEW: rt_review_timer(); break;
	default: break;
	}
}

// The reverse index's delivery: rt_rindex.h does not declare it yet.
void rt_rindex_job_done(rt_ticket ticket, const dd_block* result);

rt_job_done_fn rt_main_job_done_of(const rt_job_kind kind)
{
	switch (kind)
	{
	case RT_JOB_INDEX: return rt_index_job_done;
	case RT_JOB_REVERSE: return rt_rindex_job_done;
	case RT_JOB_SEARCH: return rt_search_job_done;
	case RT_JOB_QUICK: return rt_quick_job_done;
	case RT_JOB_LOAD: return rt_flow_job_done;
	case RT_JOB_SYMBOLS: return rt_cparse_job_done;
	case RT_JOB_GIT: return rt_workspace_job_done;
	case RT_JOB_TRENDS: return rt_trends_job_done;
	case RT_JOB_EXPLORE: return rt_explore_job_done;
	case RT_JOB_REVIEW: return rt_review_job_done;
	case RT_JOB_CHANGES: return rt_changes_job_done;
	case RT_JOB_DISK: return rt_disk_job_done;
	case RT_JOB_PROJECTS: return rt_projects_job_done;
	case RT_JOB_DEPENDENCIES: return rt_deps_job_done;
	case RT_JOB_UPDATES: return rt_updates_job_done;
	case RT_JOB_HISTORY: return rt_git_job_done;
	case RT_JOB_TIMELINE: return rt_history_job_done;
	case RT_JOB_CHECKPOINT: return rt_review_checkpoint_job_done;
	case RT_JOB_FORMAT: return rt_edit_format_done;
	case RT_JOB_CRASH: return rt_crash_job_done;
	case RT_JOB_COUNT: break;
	}
	return NULL;
}

void rt_on_job_done(const rt_job_kind kind)
{
	const rt_job_done_fn done = rt_main_job_done_of(kind);
	if (done == NULL) return;
	rt_ticket ticket;
	const dd_block* result = NULL;
	while (rt_job_take(&rt_state()->jobs, kind, &ticket, &result))
	{
		done(ticket, result);
		// C++ reads a shown file's changes again when the file has loaded; a read refused now is taken at the next change.
		if (kind == RT_JOB_LOAD) (void)rt_changes_refresh();
	}
}

// The About document's text, as C++'s make_about_text writes it: each command that has a key, in the table's order, with its
// keys and its description.
dd_status rt_main_about_text(dd_arena* arena, dd_string* out)
{
	const dd_slice_u8 storage = dd_arena_bytes(arena, RT_MAIN_ABOUT_BYTES);
	if (storage.p == NULL) return DD_NO_MEMORY;
	ld_string_buf b = ld_string_buf_make(storage);
	ld_string_buf_add(&b, dd_string_cstr("# Rethinkify\n\nVersion "));
	ld_string_buf_add(&b, dd_string_cstr(RETHINKIFY_VERSION));
	ld_string_buf_add(
		&b,
		dd_string_cstr("\n\n*Rethinkify \xE2\x80\x94 a fast native polyglot code navigator, Change Observatory, diff "
	                   "reviewer and editor by Zac Walker ([rethinkify.com](https://rethinkify.com))*\n\n"
	                   "## Keyboard Shortcuts\n\n"));
	size_t count = 0;
	const ui_command* table = rt_cmd_table(&count);
	uint8_t key[64];
	for (size_t i = 0; i < count; ++i)
	{
		const ui_command* command = &table[i];
		if (command->keys[0] == 0) continue;
		ld_string_buf_add(&b, dd_string_cstr("- **"));
		if (command->chord != 0)
		{
			ld_string_buf_add(&b, ui_key_text(command->chord, dd_slice_u8_make(key, sizeof key)));
			ld_string_buf_add(&b, dd_string_cstr(" "));
		}
		ld_string_buf_add(&b, ui_key_text(command->keys[0], dd_slice_u8_make(key, sizeof key)));
		for (size_t k = 1; k < UI_COMMAND_KEYS && command->keys[k] != 0; ++k)
		{
			ld_string_buf_add(&b, dd_string_cstr(" or "));
			ld_string_buf_add(&b, ui_key_text(command->keys[k], dd_slice_u8_make(key, sizeof key)));
		}
		ld_string_buf_add(&b, dd_string_cstr("** "));
		ld_string_buf_add(&b, command->tooltip);
		ld_string_buf_add(&b, dd_string_cstr("\n"));
	}
	ld_string_buf_add(&b, dd_string_cstr("\n*Hold Shift with navigation keys to extend selection.*\n"));
	if (b.truncated) return DD_LIMIT;
	*out = ld_string_buf_text(&b);
	return DD_OK;
}

// The folder a generated document is written beside, as C++'s save_folder names it: the open document's folder, else the
// workspace's, else the working folder.
static dd_status save_folder(dd_arena* arena, dd_string* folder)
{
	const rt_doc* active = rt_docs_active(&rt_state()->docs);
	if (active != NULL && rt_path_is_usable(rt_doc_path(active)))
	{
		*folder = rt_path_parent(rt_doc_path(active));
		return DD_OK;
	}
	const dd_string root = rt_flow_root();
	if (root.len != 0)
	{
		*folder = root;
		return DD_OK;
	}
	const dd_slice_u8 storage = dd_arena_bytes(arena, RT_PATH_MAX);
	if (storage.p == NULL) return DD_NO_MEMORY;
	dd_string current;
	dd_error error;
	const dd_status status = sys_folder_path(SYS_FOLDER_CURRENT, rt_sys_storage(storage), &current, &error);
	if (status != DD_OK) return rt_ld_status(status);
	*folder = rt_ld_text(current);
	return DD_OK;
}

// Shows content as the generated document name beside the save folder (C++ show_generated_document). A document whose path
// cannot be made is not shown, as C++ shows none without one.
static void show_generated(dd_arena* arena, const dd_string name, const dd_string content)
{
	dd_string folder = dd_string_make(NULL, 0);
	dd_string path = dd_string_make(NULL, 0);
	if (save_folder(arena, &folder) != DD_OK) return;
	if (rt_path_join(arena, folder, name, &path) != DD_OK) return;
	// A write the flow refuses leaves the window as it was.
	if (rt_flow_show_generated(path, content) != DD_OK) return;
}

void rt_main_show_about(void)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 4096);
	dd_string content = dd_string_make(NULL, 0);
	if (rt_main_about_text(&arena, &content) == DD_OK) show_generated(&arena, dd_string_cstr("about.md"), content);
	dd_arena_free(&arena);
}

// ---- The shell's question ---------------------------------------------------------------------------------------------

// clang-format off
static const ui_def question_def[] = {
	{.kind = UI_COLUMN, .children = 2, .id = RT_QUESTION_COLUMN, .pad = 16, .gap = 16, .state = offsetof(rt_question_view, column)},
	{.kind = UI_LABEL, .id = RT_QUESTION_TEXT, .width = 420, .state = offsetof(rt_question_view, text),
	 .buffer = offsetof(rt_question_view, text_buffer), .capacity = sizeof(((rt_question_view*)0)->text_buffer), .flags = UI_WRAP | UI_SELECTABLE},
	{.kind = UI_ROW, .children = 3, .id = RT_QUESTION_BUTTONS, .gap = 8, .align = UI_ALIGN_END, .state = offsetof(rt_question_view, buttons)},
	{.kind = UI_BUTTON, .id = RT_QUESTION_FIRST, .width = 88, .state = offsetof(rt_question_view, first),
	 .buffer = offsetof(rt_question_view, first_text), .capacity = sizeof(((rt_question_view*)0)->first_text), .flags = UI_PRIMARY},
	{.kind = UI_BUTTON, .id = RT_QUESTION_SECOND, .width = 88, .state = offsetof(rt_question_view, second),
	 .buffer = offsetof(rt_question_view, second_text), .capacity = sizeof(((rt_question_view*)0)->second_text)},
	{.kind = UI_BUTTON, .id = RT_QUESTION_THIRD, .width = 88, .state = offsetof(rt_question_view, third),
	 .buffer = offsetof(rt_question_view, third_text), .capacity = sizeof(((rt_question_view*)0)->third_text), .flags = UI_CANCEL},
};
// clang-format on

// The buttons of a style, left to right, with the answers they give; and the answer a close from outside gives.
typedef struct question_buttons
{
	const char* names[3];
	rt_answer answers[3];
	size_t count;
	rt_answer cancel;
} question_buttons;

static question_buttons buttons_of(const rt_ask style)
{
	question_buttons b;
	memset(&b, 0, sizeof b);
	switch (style)
	{
	case RT_ASK_OK:
		b = (question_buttons){{"OK", NULL, NULL}, {RT_ANSWER_OK, RT_ANSWER_OK, RT_ANSWER_OK}, 1, RT_ANSWER_OK};
		break;
	case RT_ASK_YES_NO:
		b = (question_buttons){{"Yes", "No", NULL}, {RT_ANSWER_YES, RT_ANSWER_NO, RT_ANSWER_NO}, 2, RT_ANSWER_NO};
		break;
	case RT_ASK_YES_NO_CANCEL:
		b = (question_buttons){{"Yes", "No", "Cancel"},
		                       {RT_ANSWER_YES, RT_ANSWER_NO, RT_ANSWER_CANCEL},
		                       3,
		                       RT_ANSWER_CANCEL};
		break;
	case RT_ASK_DOWNLOAD_LATER:
		b = (question_buttons){{"Download", "Later", NULL},
		                       {RT_ANSWER_YES, RT_ANSWER_NO, RT_ANSWER_NO},
		                       2,
		                       RT_ANSWER_NO};
		break;
	}
	return b;
}

// Copies text into a buffer of cap bytes, cut to fit, ending in a zero.
static void put_text(char* out, const size_t cap, const dd_string text)
{
	const size_t n = text.len < cap - 1 ? text.len : cap - 1;
	if (n > 0) memcpy(out, text.p, n);
	out[n] = '\0';
}

// A button pressed records its answer and closes the dialog; the answer is given once it has closed, when its block is the
// shell's again, so that the answer may ask another question. A close from outside gives the style's cancel.
static uint32_t question_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	rt_shell_state* shell = &rt_state()->shell;
	if (e->type == UI_EV_PRESS && e->id >= RT_QUESTION_FIRST && e->id <= RT_QUESTION_THIRD)
	{
		const question_buttons b = buttons_of(shell->question_style);
		const size_t index = (size_t)(e->id - RT_QUESTION_FIRST);
		if (index < b.count && shell->question_open && !shell->question_answered)
		{
			shell->question_answered = true;
			shell->question_given = b.answers[index];
		}
		ui_view_close(view);
		return UI_DONE;
	}
	if (e->type == UI_EV_CLOSED)
	{
		if (!shell->question_open) return UI_DONE;
		const rt_answer answer = shell->question_answered ? shell->question_given
		                                                  : buttons_of(shell->question_style).cancel;
		question_finish(answer);
		return UI_DONE;
	}
	return UI_DEFAULT;
}

bool rt_main_ask(const dd_string text, const rt_ask style, const rt_answer_fn answer, void* ctx)
{
	LD_CHECK(answer != NULL);
	rt_shell_state* shell = &rt_state()->shell;
	ui_window* window = rt_ui_window();
	if (shell->question_open || window == NULL) return false;
	rt_question_view* q = &shell->question;
	memset(q, 0, sizeof *q);
	q->view.def = question_def;
	q->view.count = (uint32_t)(sizeof question_def / sizeof question_def[0]);
	q->view.size = (uint32_t)sizeof *q;
	q->view.name = dd_string_cstr("question");
	put_text(q->text_buffer, sizeof q->text_buffer, text);
	const question_buttons b = buttons_of(style);
	char* const texts[3] = {q->first_text, q->second_text, q->third_text};
	for (size_t i = 0; i < b.count; ++i) put_text(texts[i], RT_MAIN_BUTTON_TEXT, dd_string_cstr(b.names[i]));
	shell->question_open = true;
	shell->question_answered = false;
	shell->question_style = style;
	shell->question_answer = answer;
	shell->question_ctx = ctx;
	const ui_dialog_desc desc = {.title = dd_string_cstr("Rethinkify"), .flags = (uint32_t)UI_DIALOG_MODAL};
	if (ui_dialog_show(window, &q->view, question_fn, NULL, &desc) != DD_OK)
	{
		shell->question_open = false;
		shell->question_answer = NULL;
		shell->question_ctx = NULL;
		return false;
	}
	ui_show(&q->view, RT_QUESTION_SECOND, b.count >= 2);
	ui_show(&q->view, RT_QUESTION_THIRD, b.count >= 3);
	rt_ui_set_modal(true);
	return true;
}

bool rt_main_question_open(void)
{
	return rt_state()->shell.question_open;
}

void rt_main_answer(const rt_answer answer)
{
	rt_shell_state* shell = &rt_state()->shell;
	if (!shell->question_open) return;
	const rt_answer_fn answer_fn = shell->question_answer;
	void* const ctx = shell->question_ctx;
	shell->question_open = false;
	shell->question_answered = false;
	shell->question_answer = NULL;
	shell->question_ctx = NULL;
	rt_ui_set_modal(false);
	if (ui_view_shown(&shell->question.view)) ui_view_close(&shell->question.view);
	if (answer_fn != NULL) answer_fn(ctx, answer);
}
