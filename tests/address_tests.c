// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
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
	dd_string folder = {0};
	if (rt_test_file(run, dd_string_cstr("project"), &folder))
	{
		rt_address_open_folder(folder);
		rt_test_expect_equal_string(run, dd_string_cstr("Go to a file in project"), a->placeholder,
		                            dd_string_cstr("a folder pick names its folder"));
	}
	rt_address_close();
	rt_address_free();
	rt_quick_free();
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

// The hint is the mode's own while only its prefix is there, and the status bar follows the prefix typed.
static void should_say_what_the_box_is_for_until_text_is_typed(rt_test_run* run)
{
	rt_address_open(RT_PREFIX_FILE);
	const dd_string files = rt_address_cue();
	rt_test_expect_true(run, files.len != 0, dd_string_cstr("the empty box says what it searches"));
	type_text("@");
	const dd_string symbols = rt_address_cue();
	rt_test_expect_true(run, symbols.len != 0 && !dd_string_eq(files, symbols),
	                    dd_string_cstr("a prefix changes the hint"));
	rt_test_expect_equal_string(run, symbols, rt_chrome_message(), dd_string_cstr("and the status bar with it"));
	type_text("@run");
	rt_test_expect_equal_string(run, (dd_string){0}, rt_address_cue(), dd_string_cstr("typed text needs no hint"));
	rt_address_close();
	rt_test_expect_equal_string(run, (dd_string){0}, rt_address_cue(), dd_string_cstr("nor does a closed box"));
	rt_test_expect_equal_string(run, (dd_string){0}, rt_chrome_message(), dd_string_cstr("the status bar is cleared"));
	rt_address_free();
	rt_quick_free();
}

static void should_say_what_the_box_is_for_until_text_is_typed_case(dd_test* t)
{
	rt_test_case(t, should_say_what_the_box_is_for_until_text_is_typed);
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
	{"should_say_what_the_box_is_for_until_text_is_typed", should_say_what_the_box_is_for_until_text_is_typed_case},
	{"should_route_each_prefix_to_its_provider", should_route_each_prefix_to_its_provider_case},
	{"should_pass_the_rest_after_the_prefix", should_pass_the_rest_after_the_prefix_case},
	{"should_keep_the_typed_text_and_route_it_by_its_prefix",
     should_keep_the_typed_text_and_route_it_by_its_prefix_case},
	{"should_choose_a_row_by_its_place_and_clear_its_cue",
     should_choose_a_row_by_its_place_and_clear_its_cue_case},
};

const dd_test_suite rt_address_suite = {"address", cases, sizeof cases / sizeof cases[0]};
