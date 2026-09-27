// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The address box's tests: each prefix routes the text to its provider, and the rest is what it asks for.

#include "rt_address.h"

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_quick.h"
#include "rt_test_support.h"

#include <string.h>

static void should_route_each_prefix_to_its_provider(rt_test_run* run)
{
	static const struct
	{
		const char* text;
		rt_address_prefix prefix;
	} cases[] = {
		{"", RT_PREFIX_FILE},
		{"main", RT_PREFIX_FILE},
		{">save", RT_PREFIX_COMMAND},
		{":12", RT_PREFIX_LINE},
		{"@run", RT_PREFIX_SYMBOL},
		{"#Foo", RT_PREFIX_WORKSPACE_SYMBOL},
		{"/text", RT_PREFIX_DOCUMENT_TEXT},
		{"%text", RT_PREFIX_TEXT},
		{"?help", RT_PREFIX_HELP},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		dd_string rest = {0};
		const rt_address_prefix prefix = rt_address_prefix_of(dd_string_cstr(cases[i].text), &rest);
		if (!rt_test_expect_true(run, prefix == cases[i].prefix, dd_string_cstr(cases[i].text)))
		{
			return;
		}
	}
}

static void should_pass_the_rest_after_the_prefix(rt_test_run* run)
{
	dd_string rest = {0};
	(void)rt_address_prefix_of(dd_string_cstr(">save all"), &rest);
	rt_test_expect_true(run, dd_string_eq(rest, dd_string_cstr("save all")), dd_string_cstr("the text after '>'"));
}

// The text typed into the box.
static void type_text(const char* text)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_CHANGE;
	e.id = RT_TITLE_ADDRESS;
	e.in.text = dd_string_cstr(text);
	(void)rt_address_event(NULL, &e, NULL);
}

// The box keeps what it opens with and what is typed, and the prefix typed chooses the provider the rest goes to.
static void should_keep_the_typed_text_and_route_it_by_its_prefix(rt_test_run* run)
{
	const rt_address_state* a = &rt_state()->address;
	rt_address_open(RT_PREFIX_COMMAND);
	rt_test_expect_equal_string(run, dd_string_cstr(">"), a->text, dd_string_cstr("the box opens with the prefix"));
	type_text(":12");
	rt_test_expect_equal_string(run, dd_string_cstr(":12"), a->text, dd_string_cstr("the box keeps the typed text"));
	rt_test_expect_true(run, a->prefix == RT_PREFIX_LINE, dd_string_cstr("':' routes to the lines"));
	type_text("main");
	rt_test_expect_true(run, a->prefix == RT_PREFIX_FILE, dd_string_cstr("no prefix routes to the files"));
	rt_address_close();
	rt_address_free();
	rt_quick_free();
}

static void send_to_box(uint16_t type, int32_t value)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = type;
	e.id = type == UI_EV_FOCUS && value == 0 ? 0 : RT_TITLE_ADDRESS;
	e.via = UI_VIA_KEY;
	e.in.value = value;
	(void)rt_address_event(NULL, &e, NULL);
}

// The keyboard entering the box begins a session on the path it shows, which asks nothing until it is changed.
static void should_begin_on_the_path_it_shows_and_leave_it_unasked(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_address_state* a = &app->address;
	const dd_string saved_root = app->flow.root;
	dd_string root = {0};
	char place[RT_CHROME_ADDRESS];
	if (!rt_test_file(run, dd_string_cstr("project"), &root)) return;
	app->flow.root = root;

	send_to_box(UI_EV_FOCUS, 1);
	rt_test_expect_true(run, a->open, dd_string_cstr("a press in the box opens it"));
	rt_test_expect_equal_string(run, dd_string_cstr("project"), a->text, dd_string_cstr("it holds the path it showed"));
	send_to_box(UI_EV_COMMIT, 0);
	rt_test_expect_true(run, !a->open, dd_string_cstr("Return on the path unchanged closes it"));

	send_to_box(UI_EV_FOCUS, 1);
	type_text(":12");
	rt_test_expect_true(run, a->prefix == RT_PREFIX_LINE, dd_string_cstr("text typed over the path is routed"));
	send_to_box(UI_EV_CANCEL, 0);
	rt_test_expect_true(run, !a->open, dd_string_cstr("Escape closes the box"));
	rt_test_expect_equal_string(run, dd_string_cstr("project"), rt_chrome_place(place, sizeof place),
	                            dd_string_cstr("and the path is what it shows again"));

	send_to_box(UI_EV_FOCUS, 1);
	send_to_box(UI_EV_FOCUS, 0);
	rt_test_expect_true(run, !a->open, dd_string_cstr("the keyboard leaving the box closes it"));
	app->flow.root = saved_root;
	rt_address_free();
	rt_quick_free();
}

