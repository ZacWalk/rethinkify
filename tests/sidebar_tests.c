// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_sidebar.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_test_support.h"

#include "libdesktop/draw/text.h"

#include <string.h>

static void should_start_on_files_with_no_filter(rt_test_run* run)
{
	rt_sidebar_reset();
	const rt_sidebar_state* s = &rt_state()->sidebar;
	rt_test_expect_true(run, s->tab == RT_TAB_FILES, dd_string_cstr("the Files tab is first"));
	rt_test_expect_true(run, s->filter_category == RT_CODE_COUNT, dd_string_cstr("no category filter at the start"));
	rt_test_expect_equal_i64(run, 0, s->filter_day, dd_string_cstr("no day filter at the start"));
}

static void should_select_the_tab_it_is_given(rt_test_run* run)
{
	rt_sidebar_reset();
	rt_sidebar_select(RT_TAB_SEARCH);
	rt_test_expect_true(run, rt_state()->sidebar.tab == RT_TAB_SEARCH, dd_string_cstr("the Search tab is shown"));
	rt_sidebar_reset();
}

static void should_clear_filters_on_button_press(rt_test_run* run)
{
	rt_sidebar_reset();
	rt_sidebar_state* s = &rt_state()->sidebar;
	s->filter_category = RT_CODE_CPP_SOURCE;
	s->filter_day = 150000;
	ui_event ev;
	memset(&ev, 0, sizeof ev);
	ev.type = UI_EV_PRESS;
	ev.id = RT_SIDE_FILTER_CLEAR;
	rt_test_expect_equal_i64(run, UI_DONE, (int64_t)rt_sidebar_fn(NULL, &s->view.view, &ev, NULL),
	                         dd_string_cstr("clear filter button is handled"));
	rt_test_expect_true(run, s->filter_category == RT_CODE_COUNT, dd_string_cstr("category filter cleared"));
	rt_test_expect_equal_i64(run, 0, s->filter_day, dd_string_cstr("day filter cleared"));
	rt_sidebar_reset();
}

static void pointer(ui_window* window, ui_input_kind kind, float x, float y)
{
	const ui_input in = {.kind = (uint16_t)kind, .via = UI_VIA_POINTER, .clicks = 1, .at = {x, y}};
	(void)ui_window_input(window, &in);
}

static void drag_rail(ui_window* window, float x, float y, float dx, float dy)
{
	pointer(window, UI_IN_POINTER_MOVE, x, y);
	pointer(window, UI_IN_POINTER_DOWN, x, y);
	pointer(window, UI_IN_POINTER_MOVE, x + dx, y + dy);
	pointer(window, UI_IN_POINTER_UP, x + dx, y + dy);
}

static void check_rail(dd_test* t, rt_sidebar_view* v, ui_window* window, rt_sidebar_tab tab, uint32_t id,
                       ui_scroll_state* scroll, ui_list_state* tree, const rt_side_record* rows, uint32_t count)
{
	v->pages.shown = (uint32_t)tab;
	ui_update_view(&v->view);
	if (!DD_EXPECT_OK(t, rt_sidebar_bind(id, rows, 1, NULL))) return;
	pointer(window, UI_IN_POINTER_MOVE, 10.0f, 10.0f);
	const float bottom = v->view.bounds.y + v->view.bounds.height - 4.0f;
	float width = ui_window_slot_size(window, 1);
	drag_rail(window, v->view.bounds.x + width + 3.0f, bottom, 12.0f, 0.0f);
	DD_EXPECT_NEAR(t, width + 12.0f, ui_window_slot_size(window, 1), 0.01);
	DD_EXPECT_NEAR(t, 0.0, scroll->scroll.offset.y, 0.01);

	if (!DD_EXPECT_OK(t, rt_sidebar_bind(id, rows, count, NULL))) return;
	pointer(window, UI_IN_POINTER_MOVE, 10.0f, 10.0f);
	const ld_rectf bounds = scroll->control.bounds;
	if (!DD_EXPECT(t, bounds.height > 0.0f && scroll->scroll.content.height > (double)bounds.height)) return;
	const float split = v->view.bounds.y + bounds.y + bounds.height * 0.4f;
	width = ui_window_slot_size(window, 1);
	drag_rail(window, v->view.bounds.x + width + 3.0f, split - 2.0f, 12.0f, 0.0f);
	DD_EXPECT_NEAR(t, width + 12.0f, ui_window_slot_size(window, 1), 0.01);
	DD_EXPECT_NEAR(t, 0.0, scroll->scroll.offset.y, 0.01);

	width = ui_window_slot_size(window, 1);
	drag_rail(window, v->view.bounds.x + width + 3.0f, split + 3.0f, 12.0f, 25.0f);
	DD_EXPECT_NEAR(t, width, ui_window_slot_size(window, 1), 0.01);
	DD_EXPECT(t, scroll->scroll.offset.y > 0.0);
	DD_EXPECT_NEAR(t, 0.0, tree->items.scroll.offset.y, 0.01);

	const double offset = scroll->scroll.offset.y;
	const ui_input wheel = {.kind = UI_IN_WHEEL, .at = {32.0f, split}, .delta = {0.0f, 48.0f}};
	DD_EXPECT(t, ui_window_input(window, &wheel));
	DD_EXPECT(t, scroll->scroll.offset.y > offset);

	(void)ui_focus(&v->view, id);
	const ui_input end = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_END};
	DD_EXPECT(t, ui_window_input(window, &end));
	DD_EXPECT_EQ_U64(t, rows[count - 1].key, tree->items.focus);
	DD_EXPECT_NEAR(t, scroll->scroll.content.height - (double)bounds.height, scroll->scroll.offset.y, 1.0);
}

