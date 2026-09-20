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
	{"should_route_each_prefix_to_its_provider", should_route_each_prefix_to_its_provider_case},
	{"should_pass_the_rest_after_the_prefix", should_pass_the_rest_after_the_prefix_case},
	{"should_keep_the_typed_text_and_route_it_by_its_prefix",
     should_keep_the_typed_text_and_route_it_by_its_prefix_case},
};

const dd_test_suite rt_address_suite = {"address", cases, sizeof cases / sizeof cases[0]};
