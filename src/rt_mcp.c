// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP2. The agent: the application's table for libdesktop's agent session, and the twelve tools of app_mcp.cpp, with
// their names, titles, descriptions, schemas, annotations, arguments, results and errors. A result is written into its
// call's own storage. A call that waits for its answer copies the arguments the answer reads into rt_app.agent. Where a
// result needs what another package does not declare yet, the handler says so and answers with what the declared API gives.
#include "rt_mcp.h"

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_cmd.h"
#include "rt_code.h"
#include "rt_cparse.h"
#include "rt_explore.h"
#include "rt_explore_view.h"
#include "rt_explore_wire.h"
#include "rt_flow.h"
#include "rt_index.h"
#include "rt_main.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_refs.h"
#include "rt_review.h"
#include "rt_review_model.h"
#include "rt_search.h"
#include "rt_sidebar.h"
#include "rt_signals.h"
#include "rt_sys.h"
#include "rt_ui.h"
#include "rt_workspace.h"

#include "libdesktop/base.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/ui.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RETHINKIFY_VERSION
#define RETHINKIFY_VERSION "1.2.0"
#endif

// What the file system holds at a path, as platform::exists and platform::is_directory read it.
enum
{
	RT_MCP_NO_PATH = 0,
	RT_MCP_PATH_FILE,
	RT_MCP_PATH_FOLDER,
};

// A row of the symbols tool: a symbol of the index or of the active document, with what its sort and its output read.
typedef struct rt_mcp_symbol
{
	const rt_symbol* sym;
	dd_string file;
	uint32_t order; // the position it was found at: every sort keeps equal rows in it
	uint32_t rank;  // workspace only: 0 exact name, 1 prefix, 2 substring, 3 scope match
} rt_mcp_symbol;

// ---- Storage and arguments ---------------------------------------------------------------------------------------------

// The agent's state, with its arenas made on the first use.
static rt_mcp_state* rt_mcp_agent(void)
{
	rt_mcp_state* state = &rt_state()->agent;
	if (!state->arenas_ready)
	{
		dd_arena_init_growable(&state->scratch, rt_alloc(), 0);
		dd_arena_init_growable(&state->waits_text, rt_alloc(), 0);
		state->arenas_ready = true;
	}
	return state;
}

static dd_arena* rt_mcp_scratch(void)
{
	return &rt_mcp_agent()->scratch;
}

// A text buffer of room for cap bytes, in scratch. The caller restores scratch when the text is no longer needed.
static ld_string_buf rt_mcp_text_buf(size_t cap)
{
	uint8_t* storage = dd_arena_alloc_uninit(rt_mcp_scratch(), cap + 1, 1);
	if (storage == NULL) return ld_string_buf_make((dd_slice_u8){NULL, 0});
	return ld_string_buf_make(dd_slice_of(storage, cap + 1));
}

static void rt_mcp_add_int(ld_string_buf* b, int64_t value)
{
	char digits[32];
	const int n = snprintf(digits, sizeof digits, "%" PRId64, value);
	if (n > 0) ld_string_buf_add(b, dd_string_make((const uint8_t*)digits, (size_t)n));
}

static bool rt_mcp_has(const ui_agent_call* call, const char* name)
{
	return ui_agent_arg_has(call, dd_string_cstr(name));
}

static dd_string rt_mcp_text(const ui_agent_call* call, const char* name, const char* fallback)
{
	return ui_agent_arg_text(call, dd_string_cstr(name), dd_string_cstr(fallback));
}

static double rt_mcp_number(const ui_agent_call* call, const char* name, double fallback)
{
	double value = 0.0;
	return ui_agent_arg_number(call, dd_string_cstr(name), &value) ? value : fallback;
}

// An integer argument. The schema bounds it before the tool runs.
static int64_t rt_mcp_int(const ui_agent_call* call, const char* name, int64_t fallback)
{
	return (int64_t)rt_mcp_number(call, name, (double)fallback);
}

static bool rt_mcp_flag(const ui_agent_call* call, const char* name, bool fallback)
{
	return ui_agent_arg_flag(call, dd_string_cstr(name), fallback);
}

// A wait in seconds, as the milliseconds libdesktop counts. The schema bounds it to 60 seconds.
static uint32_t rt_mcp_wait_ms(double seconds)
{
	return seconds <= 0.0 ? 0u : (uint32_t)(seconds * 1000.0);
}

static int64_t rt_mcp_clamp(int64_t value, int64_t low, int64_t high)
{
	return value < low ? low : (value > high ? high : value);
}

// The error a call answers with: a fixed prefix and the value it names, such as the path that was not found.
static void rt_mcp_fail_named(ui_agent_result* result, const char* prefix, dd_string value)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_string head = dd_string_cstr(prefix);
	ld_string_buf text = rt_mcp_text_buf(head.len + value.len);
	ld_string_buf_add(&text, head);
	ld_string_buf_add(&text, value);
	ui_agent_result_fail(result, ld_string_buf_text(&text));
	dd_arena_restore(scratch, mark);
}

// The error of a save_as that cannot be written: the path it names and the status that refuses it.
static void rt_mcp_fail_save(ui_agent_result* result, dd_string path, dd_status status)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_string head = dd_string_cstr("Cannot save to ");
	const dd_string reason = dd_string_cstr(": ");
	const dd_string name = dd_status_name(status);
	ld_string_buf text = rt_mcp_text_buf(head.len + path.len + reason.len + name.len);
	ld_string_buf_add(&text, head);
	ld_string_buf_add(&text, path);
	ld_string_buf_add(&text, reason);
	ld_string_buf_add(&text, name);
	ui_agent_result_fail(result, ld_string_buf_text(&text));
	dd_arena_restore(scratch, mark);
}

static void rt_mcp_fail_range(ui_agent_result* result, int64_t start, int64_t end, int64_t total)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	ld_string_buf text = rt_mcp_text_buf(128);
	ld_string_buf_add(&text, dd_string_cstr("Line range "));
	rt_mcp_add_int(&text, start);
	ld_string_buf_add(&text, dd_string_cstr(".."));
	rt_mcp_add_int(&text, end);
	ld_string_buf_add(&text, dd_string_cstr(" is out of bounds for "));
	rt_mcp_add_int(&text, total);
	ld_string_buf_add(&text, dd_string_cstr(" lines."));
	ui_agent_result_fail(result, ld_string_buf_text(&text));
	dd_arena_restore(scratch, mark);
}

// Waiting calls keep the copies their answers read, in the waits' arena. It is restored when no call waits.
static rt_mcp_wait* rt_mcp_wait_take(void)
{
	rt_mcp_state* state = rt_mcp_agent();
	size_t slot = RT_MCP_WAITS;
	bool any = false;
	for (size_t i = 0; i < RT_MCP_WAITS; ++i)
	{
		if (state->waits[i].used) any = true;
		else if (slot == RT_MCP_WAITS) slot = i;
	}
	if (slot == RT_MCP_WAITS) return NULL;
	if (!any) state->waits_mark = dd_arena_save(&state->waits_text);
	state->waits[slot] = (rt_mcp_wait){.used = true};
	return &state->waits[slot];
}

static bool rt_mcp_wait_keep(dd_string text, dd_string* kept)
{
	if (text.len == 0)
	{
		*kept = dd_string_cstr("");
		return true;
	}
	uint8_t* copy = dd_arena_alloc_uninit(&rt_mcp_agent()->waits_text, text.len, 1);
	if (copy == NULL) return false;
	memcpy(copy, text.p, text.len);
	*kept = dd_string_make(copy, text.len);
	return true;
}

static void rt_mcp_wait_release(rt_mcp_wait* wait)
{
	rt_mcp_state* state = rt_mcp_agent();
	wait->used = false;
	for (size_t i = 0; i < RT_MCP_WAITS; ++i)
		if (state->waits[i].used) return;
	dd_arena_restore(&state->waits_text, state->waits_mark);
}

// ---- Text rules: ASCII case, as core::icmp and core::ifind fold it ------------------------------------------------------

static uint8_t rt_mcp_fold(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + 32) : c;
}

static bool rt_mcp_ieq(dd_string a, dd_string b)
{
	if (a.len != b.len) return false;
	for (size_t i = 0; i < a.len; ++i)
		if (rt_mcp_fold(a.p[i]) != rt_mcp_fold(b.p[i])) return false;
	return true;
}

static bool rt_mcp_istarts(dd_string a, dd_string b)
{
	return a.len >= b.len && rt_mcp_ieq(ld_string_sub(a, 0, b.len), b);
}

static bool rt_mcp_icontains(dd_string a, dd_string b)
{
	if (a.len < b.len) return false;
	for (size_t i = 0; i + b.len <= a.len; ++i)
		if (rt_mcp_istarts(ld_string_sub(a, i, a.len - i), b)) return true;
	return false;
}

// The rank of a workspace symbol's name for a query: 0 exact, 1 prefix, 2 substring, 3 scope match (C++'s rank).
static uint32_t rt_mcp_rank(dd_string name, dd_string query)
{
	if (query.len == 0 || rt_mcp_ieq(name, query)) return 0;
	if (name.len >= query.len && rt_mcp_istarts(name, query)) return 1;
	if (rt_mcp_icontains(name, query)) return 2;
	return 3;
}

// ---- Waiting on the window, and what it shows ----------------------------------------------------------------------------

// The refusal a call meets while a dialog or a menu holds the window: libdesktop's snapshot shows either, and its act
// and press tools answer it.
dd_string rt_mcp_modal_refusal(void)
{
	return dd_string_cstr(
		"A dialog or menu is open, and input waits behind it: snapshot shows it, and act or press answers it");
}

void rt_mcp_free(void)
{
	rt_mcp_state* state = &rt_state()->agent;
	if (state->arenas_ready)
	{
		dd_arena_free(&state->scratch);
		dd_arena_free(&state->waits_text);
		state->arenas_ready = false;
	}
	state->waits_mark = (dd_arena_mark){0};
	memset(state->waits, 0, sizeof state->waits);
}

// Answers the call with the refusal and returns true when a modal root holds the main window, where input waits behind it.
static bool rt_mcp_refused_while_modal(ui_agent_call* call)
{
	if (rt_ui_modal())
	{
		ui_agent_result_fail(ui_agent_call_result(call), rt_mcp_modal_refusal());
		return true;
	}
	ui_window* window = rt_ui_window();
	if (window == NULL) return false;
	dd_pack pack = dd_pack_alloc(rt_alloc());
	const ui_snapshot* snapshot = NULL;
	const dd_status status = ui_window_snapshot(window, &pack, &snapshot);
	if (status != DD_OK)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(status));
		return true;
	}
	const bool modal = rt_mcp_snapshot_modal(snapshot);
	if (pack.allocated && snapshot != NULL) dd_block_free(&snapshot->block, rt_alloc());
	if (!modal) return false;
	ui_agent_result_fail(ui_agent_call_result(call), rt_mcp_modal_refusal());
	return true;
}

// Adds a reason the window is busy to list, when there is a list, and counts it.
static void rt_mcp_busy_add(ui_agent_list* list, size_t* count, dd_string reason)
{
	++*count;
	if (list != NULL) ui_agent_list_add(list, reason);
}

// Whether a job of a kind is out: started, and its result not yet taken (rt_job_running). The busy checks below are the
// C++ program's, each read from the job that does the work.
static bool rt_mcp_job(rt_job_kind kind)
{
	return rt_job_running(&rt_state()->jobs, kind);
}

static bool rt_mcp_index_busy(void)
{
	return rt_mcp_job(RT_JOB_INDEX) || rt_mcp_job(RT_JOB_REVERSE);
}

// The reasons the window is busy, in agent_busy's order. Each is added to list when there is one. Returns how many.
static size_t rt_mcp_busy_reasons(ui_agent_list* list)
{
	const rt_app* app = rt_state();
	size_t count = 0;
	if (rt_mcp_job(RT_JOB_DISK)) rt_mcp_busy_add(list, &count, dd_string_cstr("indexing the folder"));
	if (rt_mcp_job(RT_JOB_LOAD)) rt_mcp_busy_add(list, &count, dd_string_cstr("loading the document"));
	if (rt_mcp_job(RT_JOB_FORMAT)) rt_mcp_busy_add(list, &count, dd_string_cstr("formatting the document"));
	if (rt_mcp_index_busy()) rt_mcp_busy_add(list, &count, dd_string_cstr("indexing C/C++ symbols and reverse index"));
	if (!rt_cparse_settled()) rt_mcp_busy_add(list, &count, dd_string_cstr("parsing the open documents' symbols"));
	if (rt_mcp_job(RT_JOB_EXPLORE)) rt_mcp_busy_add(list, &count, dd_string_cstr("building Explore model"));
	if (rt_mcp_job(RT_JOB_GIT)) rt_mcp_busy_add(list, &count, dd_string_cstr("reading git's status"));
	if (rt_mcp_job(RT_JOB_HISTORY)) rt_mcp_busy_add(list, &count, dd_string_cstr("reading git commit history"));
	if (rt_mcp_job(RT_JOB_TIMELINE)) rt_mcp_busy_add(list, &count, dd_string_cstr("loading commit details"));
	if (rt_mcp_job(RT_JOB_REVIEW) || app->review.due_ms != 0)
		rt_mcp_busy_add(list, &count, dd_string_cstr("reading the changes for the review"));
	if (rt_mcp_job(RT_JOB_CHECKPOINT)) rt_mcp_busy_add(list, &count, dd_string_cstr("setting the checkpoint"));
	if (rt_mcp_job(RT_JOB_TRENDS)) rt_mcp_busy_add(list, &count, dd_string_cstr("reading the trends from history"));
	if (rt_mcp_job(RT_JOB_DEPENDENCIES))
		rt_mcp_busy_add(list, &count, dd_string_cstr("checking new dependencies online"));
	if (rt_mcp_job(RT_JOB_CHANGES) || app->changes.timer)
		rt_mcp_busy_add(list, &count,
		                dd_string_cstr(app->changes.against_disk ? "reading the file on disk to compare"
		                                                         : "reading the file's changes against the baseline"));
	if (rt_mcp_job(RT_JOB_SEARCH) || app->search.pending)
		rt_mcp_busy_add(list, &count, dd_string_cstr("searching the files"));
	return count;
}

