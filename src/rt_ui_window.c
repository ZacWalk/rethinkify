// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the main window on libdesktop's views (rt_ui.h): builds the ui_app_def tables from rt_cmd and rt_menu, opens
// the main window with its four slots (TITLE top, STATUS bottom, SIDEBAR left and DOCS fill), routes common view events
// (commands, dynamic menus, disabled reasons, close, posts and timers), and coalesces syncs.

#include "rt_ui.h"

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_cmd.h"
#include "rt_cparse.h"
#include "rt_disk.h"
#include "rt_docview.h"
#include "rt_explore.h"
#include "rt_explore_view.h"
#include "rt_flow.h"
#include "rt_main.h"
#include "rt_menu.h"
#include "rt_palette.h"
#include "rt_sidebar.h"
#include "rt_updates.h"

#include "libdesktop/sys/atomic.h"

#include <string.h>

static ui_app_def app_def;
static ui_theme app_theme;
static bool app_def_ready;

static const ui_slot main_slots[] = {
	{.slot = RT_SLOT_TITLE, .dock = UI_TOP},
	{.slot = RT_SLOT_STATUS, .dock = UI_BOTTOM},
	{.slot = RT_SLOT_SIDEBAR,
     .dock = UI_LEFT,
     .split = {.initial = RT_SIDEBAR_WIDTH, .min = RT_SIDEBAR_MIN, .max = RT_SIDEBAR_MAX}},
	{.slot = RT_SLOT_COMMITS, .dock = UI_LEFT, .hidden = 1, .split = {.initial = 340, .min = 160, .max = 720}},
	{.slot = RT_SLOT_FILES, .dock = UI_LEFT, .hidden = 1, .split = {.initial = 236, .min = 120, .max = 600}},
	{.slot = RT_SLOT_PATCH, .dock = UI_FILL, .hidden = 1},
	{.slot = RT_SLOT_DOCS, .dock = UI_FILL},
};

static void init_theme(void)
{
	const rt_scheme* s = rt_palette_current();
	memset(&app_theme, 0, sizeof app_theme);
	app_theme.dark = 1;
	app_theme.ground = s->canvas;
	app_theme.panel = s->panel;
	app_theme.chrome = s->frame;
	app_theme.raised = s->frame;
	app_theme.text = s->text;
	app_theme.text_muted = s->text_dim;
	app_theme.accent = s->accent;
	app_theme.border = s->hairline;
	app_theme.divider = s->hairline;
	app_theme.hover = s->hover;
	app_theme.selection = s->selected_focus;
	app_theme.selection_inactive = rt_colour_lerp(s->panel, s->accent, 0.20f);
	app_theme.current_line = s->current_line;
	app_theme.edit = s->field;
	app_theme.popup = s->menu;
	app_theme.popup_border = s->hairline;
	app_theme.scroll_thumb = s->thumb;
	app_theme.link = s->accent;
	app_theme.added = UINT32_C(0x2E92CF5A);
	app_theme.removed = UINT32_C(0x2E807EFF);
	app_theme.changed = rt_changed_line_colour();
	app_theme.success = rt_rgb(90, 207, 146);
	app_theme.error = rt_finding_colour(2);
	app_theme.warning = rt_finding_colour(1);
	app_theme.info = rt_finding_colour(0);
	app_theme.gutter = s->canvas;
	app_theme.gutter_text = s->text_dim;
	app_theme.badge = s->selected;
	app_theme.badge_text = s->text;
	app_theme.code[TXT_STYLE_CODE_CONTROL] = 0xFFFFA9D9;
	app_theme.code[TXT_STYLE_CODE_KEYWORD] = 0xFFFFB57F;
	app_theme.code[TXT_STYLE_CODE_TYPE] = 0xFFD4D578;
	app_theme.code[TXT_STYLE_CODE_FUNCTION] = 0xFF9DDCEF;
	app_theme.code[TXT_STYLE_CODE_CONSTANT] = 0xFFFFC59F;
	app_theme.code[TXT_STYLE_CODE_COMMENT] = 0xFFA2B58D;
	app_theme.code[TXT_STYLE_CODE_STRING] = 0xFF93BAEE;
	app_theme.code[TXT_STYLE_CODE_NUMBER] = 0xFFABD4AF;
	app_theme.code[TXT_STYLE_CODE_ESCAPE] = 0xFF77C6FF;
}

