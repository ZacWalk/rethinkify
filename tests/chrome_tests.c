// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_chrome.h"

#include "rt_app.h"
#include "rt_test_support.h"
#include "rt_ui.h"

#include <math.h>
#include <string.h>

static void should_keep_the_split_ratio_between_five_and_ninety_five_hundredths(rt_test_run* run)
{
	const double panel = rt_state()->settings.panel_ratio;
	rt_chrome_set_split_ratio(false, 2.0);
	rt_test_expect_true(run, rt_chrome_split_ratio(false) == 0.95, dd_string_cstr("a ratio above the range is 0.95"));
	rt_chrome_set_split_ratio(false, -1.0);
	rt_test_expect_true(run, rt_chrome_split_ratio(false) == 0.05, dd_string_cstr("a ratio below the range is 0.05"));
	rt_chrome_set_split_ratio(false, panel);
}

static void should_keep_the_split_ratio_between_five_and_ninety_five_hundredths_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_split_ratio_between_five_and_ninety_five_hundredths);
}

static bool bottom_right_is_client(const ui_view* view, const ui_control* button)
{
	const ld_rectf b = button->bounds;
	const float x = view->bounds.x + b.x + b.width;
	const float y = view->bounds.y + b.y + b.height;
	const ld_point at = {(int32_t)(x * view->scale + 0.5f) - 1, (int32_t)(y * view->scale + 0.5f) - 1};
	return b.width > 0.0f && b.height > 0.0f && pf_window_hit(RT_WINDOW_MAIN, at) == PF_HIT_CLIENT;
}

static void should_keep_status_buttons_clear_of_the_resize_band(rt_test_run* run)
{
	const pf_config config = {.alloc = rt_alloc(), .ui = rt_ui_app(), .render = PF_RENDER_SOFTWARE};
	const pf_app app = {0};
	if (!rt_test_expect_true(run, pf_begin(&config, &app) == DD_OK, dd_string_cstr("the platform begins"))) return;
	const bool drawn = (pf_capabilities() & PF_CAP_DRAWN_CAPTION) != 0;
	const pf_window_desc desc = {.size = {800, 600},
	                             .kind = PF_WINDOW_APP,
	                             .flags = PF_WINDOW_OFFSCREEN | (drawn ? PF_WINDOW_DRAWN_CAPTION : 0u)};
	if (rt_test_expect_true(run, pf_window_open(RT_WINDOW_MAIN, &desc) == DD_OK,
	                        dd_string_cstr("the offscreen window opens")))
	{
		static const ui_slot slots[] = {{.slot = RT_SLOT_STATUS, .dock = UI_BOTTOM}};
		ui_window* w = pf_window_ui(RT_WINDOW_MAIN);
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		rt_chrome_init();
		rt_status_view* status = &rt_state()->chrome.status;
		rt_doc* doc = NULL;
		if (rt_test_expect_true(run, rt_doc_new(dd_string_cstr("status.c"), &doc) == DD_OK,
		                        dd_string_cstr("a document enables the mode buttons")))
			rt_doc_free(rt_docs_add(&rt_state()->docs, doc));
		if (rt_test_expect_true(run,
		                        ui_window_set_view(w, RT_SLOT_STATUS, &status->view, rt_chrome_status_fn, NULL) ==
		                            DD_OK,
		                        dd_string_cstr("the real status bar is docked at the bottom")))
		{
			(void)pf_pump(0);
			const float height = status->view.bounds.height;
			const ld_rectf edit = status->edit.control.bounds;
			const ld_rectf message = status->message.control.bounds;
			rt_test_expect_true(run, edit.y == 6.0f && height - edit.y - edit.height == 6.0f,
			                    dd_string_cstr("Edit has six DIPs of padding above and below"));
			rt_test_expect_true(run, message.height > 0.0f && fabsf(2.0f * message.y + message.height - height) < 0.01f,
			                    dd_string_cstr("the status text is vertically centred"));
			rt_test_expect_true(run, bottom_right_is_client(&status->view, &status->edit.control),
			                    dd_string_cstr("the Edit button's outside corner takes clicks"));
			pf_window_info info = {0};
			if (rt_test_expect_true(run, pf_window_get(RT_WINDOW_MAIN, &info) == DD_OK,
			                        dd_string_cstr("the restored window has bounds")) &&
			    drawn)
			{
				const ld_point at = {info.size.width / 2, info.size.height - 2};
				rt_test_expect_true(run, pf_window_hit(RT_WINDOW_MAIN, at) == PF_HIT_RESIZE_BOTTOM,
				                    dd_string_cstr("the bottom resize band still resizes the window"));
			}
		}
		(void)pf_window_close(RT_WINDOW_MAIN);
		if (doc != NULL) rt_doc_free(rt_docs_remove(&rt_state()->docs, doc));
	}
	(void)pf_end();
}