// Whether nothing is busy: the wait for the window to settle (C++ host.settled()).
static bool rt_mcp_ready_settled(void* ctx)
{
	(void)ctx;
	return rt_mcp_busy_reasons(NULL) == 0;
}

// The folder listing and the project detection, which the projects tool waits for (C++: _indexing and detect_projects).
static bool rt_mcp_ready_projects(void* ctx)
{
	(void)ctx;
	return !rt_mcp_job(RT_JOB_DISK) && !rt_mcp_job(RT_JOB_PROJECTS);
}

static bool rt_mcp_ready_search(void* ctx)
{
	(void)ctx;
	return !rt_mcp_job(RT_JOB_DISK) && !rt_mcp_job(RT_JOB_SEARCH) && !rt_state()->search.pending;
}

static bool rt_mcp_ready_review(void* ctx)
{
	(void)ctx;
	return !rt_mcp_job(RT_JOB_REVIEW) && rt_state()->review.due_ms == 0 && !rt_mcp_job(RT_JOB_CHECKPOINT) &&
	       !rt_mcp_job(RT_JOB_GIT);
}

// The builds the Explore view and the workspace's measures wait for: the model and the index.
static bool rt_mcp_explore_busy(void)
{
	return rt_mcp_job(RT_JOB_EXPLORE) || rt_mcp_index_busy() || !rt_mcp_ready_review(NULL);
}

static bool rt_mcp_ready_explore(void* ctx)
{
	(void)ctx;
	return !rt_mcp_explore_busy();
}

static bool rt_mcp_ready_quality(void* ctx)
{
	(void)ctx;
	return !rt_mcp_explore_busy() && !rt_mcp_job(RT_JOB_HISTORY);
}

// What the file system holds at path. A path that is not usable holds nothing.
static int rt_mcp_path_kind(dd_string path)
{
	sys_file_info info;
	dd_error error;
	if (sys_path_info(rt_sys_text(path), &info, &error) != DD_OK) return RT_MCP_NO_PATH;
	return info.kind == SYS_KIND_DIRECTORY ? RT_MCP_PATH_FOLDER : RT_MCP_PATH_FILE;
}

// Opens what path names: a folder as the workspace, a file at the call's line and column. False when it answered an error.
static bool rt_mcp_open_target(ui_agent_call* call, dd_string raw)
{
	ui_agent_result* result = ui_agent_call_result(call);
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	const bool usable = rt_path_is_usable(raw);
	dd_string path = raw;
	dd_status status = usable ? rt_path_normalize(raw, scratch, &path) : DD_OK;
	bool opened = false;
	const int kind = (status == DD_OK && usable) ? rt_mcp_path_kind(path) : RT_MCP_NO_PATH;
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
	}
	else if (kind == RT_MCP_PATH_FOLDER)
	{
		status = rt_flow_open_folder(path);
		if (status == DD_OK) opened = true;
		else rt_mcp_fail_named(result, "Could not open folder ", raw);
	}
	else if (kind == RT_MCP_PATH_FILE)
	{
		const int32_t line = rt_mcp_has(call, "line") ? (int32_t)rt_mcp_int(call, "line", 1) - 1 : -1;
		const int32_t column = rt_mcp_has(call, "column") ? (int32_t)rt_mcp_int(call, "column", 1) - 1 : -1;
		status = rt_flow_open_path(path, line, column);
		if (status == DD_OK) opened = true;
		else rt_mcp_fail_named(result, "Could not open ", raw);
	}
	else
	{
		rt_mcp_fail_named(result, "No file or folder at ", raw);
	}
	dd_arena_restore(scratch, mark);
	return opened;
}

// Makes the search panel show the results and takes the keyboard into its list, as C++'s search_in_files does. rt_flow
// has no setter for the mode or the focus yet, so the fields are set here.
static void rt_mcp_show_search(void)
{
	rt_app* app = rt_state();
	app->flow.mode.search = true;
	if (app->flow.focus != RT_FOCUS_LIST)
	{
		app->flow.last_focus = app->flow.focus;
		app->flow.focus = RT_FOCUS_LIST;
	}
	rt_sidebar_select(RT_TAB_SEARCH);
	rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_DOCUMENT);
}

// ---- The view: what the window shows, as agent_view writes it ------------------------------------------------------------

// The sidebar's filter as sidebar_filter::describe words it, in scratch. Empty when no filter is set.
static dd_string rt_mcp_filter_text(void)
{
	const rt_sidebar_state* sidebar = &rt_state()->sidebar;
	const bool has_category = sidebar->filter_category < RT_CODE_COUNT;
	const bool has_day = sidebar->filter_day != 0;
	if (has_category && !has_day) return rt_code_category_name(sidebar->filter_category);
	if (!has_category && !has_day) return dd_string_cstr("");
	dd_string day_text = dd_string_cstr("");
	const dd_status status = has_category ? rt_code_format_short_day(sidebar->filter_day, rt_mcp_scratch(), &day_text)
	                                      : rt_code_format_day(sidebar->filter_day, rt_mcp_scratch(), &day_text);
	if (status != DD_OK) return dd_string_cstr("");
	if (!has_category) return day_text;
	const dd_string name = rt_code_category_short_name(sidebar->filter_category);
	ld_string_buf text = rt_mcp_text_buf(name.len + day_text.len + 8);
	ld_string_buf_add(&text, name);
	ld_string_buf_add(&text, dd_string_cstr(" \xC2\xB7 "));
	ld_string_buf_add(&text, day_text);
	return ld_string_buf_text(&text);
}

static dd_string rt_mcp_keyboard(const rt_app* app)
{
	switch (app->flow.focus)
	{
	case RT_FOCUS_LIST:
		if (app->flow.mode.search) return dd_string_cstr("search panel");
		return dd_string_cstr(app->sidebar.tab == RT_TAB_REVIEW ? "review queue" : "folder browser");
	case RT_FOCUS_ADDRESS: return dd_string_cstr("address box");
	case RT_FOCUS_DIFF: return dd_string_cstr("changes");
	case RT_FOCUS_EXPLORE: return dd_string_cstr("explore");
	case RT_FOCUS_TEXT: return dd_string_cstr("editor");
	}
	return dd_string_cstr("editor");
}

static dd_string rt_mcp_lens_name(rt_explore_lens lens)
{
	switch (lens)
	{
	case RT_LENS_CHANGES: return dd_string_cstr("changes");
	case RT_LENS_DEPENDENCIES: return dd_string_cstr("dependencies");
	case RT_LENS_HOTSPOTS: return dd_string_cstr("hotspots");
	case RT_LENS_TRENDS: return dd_string_cstr("trends");
	case RT_LENS_MAP:
	case RT_LENS_COUNT: return dd_string_cstr("map");
	}
	return dd_string_cstr("map");
}

static dd_string rt_mcp_color_name(rt_explore_color color)
{
	switch (color)
	{
	case RT_COLOR_HEAT: return dd_string_cstr("heat");
	case RT_COLOR_HEALTH: return dd_string_cstr("health");
	case RT_COLOR_GIT: return dd_string_cstr("git");
	case RT_COLOR_FINDINGS: return dd_string_cstr("findings");
	case RT_COLOR_LANGUAGE:
	case RT_COLOR_COUNT: return dd_string_cstr("language");
	}
	return dd_string_cstr("language");
}

// The view's members go into the open object, and its words into the text. C++ agent_view, in its order.
static void rt_mcp_view_write(ui_agent_out* out)
{
	rt_app* app = rt_state();
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	rt_doc* doc = rt_docs_active(&app->docs);
	const dd_string document = doc != NULL ? rt_doc_path(doc) : dd_string_cstr("");
	const bool modified = doc != NULL && txt_buffer_is_modified(rt_doc_buffer(doc));
	const bool searching = app->flow.mode.search;
	const bool review_panel = app->sidebar.tab == RT_TAB_REVIEW;
	const rt_view_content content = app->flow.mode.content;
	dd_string view = dd_string_cstr("text");
	if (app->timeline.shown) view = dd_string_cstr("history");
	else if (rt_explore_shown()) view = dd_string_cstr("explore");
	else if (app->flow.changes_folder.len != 0) view = dd_string_cstr("folder changes");
	else if (app->changes.shown) view = dd_string_cstr(app->changes.against_disk ? "compare with disk" : "changes");
	else if (content == RT_VIEW_MARKDOWN) view = dd_string_cstr("markdown");
	else if (content == RT_VIEW_CSV && rt_docview_csv_preview()) view = dd_string_cstr("csv");
	else if (content == RT_VIEW_HEX) view = dd_string_cstr("hex");
	const dd_string panel = dd_string_cstr(app->timeline.shown ? "commits"
	                                       : searching         ? "search"
	                                                           : (review_panel ? "review" : "files"));
	const dd_string keyboard = rt_mcp_keyboard(app);
	size_t left = 0;
	if (app->review.block != NULL)
		for (size_t i = 0; i < app->review.entry_count; ++i)
			if (rt_review_group_of(i) != RT_REVIEW_REVIEWED) ++left;
	// C++ zoom_percent: the text size against its default, rounded.
	const int64_t zoom = ((int64_t)app->settings.text_size * 100 + RT_FONT_TEXT_DEFAULT / 2) / RT_FONT_TEXT_DEFAULT;

	txt_json_writer* json = out->json;
	txt_json_writer_member_text(json, dd_string_cstr("folder"), rt_flow_root());
	txt_json_writer_key(json, dd_string_cstr("document"));
	if (document.len == 0) txt_json_writer_null(json);
	else txt_json_writer_text(json, document);
	txt_json_writer_member_boolean(json, dd_string_cstr("modified"), modified);
	txt_json_writer_member_text(json, dd_string_cstr("view"), view);
	txt_json_writer_member_text(json, dd_string_cstr("mode"),
	                            dd_string_cstr(app->flow.navigating ? "navigate" : "edit"));
	txt_json_writer_member_text(json, dd_string_cstr("panel"), panel);
	if (searching) txt_json_writer_member_text(json, dd_string_cstr("search"), app->search.query);
	txt_json_writer_member_text(json, dd_string_cstr("keyboard"), keyboard);
	if (document.len != 0)
	{
		rt_repo repo;
		if (rt_workspace_repo_of(document, &repo))
			txt_json_writer_member_text(json, dd_string_cstr("repository"), repo.name);
		rt_project project;
		const int32_t project_index = rt_projects_of_path(document);
		if (project_index >= 0 && rt_projects_at((size_t)project_index, &project))
			txt_json_writer_member_text(json, dd_string_cstr("project"), project.name);
	}
	txt_json_writer_member_integer(json, dd_string_cstr("projects"), (int64_t)rt_projects_count());
	dd_string baseline = dd_string_cstr("HEAD");
	(void)rt_review_baseline_label(scratch, &baseline);
	txt_json_writer_member_text(json, dd_string_cstr("baseline"), baseline);
	txt_json_writer_member_integer(json, dd_string_cstr("review_left"), (int64_t)left);
	txt_json_writer_member_integer(json, dd_string_cstr("notes"), (int64_t)app->notes.count);
	txt_json_writer_member_integer(json, dd_string_cstr("zoom"), zoom);
	txt_json_writer_member_boolean(json, dd_string_cstr("full_screen"), app->flow.full_screen);
	txt_json_writer_member_boolean(json, dd_string_cstr("sidebar_overview"), false);
	const dd_string filter = rt_mcp_filter_text();
	if (filter.len != 0) txt_json_writer_member_text(json, dd_string_cstr("sidebar_filter"), filter);
	if (rt_explore_shown())
	{
		txt_json_writer_member_text(json, dd_string_cstr("explore_lens"), rt_mcp_lens_name(app->explore.lens));
		txt_json_writer_member_text(json, dd_string_cstr("explore_color"), rt_mcp_color_name(app->explore.color));
		const dd_string explore_folder = rt_explore_view_zoom_folder();
		if (explore_folder.len != 0)
			txt_json_writer_member_text(json, dd_string_cstr("explore_folder"), explore_folder);
	}
	const dd_string sticky = rt_docview_scope_text();
	if (sticky.len != 0) txt_json_writer_member_text(json, dd_string_cstr("sticky_scope"), sticky);

	ld_string_buf* text = out->text;
	if (document.len == 0)
	{
		ld_string_buf_add(text, dd_string_cstr("No document from a file"));
	}
	else
	{
		ld_string_buf_add(text, document);
		ld_string_buf_add(text, dd_string_cstr(" as "));
		ld_string_buf_add(text, view);
	}
	if (modified) ld_string_buf_add(text, dd_string_cstr(", with unsaved edits"));
	ld_string_buf_add(text, dd_string_cstr("; the "));
	ld_string_buf_add(text,
	                  dd_string_cstr(searching ? "search panel" : (review_panel ? "review queue" : "folder browser")));
	ld_string_buf_add(text, dd_string_cstr("; the keyboard in the "));
	ld_string_buf_add(text, keyboard);
	if (app->review.block != NULL)
	{
		ld_string_buf_add(text, dd_string_cstr("; "));
		rt_mcp_add_int(text, (int64_t)left);
		ld_string_buf_add(text, dd_string_cstr(" files left to review since "));
		ld_string_buf_add(text, baseline);
	}
	const dd_string msg = rt_chrome_message();
	if (msg.len != 0)
	{
		ld_string_buf_add(text, dd_string_cstr("\nMessage: "));
		ld_string_buf_add(text, msg);
	}
	dd_arena_restore(scratch, mark);
}