const ui_app_def* rt_ui_app(void)
{
	if (!app_def_ready)
	{
		size_t cmd_count = 0;
		uint32_t menu_count = 0;
		init_theme();
		memset(&app_def, 0, sizeof app_def);
		app_def.name = dd_string_cstr("Rethinkify");
		app_def.commands = rt_cmd_table(&cmd_count);
		app_def.command_count = (uint32_t)cmd_count;
		app_def.command_states = rt_cmd_states();
		app_def.menus = rt_menu_table(&menu_count);
		app_def.menu_count = menu_count;
		app_def.theme = &app_theme;
		app_def_ready = true;
	}
	return &app_def;
}

ui_view* rt_ui_title_view(void)
{
	return &rt_state()->chrome.title.view;
}

ui_view* rt_ui_status_view(void)
{
	return &rt_state()->chrome.status.view;
}

ui_view* rt_ui_sidebar_view(void)
{
	return &rt_state()->sidebar.view.view;
}

ui_view* rt_ui_docs_view(void)
{
	return rt_explore_shown() ? rt_explore_view_view() : rt_docview_view();
}

ui_window* rt_ui_window(void)
{
	return pf_window_ui(RT_WINDOW_MAIN);
}

dd_status rt_ui_open(const bool offscreen, const pf_placement* placement)
{
	rt_chrome_init();
	rt_sidebar_init();
	rt_docview_init();
	rt_explore_view_init();

	const bool drawn_caption = (pf_capabilities() & PF_CAP_DRAWN_CAPTION) != 0;
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("Rethinkify");
	desc.kind = (uint32_t)PF_WINDOW_APP;
	desc.size = (ld_size){1280, 800};
	desc.flags = PF_WINDOW_ACCEPTS_DROPS;
	if (drawn_caption) desc.flags |= PF_WINDOW_DRAWN_CAPTION;
	if (offscreen) desc.flags |= PF_WINDOW_OFFSCREEN;
	if (placement != NULL && placement->valid)
	{
		desc.placement = *placement;
		if (placement->maximised) desc.flags |= PF_WINDOW_MAXIMISED;
	}

	dd_status status = pf_window_open(RT_WINDOW_MAIN, &desc);
	if (status != DD_OK) return status;

	ui_window* w = pf_window_ui(RT_WINDOW_MAIN);
	ui_window_set_slots(w, (ui_slot_list){main_slots, sizeof main_slots / sizeof main_slots[0]});
	status = ui_window_set_view(w, RT_SLOT_TITLE, rt_ui_title_view(), rt_chrome_title_fn, NULL);
	if (status == DD_OK) status = rt_ui_timer(RT_ACT_SHELL_TIMER_JOBS, 500);
	if (status == DD_OK) status = ui_window_set_view(w, RT_SLOT_STATUS, rt_ui_status_view(), rt_chrome_status_fn, NULL);
	if (status == DD_OK) status = ui_window_set_view(w, RT_SLOT_SIDEBAR, rt_ui_sidebar_view(), rt_sidebar_fn, NULL);
	if (status == DD_OK) status = rt_history_init(w);
	if (status == DD_OK)
	{
		const bool explore = rt_explore_shown();
		status = ui_window_set_view(w, RT_SLOT_DOCS, rt_ui_docs_view(), explore ? rt_explore_view_fn : rt_docview_fn,
		                            NULL);
	}
	if (status != DD_OK)
	{
		(void)pf_window_close(RT_WINDOW_MAIN);
		return status;
	}

	if (!drawn_caption)
	{
		ui_view* title = rt_ui_title_view();
		ui_show(title, RT_TITLE_MINIMISE, false);
		ui_show(title, RT_TITLE_MAXIMISE, false);
		ui_show(title, RT_TITLE_CLOSE, false);
	}

	rt_shell_state* shell = &rt_state()->shell;
	shell->sync_posted = false;
	shell->closing = false;
	sys_atomic_store_uptr(&shell->docs_generation, (uintptr_t)rt_ui_title_view()->generation);

	rt_state()->chrome.review_split_shown = rt_state()->sidebar.tab == RT_TAB_REVIEW && !rt_state()->flow.mode.search;
	rt_ui_set_sidebar_ratio(rt_chrome_split_ratio(rt_state()->chrome.review_split_shown));
	return DD_OK;
}