static void should_begin_on_the_path_it_shows_and_leave_it_unasked_case(dd_test* t)
{
	rt_test_case(t, should_begin_on_the_path_it_shows_and_leave_it_unasked);
}

// The help's row pressed routes the box by its place in the list, and what the box was for goes when it closes.
static void should_choose_a_row_by_its_place_and_clear_its_cue(rt_test_run* run)
{
	const rt_address_state* a = &rt_state()->address;
	rt_address_open(RT_PREFIX_HELP);
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_CHANGE;
	e.id = RT_TITLE_ADDRESS;
	e.via = UI_VIA_POINTER;
	e.item = 3;
	e.in.text = dd_string_cstr("Go to Line");
	(void)rt_address_event(NULL, &e, NULL);
	e.type = UI_EV_COMMIT;
	(void)rt_address_event(NULL, &e, NULL);
	rt_test_expect_true(run, a->open && a->prefix == RT_PREFIX_LINE, dd_string_cstr("the third route is the lines"));
	rt_test_expect_equal_string(run, dd_string_cstr(":"), a->text, dd_string_cstr("the box holds the route's prefix"));
	rt_address_open(RT_PREFIX_LINE);
	rt_test_expect_true(run, rt_chrome_message().len != 0, dd_string_cstr("the status bar says what to type"));
	rt_address_close();
	rt_test_expect_equal_string(run, (dd_string){0}, rt_chrome_message(), dd_string_cstr("the hint goes with the box"));
	rt_address_free();
	rt_quick_free();
}

// The status bar follows the prefix typed.
static void should_say_what_the_box_is_for(rt_test_run* run)
{
	rt_address_open(RT_PREFIX_FILE);
	const dd_string files = dd_arena_string(rt_test_arena(run), rt_chrome_message());
	rt_test_expect_true(run, files.len != 0, dd_string_cstr("the empty box says what it searches"));
	type_text("@");
	const dd_string symbols = rt_chrome_message();
	rt_test_expect_true(run, symbols.len != 0 && !dd_string_eq(files, symbols),
	                    dd_string_cstr("a prefix changes the hint"));
	rt_address_close();
	rt_test_expect_equal_string(run, (dd_string){0}, rt_chrome_message(), dd_string_cstr("the status bar is cleared"));
	rt_address_free();
	rt_quick_free();
}

static void should_say_what_the_box_is_for_case(dd_test* t)
{
	rt_test_case(t, should_say_what_the_box_is_for);
}

static void should_choose_a_row_by_its_place_and_clear_its_cue_case(dd_test* t)
{
	rt_test_case(t, should_choose_a_row_by_its_place_and_clear_its_cue);
}

static void should_route_each_prefix_to_its_provider_case(dd_test* t)
{
	rt_test_case(t, should_route_each_prefix_to_its_provider);
}

static void should_pass_the_rest_after_the_prefix_case(dd_test* t)
{
	rt_test_case(t, should_pass_the_rest_after_the_prefix);
}

static void should_keep_the_typed_text_and_route_it_by_its_prefix_case(dd_test* t)
{
	rt_test_case(t, should_keep_the_typed_text_and_route_it_by_its_prefix);
}

static const dd_test_case cases[] = {
	{"should_begin_on_the_path_it_shows_and_leave_it_unasked", should_begin_on_the_path_it_shows_and_leave_it_unasked_case},
	{"should_say_what_the_box_is_for", should_say_what_the_box_is_for_case},
	{"should_route_each_prefix_to_its_provider", should_route_each_prefix_to_its_provider_case},
	{"should_pass_the_rest_after_the_prefix", should_pass_the_rest_after_the_prefix_case},
	{"should_keep_the_typed_text_and_route_it_by_its_prefix",
     should_keep_the_typed_text_and_route_it_by_its_prefix_case},
	{"should_choose_a_row_by_its_place_and_clear_its_cue",
     should_choose_a_row_by_its_place_and_clear_its_cue_case},
};

const dd_test_suite rt_address_suite = {"address", cases, sizeof cases / sizeof cases[0]};