void rt_mcp_view(void* ctx, ui_agent_out* out, size_t listed)
{
	(void)ctx;
	(void)listed;
	rt_mcp_view_write(out);
}

static void rt_mcp_status(void* ctx, ui_agent_out* out)
{
	(void)ctx;
	ld_string_buf_add(out->text, dd_string_cstr("\n"));
	rt_mcp_view_write(out);
}

// ---- Answers: what a call writes once its wait has ended -----------------------------------------------------------------

// The view, with whether the window settled (open).
static void rt_mcp_answer_open(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ctx;
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	ui_agent_out out = {.json = json, .text = &result->text};
	rt_mcp_view_write(&out);
	txt_json_writer_member_boolean(json, dd_string_cstr("settled"), ready);
	txt_json_writer_end_object(json);
}

// The matches the search holds, up to the call's limit (search_files).
static void rt_mcp_answer_search(void* ctx, bool ready, ui_agent_result* result)
{
	rt_mcp_wait* wait = ctx;
	const size_t total = rt_search_count();
	const size_t shown = wait->limit < total ? wait->limit : total;
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, dd_string_cstr("query"), wait->text);
	txt_json_writer_member_boolean(json, dd_string_cstr("settled"), ready);
	txt_json_writer_member_integer(json, dd_string_cstr("total"), (int64_t)total);
	txt_json_writer_key(json, dd_string_cstr("matches"));
	txt_json_writer_array(json);
	rt_mcp_add_int(&result->text, (int64_t)total);
	ld_string_buf_add(&result->text, dd_string_cstr(" matches for '"));
	ld_string_buf_add(&result->text, wait->text);
	ld_string_buf_add(&result->text, dd_string_cstr("' (showing "));
	rt_mcp_add_int(&result->text, (int64_t)shown);
	ld_string_buf_add(&result->text, dd_string_cstr("):"));
	for (size_t i = 0; i < shown; ++i)
	{
		rt_search_hit hit;
		if (!rt_search_at(i, &hit)) break;
		const dd_string file = rt_search_file_path(hit.file);
		const dd_string line_text = rt_search_hit_text(&hit);
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("file"), file);
		txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)hit.line + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("column"), (int64_t)hit.column + 1);
		txt_json_writer_member_text(json, dd_string_cstr("text"), line_text);
		txt_json_writer_end_object(json);
		ld_string_buf_add(&result->text, dd_string_cstr("\n  "));
		ld_string_buf_add(&result->text, file);
		ld_string_buf_add(&result->text, dd_string_cstr(":"));
		rt_mcp_add_int(&result->text, (int64_t)hit.line + 1);
		ld_string_buf_add(&result->text, dd_string_cstr(": "));
		ld_string_buf_add(&result->text, line_text);
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);
	rt_mcp_wait_release(wait);
}

// The review prompt, as Copy as Prompt makes it: the text and the structured prompt.
static void rt_mcp_write_prompt(ui_agent_result* result)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_string prompt = dd_string_cstr("");
	const dd_status status = rt_review_prompt(scratch, &prompt);
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
	}
	else
	{
		ld_string_buf_add(&result->text, prompt);
		txt_json_writer* json = ui_agent_result_json(result);
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("prompt"), prompt);
		txt_json_writer_end_object(json);
	}
	dd_arena_restore(scratch, mark);
}

static dd_string rt_mcp_review_group_key(const rt_review_group g)
{
	switch (g)
	{
	case RT_REVIEW_NEEDS_EYES: return dd_string_cstr("needs_eyes");
	case RT_REVIEW_REVIEWED: return dd_string_cstr("reviewed");
	case RT_REVIEW_SKIM:
	case RT_REVIEW_GROUP_COUNT: return dd_string_cstr("skim");
	}
	return dd_string_cstr("skim");
}

static dd_string rt_mcp_severity_name(const rt_signal_level level)
{
	switch (level)
	{
	case RT_SIGNAL_WARNING: return dd_string_cstr("warning");
	case RT_SIGNAL_CAUTION: return dd_string_cstr("caution");
	case RT_SIGNAL_INFO: return dd_string_cstr("info");
	}
	return dd_string_cstr("info");
}

static void rt_mcp_write_review_list(ui_agent_result* result)
{
	const rt_app* app = rt_state();
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_string baseline = dd_string_cstr("HEAD");
	(void)rt_review_baseline_label(scratch, &baseline);

	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, dd_string_cstr("baseline"), baseline);
	txt_json_writer_member_boolean(json, dd_string_cstr("since_checkpoint"), rt_review_has_checkpoint());
	txt_json_writer_key(json, dd_string_cstr("files"));
	txt_json_writer_array(json);

	const size_t total = rt_review_entry_count();
	size_t left = 0;
	ld_string_buf details = rt_mcp_text_buf(8192);
	for (size_t i = 0; i < total; ++i)
	{
		rt_review_entry_view e;
		if (!rt_review_entry_at(i, &e)) continue;
		const bool reviewed = e.group == RT_REVIEW_REVIEWED;
		if (!reviewed) ++left;
		const uint8_t code_ch = (uint8_t)(e.is_new ? 'A' : (e.is_deleted ? 'D' : 'M'));
		const bool is_test = rev_is_test_path(e.rel_path);

		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("path"), e.path);
		txt_json_writer_member_text(json, dd_string_cstr("rel_path"), e.rel_path);
		txt_json_writer_member_text(json, dd_string_cstr("group"), rt_mcp_review_group_key(e.group));
		txt_json_writer_member_text(json, dd_string_cstr("code"), dd_string_make(&code_ch, 1));
		txt_json_writer_member_integer(json, dd_string_cstr("added"), (int64_t)e.added_lines);
		txt_json_writer_member_integer(json, dd_string_cstr("removed"), (int64_t)e.removed_lines);
		txt_json_writer_member_integer(json, dd_string_cstr("complexity_delta"), (int64_t)e.complexity_delta);
		txt_json_writer_member_boolean(json, dd_string_cstr("test"), is_test);
		txt_json_writer_member_boolean(json, dd_string_cstr("binary"), e.is_binary);

		const size_t f_count = rt_review_findings_of(e.path, NULL, 0);
		rt_review_finding_view* findings = f_count != 0 ? dd_arena_array(scratch, f_count, sizeof *findings,
		                                                                 _Alignof(rt_review_finding_view))
		                                                : NULL;
		const size_t f_got = findings != NULL ? rt_review_findings_of(e.path, findings, f_count) : 0;

		txt_json_writer_key(json, dd_string_cstr("findings"));
		txt_json_writer_array(json);
		for (size_t k = 0; k < f_got; ++k)
		{
			const rt_signal* s = &findings[k].signal;
			txt_json_writer_object(json);
			txt_json_writer_member_text(json, dd_string_cstr("kind"), rt_signal_kind_name(s->kind));
			txt_json_writer_member_text(json, dd_string_cstr("severity"), rt_mcp_severity_name(s->level));
			txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)s->line + 1);
			txt_json_writer_member_text(json, dd_string_cstr("symbol"), s->symbol);
			txt_json_writer_member_text(json, dd_string_cstr("message"), s->message);
			txt_json_writer_member_text(json, dd_string_cstr("evidence"), s->evidence);
			if (s->other_path.len != 0)
			{
				txt_json_writer_member_text(json, dd_string_cstr("other_path"), s->other_path);
				txt_json_writer_member_integer(json, dd_string_cstr("other_line"), (int64_t)s->other_line + 1);
			}
			txt_json_writer_end_object(json);
		}
		txt_json_writer_end_array(json);

		const size_t fn_count = rt_review_functions_of(e.path, NULL, 0);
		rt_function_change* fns = fn_count != 0
		                              ? dd_arena_array(scratch, fn_count, sizeof *fns, _Alignof(rt_function_change))
		                              : NULL;
		const size_t fn_got = fns != NULL ? rt_review_functions_of(e.path, fns, fn_count) : 0;

		txt_json_writer_key(json, dd_string_cstr("functions"));
		txt_json_writer_array(json);
		for (size_t k = 0; k < fn_got; ++k)
		{
			const rt_function_change* fn = &fns[k];
			txt_json_writer_object(json);
			txt_json_writer_member_text(json, dd_string_cstr("name"), fn->name);
			txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)fn->line + 1);
			txt_json_writer_member_integer(json, dd_string_cstr("old_complexity"), (int64_t)fn->old_complexity);
			txt_json_writer_member_integer(json, dd_string_cstr("new_complexity"), (int64_t)fn->new_complexity);
			txt_json_writer_member_integer(json, dd_string_cstr("old_lines"), (int64_t)fn->old_lines);
			txt_json_writer_member_integer(json, dd_string_cstr("new_lines"), (int64_t)fn->new_lines);
			txt_json_writer_end_object(json);
		}
		txt_json_writer_end_array(json);
		txt_json_writer_end_object(json);

		ld_string_buf_add(&details, dd_string_cstr("\n  ["));
		ld_string_buf_add(&details, rt_review_group_name(e.group));
		ld_string_buf_add(&details, dd_string_cstr("] "));
		ld_string_buf_add(&details, e.rel_path);
		ld_string_buf_add(&details, dd_string_cstr(" +"));
		rt_mcp_add_int(&details, (int64_t)e.added_lines);
		ld_string_buf_add(&details, dd_string_cstr(" \xE2\x88\x92"));
		rt_mcp_add_int(&details, (int64_t)e.removed_lines);
		for (size_t k = 0; k < f_got; ++k)
		{
			const rt_signal* s = &findings[k].signal;
			if (s->level == RT_SIGNAL_INFO) continue;
			ld_string_buf_add(&details, dd_string_cstr("\n      "));
			if (s->line >= 0)
			{
				ld_string_buf_add(&details, dd_string_cstr(":"));
				rt_mcp_add_int(&details, (int64_t)s->line + 1);
			}
			ld_string_buf_add(&details, dd_string_cstr(": "));
			ld_string_buf_add(&details, s->message);
		}
	}
	txt_json_writer_end_array(json);

	txt_json_writer_key(json, dd_string_cstr("notes"));
	txt_json_writer_array(json);
	for (size_t i = 0; i < app->notes.count; ++i)
	{
		const rt_note* note = &app->notes.items[i];
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("path"), note->path);
		txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)note->line + 1);
		txt_json_writer_member_text(json, dd_string_cstr("text"), note->text);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	txt_json_writer_member_integer(json, dd_string_cstr("left"), (int64_t)left);
	txt_json_writer_end_object(json);

	ld_string_buf_add(&result->text, dd_string_cstr("Review since "));
	ld_string_buf_add(&result->text, baseline);
	ld_string_buf_add(&result->text, dd_string_cstr(": "));
	rt_mcp_add_int(&result->text, (int64_t)total);
	ld_string_buf_add(&result->text, dd_string_cstr(" files, "));
	rt_mcp_add_int(&result->text, (int64_t)left);
	ld_string_buf_add(&result->text, dd_string_cstr(" left to review, "));
	rt_mcp_add_int(&result->text, (int64_t)app->notes.count);
	ld_string_buf_add(&result->text, dd_string_cstr(" notes"));
	ld_string_buf_add(&result->text, ld_string_buf_text(&details));
	dd_arena_restore(scratch, mark);
}

static void rt_mcp_answer_review(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	rt_mcp_wait* wait = ctx;
	if (wait->action == RT_MCP_REVIEW_PROMPT) rt_mcp_write_prompt(result);
	else rt_mcp_write_review_list(result);
	rt_mcp_wait_release(wait);
}

static void rt_mcp_write_projects(ui_agent_result* result)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	const dd_string document = doc != NULL ? rt_doc_path(doc) : dd_string_cstr("");
	const int64_t current = document.len != 0 ? (int64_t)rt_projects_of_path(document) : -1;
	const size_t count = rt_projects_count();
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_key(json, dd_string_cstr("projects"));
	txt_json_writer_array(json);
	rt_mcp_add_int(&result->text, (int64_t)count);
	ld_string_buf_add(&result->text, dd_string_cstr(" projects:"));
	for (size_t i = 0; i < count; ++i)
	{
		rt_project project;
		if (!rt_projects_at(i, &project)) continue;
		const dd_string kind_name = rt_projects_kind_name(project.kind);
		dd_string run = dd_string_cstr("");
		dd_string build = dd_string_cstr("");
		dd_string test = dd_string_cstr("");
		dd_status status = rt_projects_command(i, RT_PROJECT_RUN, scratch, &run);
		if (status == DD_OK) status = rt_projects_command(i, RT_PROJECT_BUILD, scratch, &build);
		if (status == DD_OK) status = rt_projects_command(i, RT_PROJECT_TEST, scratch, &test);
		if (status != DD_OK)
		{
			ui_agent_result_fail(result, dd_status_name(status));
			dd_arena_restore(scratch, mark);
			return;
		}
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("name"), project.name);
		txt_json_writer_member_text(json, dd_string_cstr("kind"), kind_name);
		txt_json_writer_member_text(json, dd_string_cstr("folder"), project.folder);
		txt_json_writer_member_text(json, dd_string_cstr("repository"), project.repository);
		txt_json_writer_member_text(json, dd_string_cstr("detail"), project.detail);
		txt_json_writer_member_text(json, dd_string_cstr("run"), run);
		txt_json_writer_member_text(json, dd_string_cstr("build"), build);
		txt_json_writer_member_text(json, dd_string_cstr("test"), test);
		txt_json_writer_member_boolean(json, dd_string_cstr("needs_msvc"), project.needs_msvc);
		txt_json_writer_member_boolean(json, dd_string_cstr("document"), (int64_t)i == current);
		txt_json_writer_end_object(json);
		ld_string_buf_add(&result->text, dd_string_cstr("\n  "));
		ld_string_buf_add(&result->text, project.name);
		ld_string_buf_add(&result->text, dd_string_cstr(" ("));
		ld_string_buf_add(&result->text, kind_name);
		ld_string_buf_add(&result->text, dd_string_cstr(") in "));
		ld_string_buf_add(&result->text, project.folder);
		if (run.len != 0)
		{
			ld_string_buf_add(&result->text, dd_string_cstr(": "));
			ld_string_buf_add(&result->text, run);
		}
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);
	dd_arena_restore(scratch, mark);
}