void rt_ui_sync(void)
{
	ui_window* w = rt_ui_window();
	if (w == NULL) return;
	rt_app* app = rt_state();
	app->shell.sync_posted = false;

	const bool review_shown = app->sidebar.tab == RT_TAB_REVIEW && !app->flow.mode.search;
	if (app->chrome.review_split_shown != review_shown)
	{
		const double current = rt_ui_sidebar_ratio();
		if (current > 0.0) rt_chrome_set_split_ratio(app->chrome.review_split_shown, current);
		app->chrome.review_split_shown = review_shown;
		rt_ui_set_sidebar_ratio(rt_chrome_split_ratio(review_shown));
	}

	const uint32_t bits = app->flow.invalid;
	app->flow.invalid = 0;
	rt_history_sync(w);

	const bool explore = rt_explore_shown();
	ui_view* docs = rt_ui_docs_view();
	if (ui_window_view(w, RT_SLOT_DOCS) != docs)
	{
		(void)ui_window_set_view(w, RT_SLOT_DOCS, docs, explore ? rt_explore_view_fn : rt_docview_fn, NULL);
		if (explore)
		{
			app->flow.focus = RT_FOCUS_EXPLORE;
			app->flow.last_focus = RT_FOCUS_EXPLORE;
			(void)ui_focus(docs, RT_EXPLORE_CANVAS);
		}
		else if (app->flow.focus == RT_FOCUS_EXPLORE)
		{
			app->flow.focus = RT_FOCUS_TEXT;
			app->flow.last_focus = RT_FOCUS_TEXT;
		}
	}

	if (!explore && (bits & (RT_INVALID_DOCUMENT | RT_INVALID_EXPLORE)) != 0) rt_changes_sync_document();
	if ((bits & RT_INVALID_TITLE) != 0) rt_chrome_sync_title();
	if ((bits & (RT_INVALID_STATUS | RT_INVALID_DOCUMENT)) != 0) rt_chrome_sync_status();
	if ((bits & (RT_INVALID_LISTS | RT_INVALID_REVIEW)) != 0) rt_sidebar_sync(bits);
	if (explore)
	{
		rt_explore_view_sync(bits);
	}
	else
	{
		if ((bits & (RT_INVALID_DOCUMENT | RT_INVALID_EXPLORE)) != 0) rt_docview_sync(bits);
		if ((bits & (RT_INVALID_DOCUMENT | RT_INVALID_EXPLORE | RT_INVALID_STATUS)) != 0) rt_docview_sync_scope();
	}
	// The documents view asks for the symbols when it binds an edit; an edit made while Explore shows is asked for here.
	if ((bits & RT_INVALID_DOCUMENT) != 0) (void)rt_cparse_refresh();
	if (rt_cmd_refresh()) ui_commands_changed(w);
	rt_updates_show();
}

void rt_ui_request_sync(void)
{
	rt_shell_state* shell = &rt_state()->shell;
	if (shell->sync_posted) return;
	ui_view* title = rt_ui_title_view();
	if (!ui_view_shown(title)) return;
	if (pf_post(title, RT_POST_SYNC, title->generation, (dd_view_u8){0}) == DD_OK)
	{
		shell->sync_posted = true;
	}
}

dd_status rt_ui_post(const uint64_t token, const int64_t value)
{
	const uintptr_t gen = sys_atomic_load_uptr(&rt_state()->shell.docs_generation);
	if (gen == 0) return DD_NOT_FOUND;
	ui_view* title = rt_ui_title_view();
	const dd_view_u8 payload = {(const uint8_t*)&value, sizeof value};
	return pf_post(title, token, (uint64_t)gen, payload);
}

dd_status rt_ui_timer(const uint32_t timer, const uint32_t interval_ms)
{
	return ui_view_timer(rt_ui_title_view(), timer, interval_ms);
}