static void should_keep_status_buttons_clear_of_the_resize_band_case(dd_test* t)
{
	rt_test_case(t, should_keep_status_buttons_clear_of_the_resize_band);
}

static void resize_bars(rt_test_run* run, ui_window* w, int32_t width)
{
	ui_frame frame = {0};
	ui_window_resize(w, (ld_size){width, 600}, 1.0f);
	(void)ui_window_frame(w, rt_test_arena(run), &frame);
}

// Whether the bar on both sides of the title's controls drags the window.
static bool drags_from_both_sides(ui_window* w, const rt_title_view* title)
{
	const ld_rectf icon = title->icon.control.bounds;
	const ld_rectf menu = title->compact_view.control.bounds.width > 0 ? title->compact_view.control.bounds
	                      : title->mode.control.bounds.width > 0       ? title->mode.control.bounds
	                                                                   : title->menu.control.bounds;
	const ld_point left = {(int32_t)(icon.x + icon.width) + 24, 24};
	const ld_point right = {(int32_t)menu.x - 24, 24};
	return ui_window_hit(w, left) == UI_HIT_CAPTION && ui_window_hit(w, right) == UI_HIT_CAPTION;
}

static void should_fit_the_bars_without_losing_the_active_input(rt_test_run* run)
{
	dd_test* t = rt_test_of(run);
	const pf_config config = {.alloc = rt_alloc(), .ui = rt_ui_app(), .render = PF_RENDER_SOFTWARE};
	const pf_app app = {0};
	if (!rt_test_expect_true(run, pf_begin(&config, &app) == DD_OK, dd_string_cstr("platform begins"))) return;
	const pf_window_desc desc = {.size = {1280, 600}, .kind = PF_WINDOW_APP, .flags = PF_WINDOW_OFFSCREEN};
	if (rt_test_expect_true(run, pf_window_open(RT_WINDOW_MAIN, &desc) == DD_OK, dd_string_cstr("window opens")))
	{
		static const ui_slot slots[] = {{.slot = RT_SLOT_TITLE, .dock = UI_TOP},
		                                {.slot = RT_SLOT_STATUS, .dock = UI_BOTTOM}};
		ui_window* w = pf_window_ui(RT_WINDOW_MAIN);
		ui_window_set_slots(w, (ui_slot_list){slots, 2});
		rt_chrome_init();
		rt_app* state = rt_state();
		rt_title_view* title = &state->chrome.title;
		rt_status_view* status = &state->chrome.status;
		const rt_view_content content = state->flow.mode.content;
		const bool navigate = state->settings.navigate;
		state->settings.navigate = true;
		const dd_string update = state->updates.available;
		const uint32_t invalid = state->flow.invalid;
		const dd_string message = rt_chrome_message();
		char saved_message[RT_CHROME_TEXT];
		if (message.len != 0) memcpy(saved_message, message.p, message.len);
		rt_chrome_set_message(dd_string_cstr("Loading the selected document"));
		state->updates.available = dd_string_cstr("2.0");
		state->flow.mode.content = RT_VIEW_EDIT_TEXT;
		rt_doc* doc = NULL;
		if (rt_test_expect_true(run, rt_doc_new(dd_string_cstr("bars.c"), &doc) == DD_OK,
		                        dd_string_cstr("document opens")))
		{
			txt_buffer_set_modified(rt_doc_buffer(doc), true);
			rt_doc_free(rt_docs_add(&state->docs, doc));
		}
		DD_EXPECT(t, ui_window_set_view(w, RT_SLOT_TITLE, &title->view, rt_chrome_title_fn, NULL) == DD_OK);
		DD_EXPECT(t, ui_window_set_view(w, RT_SLOT_STATUS, &status->view, rt_chrome_status_fn, NULL) == DD_OK);
		state->address.open = true;
		rt_chrome_sync_title();
		DD_EXPECT(t, ui_set_text(&title->view, RT_TITLE_ADDRESS, dd_string_cstr("needle")) == DD_OK);
		resize_bars(run, w, 1280);
		DD_EXPECT(t, ui_focus(&title->view, RT_TITLE_ADDRESS));
		DD_EXPECT(t, title->up.control.bounds.width > 0 && title->mode.control.bounds.width > 0);
		DD_EXPECT(t, title->address.control.bounds.width == 420 && drags_from_both_sides(w, title));
		DD_EXPECT(t, status->folder.control.bounds.width > 0 && status->folder.control.bounds.x == 12);
		resize_bars(run, w, 760);
		DD_EXPECT(t, drags_from_both_sides(w, title));
		resize_bars(run, w, 480);
		DD_EXPECT(t, title->view.focus == RT_TITLE_ADDRESS && title->address.control.bounds.width > 0);
		DD_EXPECT(t, drags_from_both_sides(w, title) && title->back.control.bounds.width > 0);
		DD_EXPECT(t, title->forward.control.bounds.width == 0 && title->new_version.control.bounds.width == 0);
		DD_EXPECT(t, title->compact_view.control.bounds.width > 0 && title->menu.control.bounds.width > 0);
		DD_EXPECT(t, title->close.control.bounds.x + title->close.control.bounds.width <= 480);
		DD_EXPECT(t, status->cursor.control.bounds.width == 0);
		DD_EXPECT(t, status->message.control.bounds.width >= 200 && status->compact_mode.control.bounds.width > 0);
		resize_bars(run, w, 380);
		DD_EXPECT(t, title->address.control.bounds.width >= 80 && title->view.focus == RT_TITLE_ADDRESS);
		DD_EXPECT(t, drags_from_both_sides(w, title));
		resize_bars(run, w, 1280);
		DD_EXPECT(t, title->view.focus == RT_TITLE_ADDRESS && title->forward.control.bounds.width > 0);
		rt_test_expect_equal_string(run, dd_string_cstr("needle"), dd_string_cstr(title->address_text),
		                            dd_string_cstr("resizing keeps the typed text"));
		DD_EXPECT(t, status->changes.control.bounds.width > 0 && status->cursor.control.bounds.width > 0);
		const ld_point middle = {640, 24};
		DD_EXPECT(t, ui_window_hit(w, middle) == UI_HIT_CLIENT);
		state->address.open = false;
		rt_chrome_sync_title();
		resize_bars(run, w, 1280);
		DD_EXPECT(t, ui_window_hit(w, middle) == UI_HIT_CLIENT && drags_from_both_sides(w, title));
		rt_test_expect_equal_string(run, dd_string_cstr("bars.c"), dd_string_cstr(title->address_text),
		                            dd_string_cstr("the closed box shows the document"));
		DD_EXPECT(t, ui_window_hit(w, (ld_point){640, 2}) == UI_HIT_CAPTION);
		state->timeline.shown = true;
		rt_chrome_sync_title();
		resize_bars(run, w, 1280);
		DD_EXPECT(t, ui_window_hit(w, middle) == UI_HIT_CLIENT && drags_from_both_sides(w, title));
		rt_test_expect_equal_string(run, dd_string_cstr(""), dd_string_cstr(title->address_text),
		                            dd_string_cstr("History's closed box shows what it is for"));
		resize_bars(run, w, 340);
		DD_EXPECT(t, title->back.control.bounds.width == 0 && title->forward.control.bounds.width == 0);
		DD_EXPECT(t, title->compact_view.checked && title->compact_view.control.bounds.width > 0);
		state->timeline.shown = false;
		state->flow.mode.content = content;
		state->settings.navigate = navigate;
		state->updates.available = update;
		(void)pf_window_close(RT_WINDOW_MAIN);
		rt_chrome_set_message(dd_string_make((const uint8_t*)saved_message, message.len));
		state->flow.invalid = invalid;
		if (doc != NULL) rt_doc_free(rt_docs_remove(&state->docs, doc));
	}
	(void)pf_end();
}

static void should_fit_the_bars_without_losing_the_active_input_case(dd_test* t)
{
	rt_test_case(t, should_fit_the_bars_without_losing_the_active_input);
}

static const dd_test_case cases[] = {
	{"should_keep_the_split_ratio_between_five_and_ninety_five_hundredths",
     should_keep_the_split_ratio_between_five_and_ninety_five_hundredths_case},
	{"should_keep_status_buttons_clear_of_the_resize_band", should_keep_status_buttons_clear_of_the_resize_band_case},
	{"should_fit_the_bars_without_losing_the_active_input", should_fit_the_bars_without_losing_the_active_input_case},
};

const dd_test_suite rt_chrome_suite = {"chrome", cases, sizeof cases / sizeof cases[0]};