static void rt_mcp_answer_projects(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ctx;
	(void)ready;
	rt_mcp_write_projects(result);
}

static void rt_mcp_write_explore(ui_agent_result* result)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	rt_code_stats stats;
	dd_status status = rt_code_stats_init(&stats);
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		dd_arena_restore(scratch, mark);
		return;
	}
	const dd_block* listing = rt_workspace_files();
	if (listing != NULL)
	{
		size_t count = 0;
		const rt_workspace_file* files = rt_workspace_files_in(listing, &count);
		for (size_t i = 0; i < count && status == DD_OK; ++i)
		{
			if ((files[i].flags & RT_WORKSPACE_ENTRY_FOLDER) != 0) rt_code_stats_add_folder(&stats);
			else
				status = rt_code_stats_add_file(&stats, dd_block_string(listing, files[i].name), files[i].size,
				                                (uint64_t)files[i].modified);
		}
	}
	dd_string bytes = dd_string_cstr("");
	if (status == DD_OK) status = rt_code_format_bytes(stats.total_bytes, scratch, &bytes);
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		rt_code_stats_free(&stats);
		dd_arena_restore(scratch, mark);
		return;
	}

	const rt_app* app = rt_state();
	const dd_block* model = rt_explore_model();
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_boolean(json, dd_string_cstr("explore_open"), rt_explore_shown());
	txt_json_writer_member_boolean(json, dd_string_cstr("sidebar_overview"), false);
	txt_json_writer_member_text(json, dd_string_cstr("sidebar_filter"), rt_mcp_filter_text());
	txt_json_writer_member_integer(json, dd_string_cstr("total_files"), (int64_t)stats.total_files);
	txt_json_writer_member_integer(json, dd_string_cstr("total_bytes"), (int64_t)stats.total_bytes);
	txt_json_writer_key(json, dd_string_cstr("categories"));
	txt_json_writer_array(json);
	for (size_t i = 0; i < RT_CODE_COUNT; ++i)
	{
		if (stats.categories[i].files == 0) continue;
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("name"), rt_code_category_name((rt_code_category)i));
		txt_json_writer_member_integer(json, dd_string_cstr("files"), (int64_t)stats.categories[i].files);
		txt_json_writer_member_integer(json, dd_string_cstr("bytes"), (int64_t)stats.categories[i].bytes);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	if (model != NULL) rt_explore_info_write(model, app->explore.lens, app->explore.dep_scope, json);
	txt_json_writer_end_object(json);

	dd_string model_summary = dd_string_cstr("");
	if (model != NULL) (void)rt_explore_info_summary(model, scratch, &model_summary);
	ld_string_buf_add(&result->text, dd_string_cstr("Explore "));
	ld_string_buf_add(&result->text, dd_string_cstr(rt_explore_shown() ? "open" : "closed"));
	ld_string_buf_add(&result->text, dd_string_cstr(": "));
	rt_mcp_add_int(&result->text, (int64_t)stats.total_files);
	ld_string_buf_add(&result->text, dd_string_cstr(" files ("));
	ld_string_buf_add(&result->text, bytes);
	ld_string_buf_add(&result->text, dd_string_cstr(")"));
	ld_string_buf_add(&result->text, model_summary);
	rt_code_stats_free(&stats);
	dd_arena_restore(scratch, mark);
}

static void rt_mcp_answer_explore(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ctx;
	(void)ready;
	rt_mcp_write_explore(result);
}

static void rt_mcp_write_briefing(uint32_t max_files, ui_agent_result* result)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_string baseline = dd_string_cstr("HEAD");
	(void)rt_review_baseline_label(scratch, &baseline);
	dd_string summary = dd_string_cstr("");
	txt_json_writer* json = ui_agent_result_json(result);
	const dd_status status = rt_explore_briefing_write(rt_explore_model(), baseline, max_files, json, scratch,
	                                                   &summary);
	if (status != DD_OK) ui_agent_result_fail(result, dd_status_name(status));
	else ld_string_buf_add(&result->text, summary);
	dd_arena_restore(scratch, mark);
}

static void rt_mcp_answer_briefing(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	rt_mcp_wait* wait = ctx;
	rt_mcp_write_briefing(wait->max_files, result);
	rt_mcp_wait_release(wait);
}

static const dd_block* rt_mcp_index_block(void);

static void rt_mcp_write_quality(const rt_explore_quality_query* query, ui_agent_result* result)
{
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_string summary = dd_string_cstr("");
	txt_json_writer* json = ui_agent_result_json(result);
	const dd_status status = rt_explore_quality_write(rt_explore_model(), rt_mcp_index_block(), query, json, scratch,
	                                                  &summary);
	if (status == DD_NOT_FOUND)
	{
		ui_agent_result_fail(result, summary);
	}
	else if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
	}
	else
	{
		ld_string_buf_add(&result->text, summary);
	}
	dd_arena_restore(scratch, mark);
}

static void rt_mcp_answer_quality(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	rt_mcp_wait* wait = ctx;
	const rt_explore_quality_query query = {
		.path = wait->text,
		.prefix = wait->prefix,
		.exclude_tests = wait->exclude_tests,
		.exclude_generated = wait->exclude_generated,
		.limit = wait->quality_limit,
	};
	rt_mcp_write_quality(&query, result);
	rt_mcp_wait_release(wait);
}

// ---- The tools -----------------------------------------------------------------------------------------------------------

static void rt_mcp_tool_open(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (rt_mcp_refused_while_modal(call)) return;
	const dd_string raw = rt_mcp_text(call, "path", "");
	if (!rt_mcp_open_target(call, raw)) return;
	ui_agent_call_answer_when(call, rt_mcp_ready_settled, NULL, 150,
	                          rt_mcp_wait_ms(rt_mcp_number(call, "wait_s", 15.0)), false, rt_mcp_answer_open, NULL);
}

static void rt_mcp_tool_document_read(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc == NULL)
	{
		ui_agent_result_fail(result, dd_string_cstr("No document is open."));
		return;
	}
	txt_buffer* buffer = rt_doc_buffer(doc);
	const int64_t total = (int64_t)txt_buffer_line_count(buffer);
	const int64_t start = rt_mcp_clamp(rt_mcp_int(call, "start_line", 1), 1, total > 1 ? total : 1);
	const int64_t last = start + rt_mcp_int(call, "line_count", 200) - 1;
	const int64_t end = last < total ? last : total;

	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	size_t body_len = 0;
	for (int64_t line = start; line <= end; ++line)
	{
		if (line > start) ++body_len;
		body_len += txt_buffer_line(buffer, (size_t)(line - 1)).len;
	}
	uint8_t* body_bytes = body_len != 0 ? dd_arena_alloc_uninit(scratch, body_len, 1) : NULL;
	if (body_len != 0 && body_bytes == NULL)
	{
		ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
		dd_arena_restore(scratch, mark);
		return;
	}
	size_t fill = 0;
	for (int64_t line = start; line <= end; ++line)
	{
		if (line > start) body_bytes[fill++] = '\n';
		const dd_string text = txt_buffer_line(buffer, (size_t)(line - 1));
		if (text.len != 0) memcpy(body_bytes + fill, text.p, text.len);
		fill += text.len;
	}
	const dd_string body = dd_string_make(body_bytes, body_len);
	const dd_string path = rt_doc_path(doc);
	const bool modified = txt_buffer_is_modified(buffer);
	const txt_location cursor = txt_buffer_cursor(buffer);

	ld_string_buf_add(&result->text, path.len != 0 ? path : dd_string_cstr("(untitled)"));
	ld_string_buf_add(&result->text, dd_string_cstr(" (lines "));
	rt_mcp_add_int(&result->text, start);
	ld_string_buf_add(&result->text, dd_string_cstr("-"));
	rt_mcp_add_int(&result->text, end);
	ld_string_buf_add(&result->text, dd_string_cstr(" of "));
	rt_mcp_add_int(&result->text, total);
	ld_string_buf_add(&result->text, dd_string_cstr(modified ? ", modified):\n" : "):\n"));
	ld_string_buf_add(&result->text, body);

	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, dd_string_cstr("path"), path);
	txt_json_writer_member_integer(json, dd_string_cstr("total_lines"), total);
	txt_json_writer_member_integer(json, dd_string_cstr("start_line"), start);
	txt_json_writer_member_integer(json, dd_string_cstr("end_line"), end);
	txt_json_writer_member_boolean(json, dd_string_cstr("modified"), modified);
	txt_json_writer_member_boolean(json, dd_string_cstr("read_only"), txt_buffer_is_read_only(buffer));
	txt_json_writer_key(json, dd_string_cstr("cursor"));
	txt_json_writer_object(json);
	txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)cursor.y + 1);
	txt_json_writer_member_integer(json, dd_string_cstr("column"), (int64_t)cursor.x + 1);
	txt_json_writer_end_object(json);
	if (txt_buffer_has_selection(buffer))
	{
		const txt_selection sel = txt_buffer_selection(buffer);
		txt_json_writer_key(json, dd_string_cstr("selection"));
		txt_json_writer_object(json);
		txt_json_writer_member_integer(json, dd_string_cstr("start_line"), (int64_t)sel.start.y + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("start_column"), (int64_t)sel.start.x + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("end_line"), (int64_t)sel.end.y + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("end_column"), (int64_t)sel.end.x + 1);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_member_text(json, dd_string_cstr("text"), body);
	txt_json_writer_end_object(json);
	dd_arena_restore(scratch, mark);
}

static void rt_mcp_tool_document_edit(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (rt_mcp_refused_while_modal(call)) return;
	ui_agent_result* result = ui_agent_call_result(call);
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc == NULL)
	{
		ui_agent_result_fail(result, dd_string_cstr("No document is open."));
		return;
	}
	txt_buffer* buffer = rt_doc_buffer(doc);
	if (txt_buffer_is_read_only(buffer))
	{
		ui_agent_result_fail(result, dd_string_cstr("The active document is read-only."));
		return;
	}

	const dd_string replacement = rt_mcp_text(call, "text", "");
	const int64_t total = (int64_t)txt_buffer_line_count(buffer);
	txt_selection range = txt_buffer_all(buffer);
	if (rt_mcp_has(call, "start_line") || rt_mcp_has(call, "end_line"))
	{
		const int64_t start_1 = rt_mcp_int(call, "start_line", 1);
		const int64_t end_1 = rt_mcp_int(call, "end_line", start_1);
		if (start_1 < 1 || start_1 > total + 1 || end_1 < start_1 - 1 || end_1 > total)
		{
			rt_mcp_fail_range(result, start_1, end_1, total);
			return;
		}
		if (end_1 == start_1 - 1)
		{
			// An insertion before start_1, or at the end of the document past its last line.
			const txt_location at = start_1 <= total ? (txt_location){0, (int32_t)(start_1 - 1)}
			                                         : txt_buffer_end(buffer);
			range.start = at;
			range.end = at;
		}
		else
		{
			const int32_t last = (int32_t)(end_1 - 1);
			const int32_t end_len = (int32_t)txt_buffer_line(buffer, (size_t)last).len;
			range.start = (txt_location){0, (int32_t)(start_1 - 1)};
			range.end = (txt_location){end_len, last};
		}
	}

	// A call that fails changes nothing, so the save's target is checked before the edit. Once the edit is made the call
	// succeeds: a save that then fails or waits for the user's answer is told in `saved` and the text, and the edit stays,
	// so a retry need not make it again.
	const dd_string save_as = rt_mcp_text(call, "save_as", "");
	const bool save = save_as.len != 0 || rt_mcp_flag(call, "save", false);
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_string target = dd_string_make(NULL, 0);
	if (save_as.len != 0)
	{
		if (rt_path_normalize(save_as, scratch, &target) != DD_OK || !rt_path_is_usable(target))
		{
			rt_mcp_fail_named(result, "Cannot save to ", save_as);
			dd_arena_restore(scratch, mark);
			return;
		}
		const dd_status preflight = rt_flow_save_preflight(target);
		if (preflight != DD_OK)
		{
			rt_mcp_fail_save(result, target, preflight);
			dd_arena_restore(scratch, mark);
			return;
		}
	}
	else if (save)
	{
		const dd_string path = rt_doc_path(doc);
		if (path.len == 0 || !rt_path_is_usable(path))
		{
			ui_agent_result_fail(result, dd_string_cstr("Document has no path on disk: pass save_as instead."));
			dd_arena_restore(scratch, mark);
			return;
		}
		target = dd_arena_string(scratch, path);
		if (target.p == NULL)
		{
			ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
			dd_arena_restore(scratch, mark);
			return;
		}
	}

	// One undo step, as C++'s undo_group: the group is ended whatever the edit answers.
	txt_group group;
	dd_status status = txt_group_begin(buffer, &group);
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		dd_arena_restore(scratch, mark);
		return;
	}
	txt_selection after = range;
	status = txt_buffer_replace_text(&group, range, replacement, &after);
	txt_group_end(&group);
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		dd_arena_restore(scratch, mark);
		return;
	}
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_LISTS | RT_INVALID_TITLE);

	bool saved = false;
	bool asked = false;
	dd_status save_status = DD_OK;
	if (save)
	{
		const bool question_before = rt_main_question_open();
		save_status = rt_flow_save_active(target);
		// The save wrote the file only when the document now holds the target's path, unmodified.
		saved = save_status == DD_OK && !txt_buffer_is_modified(rt_doc_buffer(doc)) &&
		        rt_path_compare(rt_doc_path(doc), target) == 0;
		asked = !saved && !question_before && rt_main_question_open();
		if (saved) rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_TITLE);
	}

	// The counts are read after the save, which may have moved the document to a new path.
	buffer = rt_doc_buffer(doc);
	const int64_t lines = (int64_t)txt_buffer_line_count(buffer);
	const bool modified = txt_buffer_is_modified(buffer);
	ld_string_buf_add(&result->text, dd_string_cstr("Edited document ("));
	rt_mcp_add_int(&result->text, lines);
	ld_string_buf_add(&result->text, dd_string_cstr(" lines"));
	if (modified) ld_string_buf_add(&result->text, dd_string_cstr(", modified"));
	if (saved) ld_string_buf_add(&result->text, dd_string_cstr(", saved"));
	ld_string_buf_add(&result->text, dd_string_cstr(")."));
	if (save && !saved)
	{
		ld_string_buf_add(&result->text, dd_string_cstr(" The edit is made, but "));
		ld_string_buf_add(&result->text, target);
		if (asked)
			ld_string_buf_add(&result->text,
			                  dd_string_cstr(
								  " was not saved: it changed on disk, and the window asks whether to overwrite it."));
		else
		{
			ld_string_buf_add(&result->text, dd_string_cstr(" was not saved ("));
			ld_string_buf_add(&result->text,
			                  save_status != DD_OK ? dd_status_name(save_status) : dd_string_cstr("not written"));
			ld_string_buf_add(&result->text, dd_string_cstr(")."));
		}
	}
	dd_arena_restore(scratch, mark);
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_integer(json, dd_string_cstr("total_lines"), lines);
	txt_json_writer_member_boolean(json, dd_string_cstr("modified"), modified);
	txt_json_writer_member_boolean(json, dd_string_cstr("saved"), saved);
	txt_json_writer_member_text(json, dd_string_cstr("path"), rt_doc_path(doc));
	txt_json_writer_end_object(json);
}

