// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The agent's table: the twelve tools in source order, their tiers and annotations, the arguments their schemas require and
// bound, the refusal a modal root brings, and the names its help gives.

#include "rt_mcp.h"

#include "rt_alloc.h"
#include "rt_cmd.h"
#include "rt_test_support.h"

#include "libdesktop/ui/snapshot.h"

#include <stdbool.h>
#include <string.h>

typedef struct rt_mcp_expected_tool
{
	const char* name;
	uint32_t tier;
	uint32_t flags;
} rt_mcp_expected_tool;

static const rt_mcp_expected_tool rt_mcp_expected[] = {
	{"open", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"document_read", UI_AGENT_TIER_READ,
	 UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"document_edit", UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"search_files", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"symbols", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"references", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"git_status", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"review", UI_AGENT_TIER_READ, UI_AGENT_TOOL_NEEDS_WINDOW},
	{"projects", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"explore_info", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW},
	{"change_briefing", UI_AGENT_TIER_READ, UI_AGENT_TOOL_NEEDS_WINDOW},
	{"code_quality", UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW},
};

static bool rt_mcp_test_contains(dd_string text, const char* needle)
{
	const size_t n = strlen(needle);
	if (text.len < n) return false;
	for (size_t i = 0; i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle, n) == 0) return true;
	}
	return false;
}

static const ui_agent_tool* rt_mcp_test_tool(const ui_agent_tool* tools, size_t count, const char* name)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (dd_string_eq(tools[i].name, dd_string_cstr(name))) return &tools[i];
	}
	return NULL;
}

static void should_offer_the_twelve_app_tools_in_source_order(rt_test_run* run)
{
	size_t count = 0;
	const ui_agent_tool* tools = rt_mcp_tools(&count);
	if (!rt_test_expect_equal_size(run, 12, count, dd_string_cstr("the table offers twelve tools"))) return;
	for (size_t i = 0; i < count; ++i)
	{
		if (!rt_test_expect_equal_string(
				run, dd_string_cstr(rt_mcp_expected[i].name), tools[i].name,
				dd_string_cstr("the tool at this place is the one app_mcp.cpp registers there")))
		{
			return;
		}
	}
}

static void should_give_each_tool_its_tier_and_annotations(rt_test_run* run)
{
	size_t count = 0;
	const ui_agent_tool* tools = rt_mcp_tools(&count);
	for (size_t i = 0; i < count && i < sizeof rt_mcp_expected / sizeof rt_mcp_expected[0]; ++i)
	{
		const rt_mcp_expected_tool* want = &rt_mcp_expected[i];
		const ui_agent_tool* got = rt_mcp_test_tool(tools, count, want->name);
		if (!rt_test_expect_true(run, got != NULL, dd_string_cstr("the tool is offered"))) return;
		if (!rt_test_expect_true(run, got->tier == want->tier, dd_string_cstr("the tool has its tier"))) return;
		if (!rt_test_expect_true(run, got->flags == want->flags,
		                         dd_string_cstr("the tool has its annotations and needs the window")))
		{
			return;
		}
	}
}

static void should_require_the_arguments_its_schema_names(rt_test_run* run)
{
	size_t count = 0;
	const ui_agent_tool* tools = rt_mcp_tools(&count);
	static const struct
	{
		const char* name;
		const char* required;
	} expected[] = {
		{"open", "\"required\":[\"path\"]"},
		{"document_edit", "\"required\":[\"text\"]"},
		{"search_files", "\"required\":[\"query\"]"},
		{"references", "\"required\":[\"symbol\"]"},
	};
	for (size_t i = 0; i < count; ++i)
	{
		const char* required = NULL;
		for (size_t k = 0; k < sizeof expected / sizeof expected[0]; ++k)
		{
			if (dd_string_eq(tools[i].name, dd_string_cstr(expected[k].name))) required = expected[k].required;
		}
		if (required != NULL)
		{
			if (!rt_test_expect_true(run, rt_mcp_test_contains(tools[i].input_schema, required),
			                         dd_string_cstr("the schema requires the argument the tool needs")))
			{
				return;
			}
		}
		else if (!rt_test_expect_true(run, !rt_mcp_test_contains(tools[i].input_schema, "\"required\""),
		                              dd_string_cstr("a tool with no required argument says none")))
		{
			return;
		}
	}
}

