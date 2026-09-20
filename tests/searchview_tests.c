// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Search tab's cases that need no answer: the query box's version changes for the application's requests and not for
// typing, and the tab handles its own events.

#include "rt_searchview.h"

#include "rt_app.h"
#include "rt_search.h"
#include "rt_sidebar.h"
#include "rt_test_support.h"

#include <string.h>

static void reset_search(void)
{
	rt_search_state* ss = &rt_state()->search;
	if (ss->text_ready) dd_arena_free(&ss->text);
	if (ss->rows_ready) dd_arena_free(&ss->rows);
	rt_block_free(ss->hits);
	memset(ss, 0, sizeof *ss);
}

static void should_bump_the_query_version_only_for_requests(rt_test_run* run)
{
	reset_search();
	rt_search_state* ss = &rt_state()->search;
	const uint64_t before = ss->query_version;
	rt_test_expect_true(run, rt_search_typed(dd_string_cstr("needle")) == DD_OK,
	                    dd_string_cstr("typed text is accepted"));
	rt_test_expect_true(run, ss->query_version == before, dd_string_cstr("typing keeps the box's version"));
	rt_test_expect_true(run, rt_search_request(dd_string_cstr("other")) == DD_OK,
	                    dd_string_cstr("a request is accepted"));
	rt_test_expect_true(run, ss->query_version == before + 1,
	                    dd_string_cstr("a request moves the box to the new text"));
	rt_test_expect_true(run, rt_search_request(dd_string_cstr("other")) == DD_OK,
	                    dd_string_cstr("the same text is accepted"));
	rt_test_expect_true(run, ss->query_version == before + 1, dd_string_cstr("the same text does not move the box"));
	reset_search();
}

static void should_take_only_its_own_events(rt_test_run* run)
{
	reset_search();
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_PRESS;
	e.id = RT_SIDE_RESULTS;
	rt_test_expect_true(run, rt_searchview_event(NULL, &e, NULL) == UI_DEFAULT,
	                    dd_string_cstr("an unhandled event falls through"));

	e.type = UI_EV_SELECT;
	e.in.selection.focus = 3;
	e.in.selection.anchor = 3;
	e.in.selection.count = 1;
	rt_test_expect_true(run, rt_searchview_event(NULL, &e, NULL) == UI_DONE,
	                    dd_string_cstr("a selection in the results list is handled"));
	rt_test_expect_true(run, rt_state()->search.cursor == 3, dd_string_cstr("and updates the cursor"));
	rt_test_expect_true(run, !rt_searchview_step(true), dd_string_cstr("there is no result to step to without an answer"));
	reset_search();
}

static void should_bump_the_query_version_only_for_requests_case(dd_test* t)
{
	rt_test_case(t, should_bump_the_query_version_only_for_requests);
}

static void should_take_only_its_own_events_case(dd_test* t)
{
	rt_test_case(t, should_take_only_its_own_events);
}

static const dd_test_case cases[] = {
	{"should_bump_the_query_version_only_for_requests", should_bump_the_query_version_only_for_requests_case},
	{"should_take_only_its_own_events", should_take_only_its_own_events_case},
};

const dd_test_suite rt_searchview_suite = {"searchview", cases, sizeof cases / sizeof cases[0]};