static void rt_mcp_tool_search_files(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (rt_mcp_refused_while_modal(call)) return;
	ui_agent_result* result = ui_agent_call_result(call);
	rt_mcp_wait* wait = rt_mcp_wait_take();
	if (wait == NULL)
	{
		ui_agent_result_fail(result,
		                     dd_string_cstr("Too many of these calls are waiting: wait_until_idle, then try again."));
		return;
	}
	const dd_string query = rt_mcp_text(call, "query", "");
	wait->limit = (size_t)rt_mcp_int(call, "limit", 100);
	if (!rt_mcp_wait_keep(query, &wait->text))
	{
		rt_mcp_wait_release(wait);
		ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
		return;
	}
	const dd_status status = rt_search_run(query, RT_SEARCH_TEXT, true);
	if (status != DD_OK)
	{
		rt_mcp_wait_release(wait);
		ui_agent_result_fail(result, dd_status_name(status));
		return;
	}
	rt_mcp_show_search();
	// C++ starts the search at once (run_pending_search), without the typing debounce. rt_search starts it only once the
	// debounce has passed, so the wait covers that; an immediate start needs a declaration rt_search does not make yet.
	ui_agent_call_answer_when(call, rt_mcp_ready_search, NULL, 50, rt_mcp_wait_ms(rt_mcp_number(call, "wait_s", 15.0)),
	                          false, rt_mcp_answer_search, wait);
}

// The sort keys of the symbols tool. Each comparison ends on the row's order, so equal rows keep the order they were found in.
static int rt_mcp_order(uint32_t a, uint32_t b)
{
	return a < b ? -1 : (a > b ? 1 : 0);
}

static uint32_t rt_mcp_span(const rt_symbol* sym)
{
	return sym->end_line >= sym->line ? sym->end_line - sym->line + 1 : 1;
}

static int rt_mcp_by_default(const void* a, const void* b)
{
	const rt_mcp_symbol* x = a;
	const rt_mcp_symbol* y = b;
	if (x->rank != y->rank) return x->rank < y->rank ? -1 : 1;
	const bool x_def = (x->sym->flags & RT_SYMBOL_DEFINITION) != 0;
	const bool y_def = (y->sym->flags & RT_SYMBOL_DEFINITION) != 0;
	if (x_def != y_def) return x_def ? -1 : 1;
	return rt_mcp_order(x->order, y->order);
}

static int rt_mcp_by_complexity(const void* a, const void* b)
{
	const rt_mcp_symbol* x = a;
	const rt_mcp_symbol* y = b;
	if (x->sym->complexity != y->sym->complexity) return x->sym->complexity > y->sym->complexity ? -1 : 1;
	if (x->sym->max_nesting != y->sym->max_nesting) return x->sym->max_nesting > y->sym->max_nesting ? -1 : 1;
	return rt_mcp_order(x->order, y->order);
}

static int rt_mcp_by_size(const void* a, const void* b)
{
	const rt_mcp_symbol* x = a;
	const rt_mcp_symbol* y = b;
	const uint32_t x_span = rt_mcp_span(x->sym);
	const uint32_t y_span = rt_mcp_span(y->sym);
	if (x_span != y_span) return x_span > y_span ? -1 : 1;
	return rt_mcp_order(x->order, y->order);
}

// The block of the newest frozen symbol index, or null until one has landed.
static const dd_block* rt_mcp_index_block(void)
{
	const rt_input* input = rt_state()->index.input;
	return input != NULL ? input->block : NULL;
}

static void rt_mcp_tool_symbols_markdown(rt_doc* doc, dd_string query, size_t limit, ui_agent_result* result)
{
	txt_buffer* buffer = rt_doc_buffer(doc);
	const dd_string file_path = rt_doc_path(doc);
	const size_t line_count = txt_buffer_line_count(buffer);
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, dd_string_cstr("scope"), dd_string_cstr("file"));
	txt_json_writer_key(json, dd_string_cstr("symbols"));
	txt_json_writer_array(json);

	ld_string_buf list_text = rt_mcp_text_buf(4096);
	bool in_fence = false;
	uint8_t fence[3] = {0};
	size_t total = 0;
	size_t shown = 0;
	static const char* const levels[] = {"H1", "H2", "H3", "H4", "H5", "H6"};

	for (size_t i = 0; i < line_count; ++i)
	{
		const dd_string raw = txt_buffer_line(buffer, i);
		size_t indent = 0;
		while (indent < raw.len && (raw.p[indent] == ' ' || raw.p[indent] == '\t')) ++indent;
		dd_string line = ld_string_sub(raw, indent, raw.len - indent);
		if (line.len >= 3 && ((line.p[0] == '`' && line.p[1] == '`' && line.p[2] == '`') ||
		                      (line.p[0] == '~' && line.p[1] == '~' && line.p[2] == '~')))
		{
			const uint8_t marker[3] = {line.p[0], line.p[1], line.p[2]};
			if (!in_fence)
			{
				in_fence = true;
				memcpy(fence, marker, 3);
			}
			else if (memcmp(fence, marker, 3) == 0) in_fence = false;
			continue;
		}
		if (in_fence) continue;
		size_t level = 0;
		while (level < line.len && line.p[level] == '#') ++level;
		if (level == 0 || level > 6 || (level < line.len && line.p[level] != ' ' && line.p[level] != '\t')) continue;
		dd_string text = ld_string_sub(line, level, line.len - level);
		while (text.len > 0 && (text.p[0] == ' ' || text.p[0] == '\t')) text = ld_string_sub(text, 1, text.len - 1);
		while (text.len > 0 &&
		       (text.p[text.len - 1] == ' ' || text.p[text.len - 1] == '\t' || text.p[text.len - 1] == '#'))
			text = ld_string_sub(text, 0, text.len - 1);
		if (text.len == 0) continue;

		const dd_string sym_scope = dd_string_cstr(levels[level - 1]);
		if (query.len != 0 && !rt_mcp_icontains(text, query) && !rt_mcp_icontains(sym_scope, query)) continue;
		++total;
		if (shown >= limit) continue;
		++shown;
		const int64_t col = (int64_t)(text.p - raw.p) + 1;
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("name"), text);
		txt_json_writer_member_text(json, dd_string_cstr("scope"), sym_scope);
		txt_json_writer_member_text(json, dd_string_cstr("kind"), dd_string_cstr("heading"));
		txt_json_writer_member_text(json, dd_string_cstr("file"), file_path);
		txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)i + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("end_line"), (int64_t)i + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("lines"), 1);
		txt_json_writer_member_integer(json, dd_string_cstr("column"), col);
		txt_json_writer_member_integer(json, dd_string_cstr("complexity"), 0);
		txt_json_writer_member_integer(json, dd_string_cstr("max_nesting"), 0);
		txt_json_writer_end_object(json);

		ld_string_buf_add(&list_text, dd_string_cstr("\n  heading "));
		ld_string_buf_add(&list_text, sym_scope);
		ld_string_buf_add(&list_text, dd_string_cstr("::"));
		ld_string_buf_add(&list_text, text);
		ld_string_buf_add(&list_text, dd_string_cstr(" (lines "));
		rt_mcp_add_int(&list_text, (int64_t)i + 1);
		ld_string_buf_add(&list_text, dd_string_cstr("-"));
		rt_mcp_add_int(&list_text, (int64_t)i + 1);
		ld_string_buf_add(&list_text, dd_string_cstr(", 1L, cx=0, nest=0)"));
	}
	txt_json_writer_end_array(json);
	txt_json_writer_member_integer(json, dd_string_cstr("total"), (int64_t)total);
	txt_json_writer_end_object(json);

	rt_mcp_add_int(&result->text, (int64_t)total);
	ld_string_buf_add(&result->text, dd_string_cstr(" file symbols (showing "));
	rt_mcp_add_int(&result->text, (int64_t)shown);
	ld_string_buf_add(&result->text, dd_string_cstr("):"));
	ld_string_buf_add(&result->text, ld_string_buf_text(&list_text));
}