static void should_bound_the_arguments_as_its_schema_does(rt_test_run* run)
{
	size_t count = 0;
	const ui_agent_tool* tools = rt_mcp_tools(&count);
	static const struct
	{
		const char* name;
		const char* bound;
	} expected[] = {
		{"document_read", "\"line_count\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2000,"},
		{"search_files", "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1000,"},
		{"references", "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":500,"},
	};
	for (size_t k = 0; k < sizeof expected / sizeof expected[0]; ++k)
	{
		const ui_agent_tool* tool = rt_mcp_test_tool(tools, count, expected[k].name);
		if (!rt_test_expect_true(run, tool != NULL, dd_string_cstr("the tool is offered"))) return;
		if (!rt_test_expect_true(run, rt_mcp_test_contains(tool->input_schema, expected[k].bound),
		                         dd_string_cstr("the schema bounds the argument")))
		{
			return;
		}
	}
}

typedef struct snap_draft
{
	uint64_t states[2];
} snap_draft;

static void layout_snap(dd_packer* p, const void* draft)
{
	const snap_draft* d = draft;
	const dd_ref head_ref = dd_pack_space(p, sizeof(ui_snapshot), _Alignof(ui_snapshot));
	const dd_span span = dd_pack_array(p, 2, sizeof(ui_snapshot_node), _Alignof(ui_snapshot_node));
	ui_snapshot* snap = dd_packer_at(p, head_ref);
	if (snap != NULL)
	{
		snap->nodes = span;
		snap->focus = UINT32_MAX;
		snap->views = 1;
	}
	ui_snapshot_node* nodes = dd_packer_records(p, span);
	if (nodes != NULL)
	{
		nodes[0].state = d->states[0];
		nodes[0].parent = UINT32_MAX;
		nodes[1].state = d->states[1];
		nodes[1].parent = UINT32_MAX;
	}
}

static void should_refuse_a_call_while_a_modal_root_holds_the_window(rt_test_run* run)
{
	const snap_draft modal_draft = {{UI_STATE_FOCUSABLE, UI_STATE_MODAL}};
	const dd_block* modal = rt_pack(layout_snap, &modal_draft, UI_SNAPSHOT_MAGIC, UI_SNAPSHOT_VERSION);
	if (!rt_test_expect_true(run, modal != NULL, dd_string_cstr("the modal snapshot packs"))) return;
	const bool has_modal = rt_mcp_snapshot_modal((const ui_snapshot*)(const void*)modal);
	rt_block_free(modal);
	if (!rt_test_expect_true(run, has_modal, dd_string_cstr("a modal root holds the window"))) return;

	const snap_draft free_draft = {{UI_STATE_FOCUSABLE, UI_STATE_FOCUSABLE}};
	const dd_block* free_snap = rt_pack(layout_snap, &free_draft, UI_SNAPSHOT_MAGIC, UI_SNAPSHOT_VERSION);
	if (!rt_test_expect_true(run, free_snap != NULL, dd_string_cstr("the non-modal snapshot packs"))) return;
	const bool has_modal_after = rt_mcp_snapshot_modal((const ui_snapshot*)(const void*)free_snap);
	rt_block_free(free_snap);
	if (!rt_test_expect_true(run, !has_modal_after, dd_string_cstr("without a modal root input is free"))) return;

	rt_test_expect_equal_string(
		run,
		dd_string_cstr("A dialog or menu is open, and input waits behind it: snapshot shows it, and act or press "
	                   "answers it"),
		rt_mcp_modal_refusal(), dd_string_cstr("the refusal names the tools that read and answer a dialog or a menu"));
}

// The tools libdesktop gives every application (../libdesktop/docs/mcp.md), which the help may name.
static const char* const rt_mcp_generic_tools[] = {
	"status",      "diagnostics", "help",     "list_windows", "snapshot", "act",        "press",
	"set_text",    "run_command", "keys",     "type_text",    "wait_until_idle",        "screenshot",
	"log_read",    "job_wait",    "job_cancel", "resize_window", "window_command",
};

// The words of an answer the descriptions name: document_read's read_only flag and review's needs_eyes group.
static const char* const rt_mcp_answer_words[] = {"read_only", "needs_eyes"};

static bool rt_mcp_test_word_byte(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Whether word is a tool of the session, a command, a property or a choice in a tool's schema, or a word of an answer.
static bool rt_mcp_test_known_name(dd_string word)
{
	size_t count = 0;
	const ui_agent_tool* tools = rt_mcp_tools(&count);
	for (size_t i = 0; i < count; ++i)
	{
		if (dd_string_eq(tools[i].name, word)) return true;
	}
	for (size_t i = 0; i < sizeof rt_mcp_generic_tools / sizeof rt_mcp_generic_tools[0]; ++i)
	{
		if (dd_string_eq(dd_string_cstr(rt_mcp_generic_tools[i]), word)) return true;
	}
	for (size_t i = 0; i < sizeof rt_mcp_answer_words / sizeof rt_mcp_answer_words[0]; ++i)
	{
		if (dd_string_eq(dd_string_cstr(rt_mcp_answer_words[i]), word)) return true;
	}
	size_t commands = 0;
	(void)rt_cmd_table(&commands);
	for (size_t i = 0; i < commands; ++i)
	{
		if (dd_string_eq(rt_cmd_name((uint32_t)i), word)) return true;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string schema = tools[i].input_schema;
		for (size_t at = 0; at + word.len + 2 <= schema.len; ++at)
		{
			if (schema.p[at] == '"' && schema.p[at + word.len + 1] == '"' &&
			    memcmp(schema.p + at + 1, word.p, word.len) == 0)
			{
				return true;
			}
		}
	}
	return false;
}

// Expects every name with an underscore in text - a tool, a command, an argument - to be one the session knows, and
// counts them in named.
static bool rt_mcp_test_names_known(rt_test_run* run, dd_string text, size_t* named)
{
	size_t at = 0;
	while (at < text.len)
	{
		if (!rt_mcp_test_word_byte(text.p[at]))
		{
			++at;
			continue;
		}
		const size_t start = at;
		bool underscore = false;
		for (; at < text.len && rt_mcp_test_word_byte(text.p[at]); ++at)
		{
			underscore = underscore || text.p[at] == '_';
		}
		const dd_string word = dd_string_make(text.p + start, at - start);
		if (!underscore) continue;
		if (!rt_mcp_test_known_name(word))
		{
			return rt_test_expect_equal_string(run, dd_string_cstr("a tool, a command, a schema's or an answer's word"),
			                                   word, dd_string_cstr("the help names only what the session offers"));
		}
		++*named;
	}
	return true;
}

static void should_name_only_the_tools_and_commands_the_session_offers(rt_test_run* run)
{
	const ui_agent_app* app = rt_mcp_table();
	size_t named = 0;
	if (!rt_mcp_test_names_known(run, app->instructions, &named)) return;
	for (size_t i = 0; i < app->topic_count; ++i)
	{
		if (!rt_mcp_test_names_known(run, app->topics[i].text, &named)) return;
	}
	for (size_t i = 0; i < app->tool_count; ++i)
	{
		if (!rt_mcp_test_names_known(run, app->tools[i].description, &named)) return;
	}
	if (!rt_mcp_test_names_known(run, rt_mcp_modal_refusal(), &named)) return;
	rt_test_expect_true(run, named != 0, dd_string_cstr("the help names the tools it offers"));
}

static void should_offer_the_twelve_app_tools_in_source_order_case(dd_test* t)
{
	rt_test_case(t, should_offer_the_twelve_app_tools_in_source_order);
}

static void should_give_each_tool_its_tier_and_annotations_case(dd_test* t)
{
	rt_test_case(t, should_give_each_tool_its_tier_and_annotations);
}

static void should_require_the_arguments_its_schema_names_case(dd_test* t)
{
	rt_test_case(t, should_require_the_arguments_its_schema_names);
}

static void should_bound_the_arguments_as_its_schema_does_case(dd_test* t)
{
	rt_test_case(t, should_bound_the_arguments_as_its_schema_does);
}

static void should_refuse_a_call_while_a_modal_root_holds_the_window_case(dd_test* t)
{
	rt_test_case(t, should_refuse_a_call_while_a_modal_root_holds_the_window);
}

static void should_name_only_the_tools_and_commands_the_session_offers_case(dd_test* t)
{
	rt_test_case(t, should_name_only_the_tools_and_commands_the_session_offers);
}

static const dd_test_case cases[] = {
	{"should_offer_the_twelve_app_tools_in_source_order", should_offer_the_twelve_app_tools_in_source_order_case},
	{"should_give_each_tool_its_tier_and_annotations", should_give_each_tool_its_tier_and_annotations_case},
	{"should_require_the_arguments_its_schema_names", should_require_the_arguments_its_schema_names_case},
	{"should_bound_the_arguments_as_its_schema_does", should_bound_the_arguments_as_its_schema_does_case},
	{"should_refuse_a_call_while_a_modal_root_holds_the_window",
	 should_refuse_a_call_while_a_modal_root_holds_the_window_case},
	{"should_name_only_the_tools_and_commands_the_session_offers",
	 should_name_only_the_tools_and_commands_the_session_offers_case},
};

const dd_test_suite rt_mcp_suite = {"mcp", cases, sizeof cases / sizeof cases[0]};