void rt_ui_timer_arm(bool* armed, const uint32_t timer, const uint32_t tick_ms)
{
	if (!*armed && rt_ui_timer(timer, tick_ms) == DD_OK) *armed = true;
}

void rt_ui_timer_disarm(bool* armed, const uint32_t timer)
{
	if (!*armed) return;
	(void)rt_ui_timer(timer, 0);
	*armed = false;
}

static uint32_t handle_posted(const ui_posted* posted)
{
	switch ((rt_post)posted->token)
	{
	case RT_POST_SYNC: rt_ui_sync(); return UI_DONE;
	case RT_POST_JOB_DONE:
	{
		int64_t kind = 0;
		if (posted->payload.len >= sizeof kind && posted->payload.p != NULL)
		{
			memcpy(&kind, posted->payload.p, sizeof kind);
			rt_on_job_done((rt_job_kind)kind);
		}
		return UI_DONE;
	}
	case RT_POST_OPEN_FILE:
	case RT_POST_OPEN_FOLDER:
	case RT_POST_SAVE_AS:
	{
		const pf_paths_block* block = pf_paths_check(posted->payload);
		rt_flow_dialog_done((rt_post)posted->token, block);
		return UI_DONE;
	}
	}
	return UI_DEFAULT;
}

uint32_t rt_ui_common(ui_view* view, const ui_event* e, ui_reply* reply)
{
	switch (e->type)
	{
	case UI_EV_COMMAND:
		if (rt_cmd_run_id(e->id)) return UI_DONE;
		if (rt_menu_command(e->id, e->item)) return UI_DONE;
		return UI_DEFAULT;
	case UI_Q_MENU:
		if (rt_menu_answer(e, reply)) return UI_ANSWERED;
		return UI_DEFAULT;
	case UI_Q_WHY:
	{
		uint32_t index = 0;
		dd_string reason = {0};
		if (rt_cmd_index_of(e->id, &index) && rt_cmd_disabled_reason(index, &reason) && reason.len != 0)
		{
			(void)ui_reply_text(reply, reason);
			return UI_ANSWERED;
		}
		return UI_DEFAULT;
	}
	case UI_Q_CLOSE:
		if (view != rt_ui_title_view()) return UI_DEFAULT;
		if (rt_state()->shell.closing)
		{
			ui_reply_bool(reply, true);
			return UI_ANSWERED;
		}
		if (rt_flow_request_save(RT_AFTER_CLOSE))
		{
			ui_reply_bool(reply, false);
			return UI_ANSWERED;
		}
		rt_main_prepare_close();
		ui_reply_bool(reply, true);
		return UI_ANSWERED;
	case UI_EV_POSTED: return handle_posted(&e->in.posted);
	case UI_EV_TIMER: rt_on_timer(e->id); return UI_DONE;
	case UI_EV_CLOSED:
		if (view == rt_ui_title_view())
		{
			rt_shell_state* shell = &rt_state()->shell;
			sys_atomic_store_uptr(&shell->docs_generation, 0);
			shell->sync_posted = false;
		}
		return UI_DEFAULT;
	default: return UI_DEFAULT;
	}
}

double rt_ui_sidebar_ratio(void)
{
	ui_window* w = rt_ui_window();
	if (w == NULL) return 0.0;
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(RT_WINDOW_MAIN, &info) != DD_OK || info.size.width <= 0 || info.scale <= 0.0) return 0.0;
	const double width_dips = (double)info.size.width / info.scale;
	if (width_dips <= 0.0) return 0.0;
	return (double)ui_window_slot_size(w, RT_SLOT_SIDEBAR) / width_dips;
}

void rt_ui_set_sidebar_ratio(const double ratio)
{
	ui_window* w = rt_ui_window();
	if (w == NULL || ratio <= 0.0) return;
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(RT_WINDOW_MAIN, &info) != DD_OK || info.size.width <= 0 || info.scale <= 0.0) return;
	const double width_dips = (double)info.size.width / info.scale;
	if (width_dips <= 0.0) return;
	ui_window_set_slot_size(w, RT_SLOT_SIDEBAR, (float)(ratio * width_dips));
}

void rt_ui_set_modal(const bool open)
{
	rt_state()->shell.modal = open;
}

bool rt_ui_modal(void)
{
	return rt_state()->shell.modal;
}