// The symbols of the call's scope, once the overlay and, for the workspace, the index have settled (symbols).
static void rt_mcp_write_symbols(const rt_mcp_wait* wait, ui_agent_result* result)
{
	const dd_string scope = wait->scope;
	const dd_string query = wait->text;
	const dd_string sort = wait->sort;
	const size_t limit = wait->limit;
	const bool workspace = dd_string_eq(scope, dd_string_cstr("workspace"));
	const bool by_default = dd_string_eq(sort, dd_string_cstr("default"));
	const bool by_complexity = dd_string_eq(sort, dd_string_cstr("complexity"));
	const bool by_size = dd_string_eq(sort, dd_string_cstr("size"));

	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	size_t capacity = 0;
	rt_symbol_view in_file = {NULL, 0};
	rt_symbol_view* groups = &in_file;
	size_t group_count = 1;
	dd_string file_path = dd_string_cstr("");
	if (workspace)
	{
		const dd_status status = rt_index_workspace_symbols(scratch, &groups, &group_count, &capacity);
		if (status != DD_OK)
		{
			ui_agent_result_fail(result, dd_status_name(status));
			dd_arena_restore(scratch, mark);
			return;
		}
	}
	else
	{
		rt_doc* doc = rt_docs_active(&rt_state()->docs);
		if (doc != NULL && rt_doc_kind(doc) == RT_DOC_MARKDOWN)
		{
			rt_mcp_tool_symbols_markdown(doc, query, limit, result);
			dd_arena_restore(scratch, mark);
			return;
		}
		if (doc != NULL)
		{
			uint32_t file = 0;
			file_path = rt_doc_path(doc);
			if (rt_index_find_file(file_path, &file)) in_file = rt_index_in_file(file);
		}
		capacity = in_file.len;
	}

	rt_mcp_symbol* rows = NULL;
	if (capacity != 0)
	{
		rows = dd_arena_array(scratch, capacity, sizeof(rt_mcp_symbol), _Alignof(rt_mcp_symbol));
		if (rows == NULL)
		{
			ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
			dd_arena_restore(scratch, mark);
			return;
		}
	}
	size_t found = 0;
	size_t total = 0;
	for (size_t g = 0; g < group_count; ++g)
	{
		for (size_t i = 0; i < groups[g].len; ++i)
		{
			const rt_symbol* sym = &groups[g].p[i];
			const dd_string name = rt_index_name(sym->name);
			const dd_string sym_scope = rt_index_name(sym->scope);
			if (query.len != 0 && !rt_mcp_icontains(name, query) && !rt_mcp_icontains(sym_scope, query)) continue;
			if (workspace && by_complexity && sym->complexity == 0) continue;
			++total;
			const uint32_t rank = workspace ? rt_mcp_rank(name, query) : 0;
			if (!by_default || rank == 0 || found < limit * 8)
			{
				rows[found] = (rt_mcp_symbol){.sym = sym,
				                              .file = workspace ? rt_index_file_path(sym->file) : file_path,
				                              .order = (uint32_t)found,
				                              .rank = rank};
				++found;
			}
		}
	}
	if (found > 1 && (workspace || by_complexity || by_size))
	{
		int (*compare)(const void*, const void*) = by_complexity ? rt_mcp_by_complexity
		                                           : by_size     ? rt_mcp_by_size
		                                                         : rt_mcp_by_default;
		qsort(rows, found, sizeof(rt_mcp_symbol), compare);
	}

	const size_t shown = found < limit ? found : limit;
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, dd_string_cstr("scope"), scope);
	txt_json_writer_key(json, dd_string_cstr("symbols"));
	txt_json_writer_array(json);
	rt_mcp_add_int(&result->text, (int64_t)total);
	ld_string_buf_add(&result->text, dd_string_cstr(" "));
	ld_string_buf_add(&result->text, scope);
	ld_string_buf_add(&result->text, dd_string_cstr(" symbols (showing "));
	rt_mcp_add_int(&result->text, (int64_t)shown);
	ld_string_buf_add(&result->text, dd_string_cstr("):"));
	for (size_t i = 0; i < shown; ++i)
	{
		const rt_mcp_symbol* row = &rows[i];
		const rt_symbol* sym = row->sym;
		const dd_string name = rt_index_name(sym->name);
		const dd_string sym_scope = rt_index_name(sym->scope);
		const dd_string kind = rt_index_kind_name(sym->kind);
		const uint32_t end_line = sym->end_line >= sym->line ? sym->end_line : sym->line;
		const uint32_t span = end_line - sym->line + 1;
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("name"), name);
		txt_json_writer_member_text(json, dd_string_cstr("scope"), sym_scope);
		txt_json_writer_member_text(json, dd_string_cstr("kind"), kind);
		txt_json_writer_member_text(json, dd_string_cstr("file"), row->file);
		txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)sym->line + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("end_line"), (int64_t)end_line + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("lines"), (int64_t)span);
		txt_json_writer_member_integer(json, dd_string_cstr("column"), (int64_t)sym->column + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("complexity"), (int64_t)sym->complexity);
		txt_json_writer_member_integer(json, dd_string_cstr("max_nesting"), (int64_t)sym->max_nesting);
		txt_json_writer_end_object(json);

		ld_string_buf_add(&result->text, dd_string_cstr("\n  "));
		ld_string_buf_add(&result->text, kind);
		ld_string_buf_add(&result->text, dd_string_cstr(" "));
		if (sym_scope.len != 0)
		{
			ld_string_buf_add(&result->text, sym_scope);
			ld_string_buf_add(&result->text, dd_string_cstr("::"));
		}
		ld_string_buf_add(&result->text, name);
		ld_string_buf_add(&result->text, workspace ? dd_string_cstr(" (") : dd_string_cstr(" (lines "));
		if (workspace)
		{
			ld_string_buf_add(&result->text, row->file);
			ld_string_buf_add(&result->text, dd_string_cstr(":"));
		}
		rt_mcp_add_int(&result->text, (int64_t)sym->line + 1);
		ld_string_buf_add(&result->text, dd_string_cstr("-"));
		rt_mcp_add_int(&result->text, (int64_t)end_line + 1);
		ld_string_buf_add(&result->text, dd_string_cstr(", "));
		rt_mcp_add_int(&result->text, (int64_t)span);
		ld_string_buf_add(&result->text, dd_string_cstr("L, cx="));
		rt_mcp_add_int(&result->text, (int64_t)sym->complexity);
		ld_string_buf_add(&result->text, dd_string_cstr(", nest="));
		rt_mcp_add_int(&result->text, (int64_t)sym->max_nesting);
		ld_string_buf_add(&result->text, dd_string_cstr(")"));
	}
	txt_json_writer_end_array(json);
	txt_json_writer_member_integer(json, dd_string_cstr("total"), (int64_t)total);
	txt_json_writer_end_object(json);
	dd_arena_restore(scratch, mark);
}

static bool rt_mcp_ready_symbols(void* ctx)
{
	const rt_mcp_wait* wait = ctx;
	if (!rt_cparse_settled()) return false;
	return !dd_string_eq(wait->scope, dd_string_cstr("workspace")) || !rt_mcp_index_busy();
}

static void rt_mcp_answer_symbols(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	rt_mcp_wait* wait = ctx;
	rt_mcp_write_symbols(wait, result);
	rt_mcp_wait_release(wait);
}

static void rt_mcp_tool_symbols(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	rt_mcp_wait* wait = rt_mcp_wait_take();
	if (wait == NULL)
	{
		ui_agent_result_fail(result,
		                     dd_string_cstr("Too many of these calls are waiting: wait_until_idle, then try again."));
		return;
	}
	wait->limit = (size_t)rt_mcp_int(call, "limit", 100);
	if (!rt_mcp_wait_keep(rt_mcp_text(call, "scope", "file"), &wait->scope) ||
	    !rt_mcp_wait_keep(rt_mcp_text(call, "query", ""), &wait->text) ||
	    !rt_mcp_wait_keep(rt_mcp_text(call, "sort", "default"), &wait->sort))
	{
		rt_mcp_wait_release(wait);
		ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
		return;
	}
	// An edit's symbols are parsed on a job: the answer waits for them, and for the index when it reads the workspace.
	ui_agent_call_answer_when(call, rt_mcp_ready_symbols, wait, 0, 15000, false, rt_mcp_answer_symbols, wait);
}

static void rt_mcp_tool_references(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const dd_string symbol = rt_mcp_text(call, "symbol", "");
	const size_t limit = (size_t)rt_mcp_int(call, "limit", 100);
	const dd_status status = rt_refs_find(symbol);
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		return;
	}
	const rt_ref_list hits = rt_refs_hits();
	const size_t shown = limit < hits.len ? limit : hits.len;
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, dd_string_cstr("symbol"), symbol);
	txt_json_writer_member_integer(json, dd_string_cstr("total"), (int64_t)hits.len);
	txt_json_writer_member_boolean(json, dd_string_cstr("limit_reached"), rt_state()->refs.limit_reached);
	txt_json_writer_key(json, dd_string_cstr("matches"));
	txt_json_writer_array(json);
	rt_mcp_add_int(&result->text, (int64_t)hits.len);
	ld_string_buf_add(&result->text, dd_string_cstr(" references to '"));
	ld_string_buf_add(&result->text, symbol);
	ld_string_buf_add(&result->text, dd_string_cstr("' (showing "));
	rt_mcp_add_int(&result->text, (int64_t)shown);
	ld_string_buf_add(&result->text, dd_string_cstr("):"));
	for (size_t i = 0; i < shown; ++i)
	{
		const rt_ref_hit* hit = &hits.p[i];
		const dd_string file = hit->path.len != 0 ? hit->path : rt_index_file_path(hit->file);
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("file"), file);
		txt_json_writer_member_integer(json, dd_string_cstr("line"), (int64_t)hit->line + 1);
		txt_json_writer_member_integer(json, dd_string_cstr("column"), (int64_t)hit->column + 1);
		txt_json_writer_member_text(json, dd_string_cstr("enclosing"), hit->enclosing);
		txt_json_writer_member_text(json, dd_string_cstr("text"), hit->line_text);
		txt_json_writer_end_object(json);
		ld_string_buf_add(&result->text, dd_string_cstr("\n  "));
		ld_string_buf_add(&result->text, file);
		ld_string_buf_add(&result->text, dd_string_cstr(":"));
		rt_mcp_add_int(&result->text, (int64_t)hit->line + 1);
		ld_string_buf_add(&result->text, dd_string_cstr(" ["));
		ld_string_buf_add(&result->text, hit->enclosing);
		ld_string_buf_add(&result->text, dd_string_cstr("] "));
		ld_string_buf_add(&result->text, hit->line_text);
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);
}

static void rt_mcp_write_git_status(ui_agent_result* result)
{
	size_t count = 0;
	rt_repo entry;
	while (rt_workspace_repo_at(count, &entry)) ++count;
	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_key(json, dd_string_cstr("repositories"));
	txt_json_writer_array(json);
	rt_mcp_add_int(&result->text, (int64_t)count);
	ld_string_buf_add(&result->text, dd_string_cstr(" repositories:"));
	for (size_t i = 0; i < count; ++i)
	{
		if (!rt_workspace_repo_at(i, &entry)) break;
		rt_repo_status status = {0};
		const bool answered = rt_workspace_repo_status(i, &status);
		const bool known = answered && status.known;
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("name"), entry.name);
		txt_json_writer_member_text(json, dd_string_cstr("path"), entry.path);
		txt_json_writer_member_boolean(json, dd_string_cstr("git"), entry.git);
		txt_json_writer_member_boolean(json, dd_string_cstr("status_known"), known);
		if (known)
		{
			txt_json_writer_member_text(json, dd_string_cstr("branch"), status.branch);
			txt_json_writer_member_text(json, dd_string_cstr("upstream"), status.upstream);
			txt_json_writer_member_integer(json, dd_string_cstr("ahead"), (int64_t)status.ahead);
			txt_json_writer_member_integer(json, dd_string_cstr("behind"), (int64_t)status.behind);
			txt_json_writer_member_integer(json, dd_string_cstr("changed"), (int64_t)status.changed);
			txt_json_writer_member_integer(json, dd_string_cstr("untracked"), (int64_t)status.untracked);
			txt_json_writer_key(json, dd_string_cstr("files"));
			txt_json_writer_array(json);
			const size_t fcount = rt_workspace_status_count(i);
			for (size_t k = 0; k < fcount; ++k)
			{
				dd_string fpath = dd_string_cstr("");
				uint32_t code = 0;
				if (!rt_workspace_status_at(i, k, &fpath, &code)) continue;
				rt_file_status fs = {0};
				const bool has_fs = rt_workspace_file_status(i, fpath, &fs);
				const uint8_t ch = (uint8_t)(code != 0 ? code : ' ');
				txt_json_writer_object(json);
				txt_json_writer_member_text(json, dd_string_cstr("path"), fpath);
				txt_json_writer_member_text(json, dd_string_cstr("code"), dd_string_make(&ch, 1));
				txt_json_writer_member_integer(json, dd_string_cstr("added"), has_fs ? (int64_t)fs.added : -1);
				txt_json_writer_member_integer(json, dd_string_cstr("removed"), has_fs ? (int64_t)fs.removed : -1);
				txt_json_writer_end_object(json);
			}
			txt_json_writer_end_array(json);
		}
		txt_json_writer_end_object(json);

		ld_string_buf_add(&result->text, dd_string_cstr("\n  "));
		ld_string_buf_add(&result->text, entry.name);
		if (known)
		{
			ld_string_buf_add(&result->text, dd_string_cstr(" ("));
			ld_string_buf_add(&result->text, status.branch);
			ld_string_buf_add(&result->text, dd_string_cstr("): "));
			rt_mcp_add_int(&result->text, (int64_t)status.changed);
			ld_string_buf_add(&result->text, dd_string_cstr(" changed, "));
			rt_mcp_add_int(&result->text, (int64_t)status.untracked);
			ld_string_buf_add(&result->text, dd_string_cstr(" untracked"));
		}
		else
		{
			ld_string_buf_add(&result->text, dd_string_cstr(": no git status"));
		}
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);
}

static void rt_mcp_answer_git(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ctx;
	(void)ready;
	rt_mcp_write_git_status(result);
}

static bool rt_mcp_ready_git(void* ctx)
{
	(void)ctx;
	return !rt_mcp_job(RT_JOB_GIT);
}

static void rt_mcp_tool_git_status(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	if (rt_mcp_flag(call, "refresh", false))
	{
		const dd_status status = rt_workspace_status();
		if (status != DD_OK)
		{
			ui_agent_result_fail(result, dd_status_name(status));
			return;
		}
	}
	ui_agent_call_answer_when(call, rt_mcp_ready_git, NULL, 0, 15000, false, rt_mcp_answer_git, NULL);
}

// review's note: a path, its 1-based line and its text. False when it answered an error.
static bool rt_mcp_review_note(ui_agent_call* call)
{
	ui_agent_result* result = ui_agent_call_result(call);
	const dd_string raw = rt_mcp_text(call, "path", "");
	const dd_string text = rt_mcp_text(call, "text", "");
	const int32_t line = (int32_t)rt_mcp_int(call, "line", 0) - 1;
	if (raw.len == 0 || text.len == 0)
	{
		ui_agent_result_fail(result, dd_string_cstr("note needs a path and its text."));
		return false;
	}
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_string path = raw;
	dd_status status = rt_path_normalize(raw, scratch, &path);
	uint32_t id = 0;
	if (status == DD_OK) status = rt_review_note_add(path, line, text, &id);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		return false;
	}
	rt_flow_invalidate(RT_INVALID_REVIEW);
	return true;
}

