// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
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

static bool bottom_corner_is_client(const ui_view* view, const ui_control* button, const bool right)
{
	const ld_rectf b = button->bounds;
	const float x = view->bounds.x + b.x + (right ? b.width : 0.0f);
	const float y = view->bounds.y + b.y + b.height;
	const ld_point at = {(int32_t)(x * view->scale + 0.5f) - (right ? 1 : 0),
	                     (int32_t)(y * view->scale + 0.5f) - 1};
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
		if (rt_test_expect_true(run, ui_window_set_view(w, RT_SLOT_STATUS, &status->view, rt_chrome_status_fn, NULL) ==
		                                DD_OK,
		                        dd_string_cstr("the real status bar is docked at the bottom")))
		{
			(void)pf_pump(0);
			const float height = status->view.bounds.height;
			const ld_rectf repository = status->repository.control.bounds;
			const ld_rectf edit = status->edit.control.bounds;
			const ld_rectf message = status->message.control.bounds;
			rt_test_expect_true(run, repository.y == 6.0f && height - repository.y - repository.height == 6.0f &&
			                             edit.y == 6.0f && height - edit.y - edit.height == 6.0f,
			                    dd_string_cstr("the buttons have six DIPs of padding above and below"));
			rt_test_expect_true(run, message.height > 0.0f && fabsf(2.0f * message.y + message.height - height) < 0.01f,
			                    dd_string_cstr("the status text is vertically centred"));
			rt_test_expect_true(run, bottom_corner_is_client(&status->view, &status->repository.control, false),
			                    dd_string_cstr("the repository button's outside corner takes clicks"));
			rt_test_expect_true(run, bottom_corner_is_client(&status->view, &status->edit.control, true),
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
	}
	(void)pf_end();
}

static void should_keep_status_buttons_clear_of_the_resize_band_case(dd_test* t)
{
	rt_test_case(t, should_keep_status_buttons_clear_of_the_resize_band);
}

static const dd_test_case cases[] = {
	{"should_keep_the_split_ratio_between_five_and_ninety_five_hundredths",
	 should_keep_the_split_ratio_between_five_and_ninety_five_hundredths_case},
	{"should_keep_status_buttons_clear_of_the_resize_band", should_keep_status_buttons_clear_of_the_resize_band_case},
};

const dd_test_suite rt_chrome_suite = {"chrome", cases, sizeof cases / sizeof cases[0]};