static void should_resize_above_and_scroll_below_the_same_sidebar_rail(rt_test_run* run)
{
	dd_test* t = rt_test_of(run);
	dd_arena* arena = rt_test_arena(run);
	const draw_text_host engine = {0};
	const draw_text_cache_config text = {.fonts = 4,
	                                     .entries = 16,
	                                     .arena_bytes = 4096,
	                                     .scratch_glyphs = 64,
	                                     .scratch_lines = 16};
	ui_host host = {0};
	const size_t text_bytes = draw_text_cache_size(&text);
	if (!DD_EXPECT_OK(t, draw_text_cache_init(dd_arena_bytes(arena, text_bytes), &engine, &text, &host.text))) return;
	static const ui_app_def tables = {0};
	const ui_window_config config = {.host = &host, .tables = &tables, .scratch = arena, .size = {640, 440}};
	const size_t bytes = ui_window_size(&config);
	ui_window* window = NULL;
	const dd_slice_u8 buffer = dd_slice_of(dd_arena_alloc(arena, bytes, 8), bytes);
	if (!DD_EXPECT_OK(t, ui_window_init(buffer, &config, &window))) return;
	static const ui_slot slots[] = {{.slot = 1, .dock = UI_LEFT, .split = {.initial = 180, .min = 120, .max = 380}},
	                                {.slot = 2, .dock = UI_FILL}};
	ui_window_set_slots(window, (ui_slot_list){slots, 2});
	rt_sidebar_state* s = &rt_state()->sidebar;
	s->view = (rt_sidebar_view){0};
	rt_sidebar_init();
	rt_sidebar_view* v = &s->view;
	if (DD_EXPECT_OK(t, ui_window_set_view(window, 1, &v->view, NULL, NULL)))
	{
		enum
		{
			ROWS = 80
		};
		rt_side_record* rows = dd_arena_array(arena, ROWS, sizeof *rows, _Alignof(rt_side_record));
		if (DD_EXPECT(t, rows != NULL))
		{
			for (uint32_t i = 0; i < ROWS; ++i)
				rows[i] = (rt_side_record){.key = i + UINT64_C(1), .title = DD_STR("row")};
			check_rail(t, v, window, RT_TAB_FILES, RT_SIDE_FILES, &v->files_scroll, &v->files, rows, ROWS);
			check_rail(t, v, window, RT_TAB_SEARCH, RT_SIDE_RESULTS, &v->results_scroll, &v->results, rows, ROWS);
			check_rail(t, v, window, RT_TAB_REVIEW, RT_SIDE_REVIEW, &v->review_scroll, &v->review, rows, ROWS);
		}
	}
	ui_window_close(window);
	rt_sidebar_free();
	s->view = (rt_sidebar_view){0};
}

static void should_start_on_files_with_no_filter_case(dd_test* t)
{
	rt_test_case(t, should_start_on_files_with_no_filter);
}

static void should_select_the_tab_it_is_given_case(dd_test* t)
{
	rt_test_case(t, should_select_the_tab_it_is_given);
}

static void should_clear_filters_on_button_press_case(dd_test* t)
{
	rt_test_case(t, should_clear_filters_on_button_press);
}

static void should_resize_above_and_scroll_below_the_same_sidebar_rail_case(dd_test* t)
{
	rt_test_case(t, should_resize_above_and_scroll_below_the_same_sidebar_rail);
}

static const dd_test_case cases[] = {
	{"should_start_on_files_with_no_filter", should_start_on_files_with_no_filter_case},
	{"should_select_the_tab_it_is_given", should_select_the_tab_it_is_given_case},
	{"should_clear_filters_on_button_press", should_clear_filters_on_button_press_case},
	{"should_resize_above_and_scroll_below_the_same_sidebar_rail",
     should_resize_above_and_scroll_below_the_same_sidebar_rail_case},
};

const dd_test_suite rt_sidebar_suite = {"sidebar", cases, sizeof cases / sizeof cases[0]};