static void rt_mcp_tool_review(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	const dd_string action_name = rt_mcp_text(call, "action", "list");
	rt_mcp_review_action action = RT_MCP_REVIEW_LIST;
	if (dd_string_eq(action_name, dd_string_cstr("checkpoint"))) action = RT_MCP_REVIEW_CHECKPOINT;
	else if (dd_string_eq(action_name, dd_string_cstr("clear_checkpoint"))) action = RT_MCP_REVIEW_CLEAR_CHECKPOINT;
	else if (dd_string_eq(action_name, dd_string_cstr("mark_reviewed"))) action = RT_MCP_REVIEW_MARK_REVIEWED;
	else if (dd_string_eq(action_name, dd_string_cstr("note"))) action = RT_MCP_REVIEW_NOTE;
	else if (dd_string_eq(action_name, dd_string_cstr("prompt"))) action = RT_MCP_REVIEW_PROMPT;

	dd_status status = DD_OK;
	if (action == RT_MCP_REVIEW_MARK_REVIEWED)
	{
		const dd_string raw = rt_mcp_text(call, "path", "");
		dd_arena* scratch = rt_mcp_scratch();
		const dd_arena_mark mark = dd_arena_save(scratch);
		dd_string path = raw;
		if (raw.len != 0 && rt_path_is_usable(raw)) (void)rt_path_normalize(raw, scratch, &path);
		if (path.len == 0 || !rt_review_contains(path))
		{
			dd_arena_restore(scratch, mark);
			ui_agent_result_fail(result, dd_string_cstr("path is not a file in the review."));
			return;
		}
		if (!rt_review_is_reviewed(path)) status = rt_review_set_reviewed(path, true);
		dd_arena_restore(scratch, mark);
	}
	else if (action == RT_MCP_REVIEW_CHECKPOINT) status = rt_review_checkpoint_save();
	else if (action == RT_MCP_REVIEW_CLEAR_CHECKPOINT) status = rt_review_checkpoint_clear();
	else if (action == RT_MCP_REVIEW_NOTE && !rt_mcp_review_note(call)) return;
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		return;
	}

	const rt_app* app = rt_state();
	if (rt_mcp_flag(call, "refresh", false))
	{
		status = rt_workspace_status();
		if (status == DD_OK) status = rt_review_build();
	}
	else if (app->review.block == NULL && !rt_mcp_job(RT_JOB_REVIEW) && app->review.due_ms == 0)
	{
		status = rt_review_build();
	}
	if (status != DD_OK)
	{
		ui_agent_result_fail(result, dd_status_name(status));
		return;
	}

	rt_mcp_wait* wait = rt_mcp_wait_take();
	if (wait == NULL)
	{
		ui_agent_result_fail(result,
		                     dd_string_cstr("Too many of these calls are waiting: wait_until_idle, then try again."));
		return;
	}
	wait->action = action;
	ui_agent_call_answer_when(call, rt_mcp_ready_review, NULL, 0, 30000, false, rt_mcp_answer_review, wait);
}

static void rt_mcp_tool_projects(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (rt_projects_count() == 0)
	{
		const dd_status status = rt_projects_detect();
		if (status != DD_OK)
		{
			ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(status));
			return;
		}
	}
	ui_agent_call_answer_when(call, rt_mcp_ready_projects, NULL, 0, 15000, false, rt_mcp_answer_projects, NULL);
}

static rt_explore_lens rt_mcp_lens(dd_string name)
{
	if (dd_string_eq(name, dd_string_cstr("changes"))) return RT_LENS_CHANGES;
	if (dd_string_eq(name, dd_string_cstr("dependencies"))) return RT_LENS_DEPENDENCIES;
	if (dd_string_eq(name, dd_string_cstr("hotspots"))) return RT_LENS_HOTSPOTS;
	if (dd_string_eq(name, dd_string_cstr("trends"))) return RT_LENS_TRENDS;
	return RT_LENS_MAP;
}

static rt_explore_color rt_mcp_color(dd_string name)
{
	if (dd_string_eq(name, dd_string_cstr("heat"))) return RT_COLOR_HEAT;
	if (dd_string_eq(name, dd_string_cstr("health"))) return RT_COLOR_HEALTH;
	if (dd_string_eq(name, dd_string_cstr("git"))) return RT_COLOR_GIT;
	if (dd_string_eq(name, dd_string_cstr("findings"))) return RT_COLOR_FINDINGS;
	return RT_COLOR_LANGUAGE;
}

static rt_explore_dep_scope rt_mcp_dep_scope(dd_string name)
{
	if (dd_string_eq(name, dd_string_cstr("repos"))) return RT_DEP_REPOS;
	if (dd_string_eq(name, dd_string_cstr("targets"))) return RT_DEP_TARGETS;
	if (dd_string_eq(name, dd_string_cstr("file"))) return RT_DEP_ACTIVE_FILE;
	if (dd_string_eq(name, dd_string_cstr("dsm"))) return RT_DEP_DSM;
	return RT_DEP_INCLUDES;
}

// The code category a filter names. "other" is the last category; "clear" is handled by the caller.
static rt_code_category rt_mcp_category(dd_string name)
{
	if (dd_string_eq(name, dd_string_cstr("cpp_source"))) return RT_CODE_CPP_SOURCE;
	if (dd_string_eq(name, dd_string_cstr("cpp_header"))) return RT_CODE_CPP_HEADER;
	if (dd_string_eq(name, dd_string_cstr("rust"))) return RT_CODE_RUST;
	if (dd_string_eq(name, dd_string_cstr("csharp"))) return RT_CODE_CSHARP;
	if (dd_string_eq(name, dd_string_cstr("typescript"))) return RT_CODE_TYPESCRIPT;
	if (dd_string_eq(name, dd_string_cstr("build"))) return RT_CODE_BUILD;
	if (dd_string_eq(name, dd_string_cstr("docs"))) return RT_CODE_DOCS;
	if (dd_string_eq(name, dd_string_cstr("scripts"))) return RT_CODE_SCRIPTS;
	if (dd_string_eq(name, dd_string_cstr("data"))) return RT_CODE_DATA;
	return RT_CODE_OTHER;
}

static dd_string rt_mcp_normalize_prefix(dd_string raw, dd_arena* arena)
{
	if (raw.len == 0) return dd_string_cstr("");
	uint8_t* buf = dd_arena_alloc_uninit(arena, raw.len + 2, 1);
	if (buf == NULL) return dd_string_cstr("");
	size_t n = 0;
	for (size_t i = 0; i < raw.len; ++i)
	{
		const uint8_t ch = (uint8_t)(raw.p[i] == '\\' ? '/' : raw.p[i]);
		if (n == 0 && ch == '/') continue;
		buf[n++] = ch;
	}
	if (n != 0 && buf[n - 1] != '/') buf[n++] = '/';
	buf[n] = '\0';
	return dd_string_make(buf, n);
}

static void rt_mcp_tool_explore_info(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result* result = ui_agent_call_result(call);
	if (rt_mcp_has(call, "open") && rt_mcp_flag(call, "open", false) != rt_explore_shown()) rt_explore_toggle();
	if (rt_mcp_has(call, "lens")) rt_explore_set_lens(rt_mcp_lens(rt_mcp_text(call, "lens", "map")));
	if (rt_mcp_has(call, "color")) rt_explore_set_color(rt_mcp_color(rt_mcp_text(call, "color", "language")));
	if (rt_mcp_has(call, "dep_scope"))
		rt_explore_set_dep_scope(rt_mcp_dep_scope(rt_mcp_text(call, "dep_scope", "includes")));
	if (rt_mcp_has(call, "changes_as_map"))
		rt_explore_view_set_changes_as_map(rt_mcp_flag(call, "changes_as_map", false));
	if (rt_mcp_has(call, "filter_category"))
	{
		const dd_string category = rt_mcp_text(call, "filter_category", "clear");
		rt_sidebar_state* sidebar = &rt_state()->sidebar;
		if (dd_string_eq(category, dd_string_cstr("clear")))
		{
			sidebar->filter_category = RT_CODE_COUNT;
			sidebar->filter_day = 0;
		}
		else
		{
			sidebar->filter_category = rt_mcp_category(category);
		}
		rt_flow_invalidate(RT_INVALID_LISTS);
	}

	if (rt_mcp_explore_busy())
		ui_agent_call_answer_when(call, rt_mcp_ready_explore, NULL, 50, 15000, false, rt_mcp_answer_explore, NULL);
	else rt_mcp_write_explore(result);
}

static void rt_mcp_tool_change_briefing(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (rt_state()->review.generation == 0) rt_review_restart();
	ui_agent_result* result = ui_agent_call_result(call);
	const uint32_t max_files = (uint32_t)rt_mcp_clamp(rt_mcp_int(call, "max_files", 40), 1, 200);
	bool toggled = false;
	if (rt_mcp_has(call, "mark_reviewed"))
	{
		const dd_string raw = rt_mcp_text(call, "mark_reviewed", "");
		if (raw.len != 0)
		{
			dd_arena* scratch = rt_mcp_scratch();
			const dd_arena_mark mark = dd_arena_save(scratch);
			dd_string path = raw;
			if (rt_path_is_usable(raw)) (void)rt_path_normalize(raw, scratch, &path);
			const bool cur = rt_review_is_reviewed(path);
			(void)rt_review_set_reviewed(path, !cur);
			rt_flow_invalidate(RT_INVALID_REVIEW | RT_INVALID_EXPLORE);
			toggled = true;
			dd_arena_restore(scratch, mark);
		}
	}
	if (rt_explore_model() == NULL || toggled)
	{
		const dd_status status = rt_explore_build();
		if (status != DD_OK)
		{
			ui_agent_result_fail(result, dd_status_name(status));
			return;
		}
	}
	if (rt_mcp_explore_busy())
	{
		rt_mcp_wait* wait = rt_mcp_wait_take();
		if (wait == NULL)
		{
			ui_agent_result_fail(result, dd_string_cstr(
											 "Too many of these calls are waiting: wait_until_idle, then try again."));
			return;
		}
		wait->max_files = max_files;
		ui_agent_call_answer_when(call, rt_mcp_ready_explore, NULL, 50, 15000, false, rt_mcp_answer_briefing, wait);
	}
	else
	{
		rt_mcp_write_briefing(max_files, result);
	}
}

static void rt_mcp_tool_code_quality(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	if (rt_state()->review.generation == 0) rt_review_restart();
	ui_agent_result* result = ui_agent_call_result(call);
	const dd_string path = rt_mcp_text(call, "path", "");
	const dd_string raw_prefix = rt_mcp_text(call, "path_prefix", "");
	const bool exclude_tests = rt_mcp_flag(call, "exclude_tests", true);
	const bool exclude_generated = rt_mcp_flag(call, "exclude_generated", true);
	const uint32_t limit = (uint32_t)rt_mcp_clamp(rt_mcp_int(call, "limit", 15), 1, 50);

	if (rt_explore_model() == NULL)
	{
		const dd_status status = rt_explore_build();
		if (status != DD_OK)
		{
			ui_agent_result_fail(result, dd_status_name(status));
			return;
		}
	}
	if (rt_mcp_explore_busy() || rt_mcp_job(RT_JOB_HISTORY))
	{
		rt_mcp_wait* wait = rt_mcp_wait_take();
		if (wait == NULL)
		{
			ui_agent_result_fail(result, dd_string_cstr(
											 "Too many of these calls are waiting: wait_until_idle, then try again."));
			return;
		}
		wait->exclude_tests = exclude_tests;
		wait->exclude_generated = exclude_generated;
		wait->quality_limit = limit;
		const dd_string norm_prefix = rt_mcp_normalize_prefix(raw_prefix, &rt_mcp_agent()->waits_text);
		if (!rt_mcp_wait_keep(path, &wait->text))
		{
			rt_mcp_wait_release(wait);
			ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
			return;
		}
		wait->prefix = norm_prefix;
		ui_agent_call_answer_when(call, rt_mcp_ready_quality, NULL, 50, 15000, false, rt_mcp_answer_quality, wait);
		return;
	}
	dd_arena* scratch = rt_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	const rt_explore_quality_query query = {
		.path = path,
		.prefix = rt_mcp_normalize_prefix(raw_prefix, scratch),
		.exclude_tests = exclude_tests,
		.exclude_generated = exclude_generated,
		.limit = limit,
	};
	rt_mcp_write_quality(&query, result);
	dd_arena_restore(scratch, mark);
}

// ---- The table -----------------------------------------------------------------------------------------------------------

static const ui_agent_topic rt_mcp_topics[] = {
	{
		.name = DD_STR("overview"),
		.text = DD_STR(
			"Using Rethinkify over MCP:\n"
			"- open opens a file (with optional 1-based line and column) or opens a directory as the workspace.\n"
			"- document_read reads lines of the active document along with caret position, selection and view mode.\n"
			"- document_edit replaces a 1-based line range (or the whole buffer) through undo, optionally saving to "
			"disk or a new save_as path (requires write).\n"
			"- search_files searches the workspace's files for text: open documents as edited, the rest from disk.\n"
			"- symbols lists polyglot declarations with end_line, line count, Cognitive Complexity and nesting "
			"(supports sort=default|complexity|size in file or workspace scope).\n"
			"- references finds the uses of a C or C++ identifier, outside comments and strings, reading the files the "
			"reverse index says hold it.\n"
			"- explore_info opens/switches Explore lenses (map, changes, dependencies, hotspots, trends), color modes "
			"(language, heat, health, git, findings), and dependency views (includes, file, repos, targets, dsm).\n"
			"- code_quality audits any clean or dirty codebase (or one file via path=...) for Code Health, exact "
			"Tarjan dependency cycles, Lakos NCCD, top complex functions, Complexity x Churn hotspots, coupling "
			"(Ca/Ce/Instability), duplicate blocks and git temporal co-change couples.\n"
			"- change_briefing returns the impact of the changes since the checkpoint: blast radius, missing tests, "
			"cycles touched.\n"
			"- review lists the review queue - every file changed since the checkpoint, or HEAD - with what the "
			"review found in each (weakened tests, swallowed errors, complexity added, copies, new dependencies), "
			"and the notes; action=checkpoint sets a checkpoint, action=note adds a note, action=prompt returns the "
			"prompt Copy as Prompt makes.\n"
			"- projects lists the projects the folder holds and the commands that run, build and test each.\n"
			"- git_status lists discovered repositories, branches and working-tree changes.\n"
			"- run_command runs navigation, review or edit commands; opening a folder console needs the launch tier."),
	},
};

static const ui_agent_tool rt_mcp_tool_table[] = {
	{
		.name = DD_STR("open"),
		.title = DD_STR("Open a file or workspace folder"),
		.description = DD_STR(
			"Opens a file (optionally jumping to a 1-based line and column) or opens a directory as the "
			"workspace folder, waiting for loading/indexing to settle, and returns the updated window state."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"minLength\":1,"
                               "\"description\":\"Full path of a file or workspace folder\"},"
                               "\"line\":{\"type\":\"integer\",\"minimum\":1,"
                               "\"description\":\"Optional 1-based line number to jump to\"},"
                               "\"column\":{\"type\":\"integer\",\"minimum\":1,"
                               "\"description\":\"Optional 1-based column number to jump to\"},"
                               "\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":60,"
                               "\"description\":\"Max seconds to wait for load/index (default 15)\"}},"
                               "\"required\":[\"path\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_open,
	},
	{
		.name = DD_STR("document_read"),
		.title = DD_STR("Read the active document"),
		.description = DD_STR(
			"Reads lines from the currently open document (1-based start_line and line_count), along with total line "
			"count, modified/read_only flags, caret position, selection and view mode."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"start_line\":{\"type\":\"integer\",\"minimum\":1,"
			"\"description\":\"1-based first line to read (default 1)\"},"
			"\"line_count\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2000,"
			"\"description\":\"Maximum lines to return (default 200)\"}},"
			"\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_document_read,
	},
	{
		.name = DD_STR("document_edit"),
		.title = DD_STR("Edit the active document"),
		.description = DD_STR(
			"Replaces a 1-based inclusive line range (start_line..end_line, or inserts before start_line when "
			"end_line = start_line - 1) or replaces the whole document when no range is given, through Rethinkify's "
			"undo stack. Optionally saves the document (save=true) or saves to a new full path (save_as)."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\","
			"\"description\":\"Replacement text\"},"
			"\"start_line\":{\"type\":\"integer\",\"minimum\":1,"
			"\"description\":\"1-based first line to replace (omit with end_line to replace whole document)\"},"
			"\"end_line\":{\"type\":\"integer\",\"minimum\":0,"
			"\"description\":\"1-based last line to replace inclusive (start_line - 1 inserts before start_line)\"},"
			"\"save\":{\"type\":\"boolean\",\"description\":\"Save the document to its current path after editing\"},"
			"\"save_as\":{\"type\":\"string\",\"description\":\"Save the document to this full path after editing\"}},"
			"\"required\":[\"text\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_WRITE,
		.flags = UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_document_edit,
	},
	{
		.name = DD_STR("search_files"),
		.title = DD_STR("Search text in workspace files"),
		.description = DD_STR(
			"Searches the files of the open workspace folder (open documents as edited, the rest from disk) using "
			"Rethinkify's search worker and returns matching files, 1-based line numbers, columns and matching line "
			"text."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\",\"minLength\":1,"
                               "\"description\":\"Text to search for\"},"
                               "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1000,"
                               "\"description\":\"Maximum matches to return (default 100)\"},"
                               "\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":60,"
                               "\"description\":\"Max seconds to wait for search (default 15)\"}},"
                               "\"required\":[\"query\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_search_files,
	},
	{
		.name = DD_STR("symbols"),
		.title = DD_STR("List polyglot code or Markdown symbols with complexity metrics"),
		.description = DD_STR(
			"Lists declarations in the active file (scope=file) or across the whole workspace (scope=workspace), "
			"including 1-based line, end_line, lines, Cognitive Complexity and max nesting. Optionally filter by "
			"query and sort by 'default', 'complexity', or 'size'."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"scope\":{\"type\":\"string\","
			"\"enum\":[\"file\",\"workspace\"],\"description\":\"file (default) or workspace\"},"
			"\"query\":{\"type\":\"string\","
			"\"description\":\"Optional case-insensitive substring filter on symbol name or scope\"},"
			"\"sort\":{\"type\":\"string\",\"enum\":[\"default\",\"complexity\",\"size\"],"
			"\"description\":\"Sort order: default (file line / relevance), complexity (highest Cognitive "
			"Complexity first), or size (longest span first)\"},"
			"\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1000,"
			"\"description\":\"Maximum symbols to return (default 100)\"}},"
			"\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_symbols,
	},
	{
		.name = DD_STR("references"),
		.title = DD_STR("Find lexical C/C++ references across workspace"),
		.description = DD_STR(
			"Finds lexical identifier references (skipping comments and string literals) for a C/C++ symbol across "
			"the workspace, annotated with each match's enclosing symbol and ranked by active file and repository."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"symbol\":{\"type\":\"string\",\"minLength\":1,"
                               "\"description\":\"C/C++ identifier name to find references for\"},"
                               "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":500,"
                               "\"description\":\"Maximum matches to return (default 100)\"}},"
                               "\"required\":[\"symbol\"],\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_references,
	},
	{
		.name = DD_STR("git_status"),
		.title = DD_STR("Read workspace git status"),
		.description = DD_STR(
			"Returns Rethinkify's read-only git status for every repository in the open workspace (branch, upstream, "
			"ahead/behind, modified and untracked files with line counts). Pass refresh=true to re-query git."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"refresh\":{\"type\":\"boolean\","
                               "\"description\":\"Re-run read-only git status before answering\"}},"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_git_status,
	},
	{
		.name = DD_STR("review"),
		.title = DD_STR("Read the review queue, set a checkpoint, add notes, or make the prompt"),
		.description = DD_STR(
			"The review of everything changed since the checkpoint (or HEAD before one is set): each file with its "
			"group (needs_eyes, skim, reviewed), line counts, complexity added, the functions it changed and what "
			"the review found - weakened or skipped tests, swallowed errors, suppressions, stubs, secrets, copies, "
			"unresolved includes, untested changes, new dependencies - and the notes written for the agent. "
			"action=checkpoint marks everything reviewed and reads later changes against what is on disk now; "
			"action=clear_checkpoint goes back to HEAD; action=mark_reviewed marks path reviewed; action=note adds "
			"a note (path, 1-based line, text); action=prompt returns the prompt Copy as Prompt makes."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\","
			"\"enum\":[\"list\",\"checkpoint\",\"clear_checkpoint\",\"mark_reviewed\",\"note\",\"prompt\"],"
			"\"description\":\"What to do (default list)\"},"
			"\"path\":{\"type\":\"string\",\"description\":\"A file, for mark_reviewed and note\"},"
			"\"line\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"1-based line, for note\"},"
			"\"text\":{\"type\":\"string\",\"description\":\"The note, for note\"},"
			"\"refresh\":{\"type\":\"boolean\",\"description\":\"Read the changes again before answering\"}},"
			"\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		// Not read-only: checkpoint, clear_checkpoint, mark_reviewed and note change the review's state.
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_review,
	},
	{
		.name = DD_STR("projects"),
		.title = DD_STR("List the projects the folder holds"),
		.description = DD_STR(
			"The projects found from the folder's manifests (dd, just, make, CMake, Cargo, .NET, Node, Python), "
			"each with its folder and detected run, build and test commands. project_console opens a blank "
			"console in the selected folder (launch tier)."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_projects,
	},
	{
		.name = DD_STR("explore_info"),
		.title = DD_STR("Inspect workspace analysis and configure Explore"),
		.description = DD_STR(
			"Returns codebase category breakdown, Explore model stats (files, symbols, commits, import edges, "
			"Code Health three ways, Lakos NCCD, Tarjan cycles, DSM, hotspots, change blast radius) and optionally "
			"switches Explore open/closed, lens, color mode, dependency scope, or sidebar category filter."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"open\":{\"type\":\"boolean\","
			"\"description\":\"Open or close the agent analysis view\"},"
			"\"lens\":{\"type\":\"string\",\"enum\":[\"map\",\"changes\",\"dependencies\",\"hotspots\",\"trends\"],"
			"\"description\":\"Switch Explore lens\"},"
			"\"color\":{\"type\":\"string\",\"enum\":[\"language\",\"heat\",\"health\",\"git\",\"findings\"],"
			"\"description\":\"Switch Map color mode\"},"
			"\"dep_scope\":{\"type\":\"string\",\"enum\":[\"includes\",\"file\",\"repos\",\"targets\",\"dsm\"],"
			"\"description\":\"Switch Dependencies graph or DSM matrix scope\"},"
			"\"changes_as_map\":{\"type\":\"boolean\","
			"\"description\":\"In Changes lens, show Change-Lit Map instead of Causal Impact Graph\"},"
			"\"filter_category\":{\"type\":\"string\",\"enum\":[\"clear\",\"cpp_source\",\"cpp_header\",\"rust\","
			"\"csharp\",\"typescript\",\"build\",\"docs\",\"scripts\",\"data\",\"other\"],"
			"\"description\":\"Filter sidebar file list by code category or clear\"}},"
			"\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_explore_info,
	},
	{
		.name = DD_STR("change_briefing"),
		.title = DD_STR("Inspect AI/working-tree change impact, blast radius, complexity, cycles and Code Health"),
		.description = DD_STR(
			"Returns a structured architectural and quality briefing for the changes since the checkpoint, or "
			"the uncommitted changes before one is set: "
			"risk-ordered changed files, 1-hop blast-radius dependents, Cognitive Complexity, max nesting, Code "
			"Health [1..10], Tarjan dependency cycles, Lakos NCCD, duplicate code blocks, git temporal co-change "
			"warnings, missing test counterparts, and workspace lowest-health hotspots. Designed for both human "
			"reviewers and closed-loop coding-agent self-checks."),
		.input_schema = DD_STR("{\"type\":\"object\",\"properties\":{\"max_files\":{\"type\":\"integer\",\"minimum\":1,"
                               "\"maximum\":200,\"description\":\"Maximum changed files to list (default 40)\"},"
                               "\"mark_reviewed\":{\"type\":\"string\","
                               "\"description\":\"Optional file path to toggle reviewed state before reporting\"}},"
                               "\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		// Not read-only: mark_reviewed toggles a file's reviewed mark.
		.flags = UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_change_briefing,
	},
	{
		.name = DD_STR("code_quality"),
		.title = DD_STR("Audit codebase or file quality, coupling, cycles, hotspots and complex functions"),
		.description = DD_STR(
			"Performs a comprehensive architectural and code-quality audit on any clean or dirty workspace (or one "
			"file when `path` is supplied): Code Health [1..10], Lakos NCCD, exact Tarjan SCC dependency cycles "
			"(with member file lists), lowest-health files, Complexity x Churn hotspots, top complex functions "
			"with line spans, coupling (Ca/Ce/Instability), duplicate blocks, and git temporal co-change pairs."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\","
			"\"description\":\"Optional relative or absolute file path for a deep single-file audit (coupling, "
			"dependents, imports, exact duplicate_locations, complex functions)\"},"
			"\"path_prefix\":{\"type\":\"string\","
			"\"description\":\"Optional workspace-relative folder prefix (e.g. 'src30' or 'src/platform') to scope the audit\"},"
			"\"exclude_tests\":{\"type\":\"boolean\","
			"\"description\":\"Exclude test/spec files from worst_files, hotspots and complex_functions (default true)\"},"
			"\"exclude_generated\":{\"type\":\"boolean\","
			"\"description\":\"Exclude generated/vendored/third-party files (default true)\"},"
			"\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":50,"
			"\"description\":\"Maximum rows per list (default 15)\"}},"
			"\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = rt_mcp_tool_code_quality,
	},
};

static dd_status rt_mcp_make_window(void* ctx, dd_error* error)
{
	(void)ctx;
	(void)error;
	if (rt_ui_window() != NULL) return DD_OK;
	const dd_status status = rt_ui_open(true, NULL);
	if (status != DD_OK) return status;
	rt_ui_sync();
	return DD_OK;
}

static void rt_mcp_update(void* ctx)
{
	(void)ctx;
	if (rt_ui_window() != NULL) rt_ui_sync();
}

static const ui_agent_app rt_mcp_app = {
	.name = DD_STR("rethinkify"),
	.version = DD_STR(RETHINKIFY_VERSION),
	.instructions = DD_STR(
		"Rethinkify is a fast native code navigator and reviewer for changes an AI agent made, across "
		"C/C++, Rust, C#, TypeScript/JS and Python workspaces. Use open, document_read, document_edit, "
		"search_files, symbols, references, explore_info, code_quality, change_briefing, review, projects, "
		"git_status and run_command to read the review queue and its findings, the codebase "
		"map, blast radius, Cognitive Complexity, cycles, Code Health and trends."),
	.topics = rt_mcp_topics,
	.topic_count = sizeof rt_mcp_topics / sizeof rt_mcp_topics[0],
	.tools = rt_mcp_tool_table,
	.tool_count = sizeof rt_mcp_tool_table / sizeof rt_mcp_tool_table[0],
	.make_window = rt_mcp_make_window,
	.update = rt_mcp_update,
	.busy = rt_mcp_busy,
	.status = rt_mcp_status,
	.view = rt_mcp_view,
};

const ui_agent_app* rt_mcp_table(void)
{
	return &rt_mcp_app;
}

const ui_agent_tool* rt_mcp_tools(size_t* count)
{
	*count = sizeof rt_mcp_tool_table / sizeof rt_mcp_tool_table[0];
	return rt_mcp_tool_table;
}

void rt_mcp_busy(void* ctx, ui_agent_list* out)
{
	(void)ctx;
	(void)rt_mcp_busy_reasons(out);
}

bool rt_mcp_snapshot_modal(const ui_snapshot* snapshot)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
	for (size_t i = 0; i < nodes.len; ++i)
		if ((nodes.p[i].state & UI_STATE_MODAL) != 0) return true;
	return false;
}
