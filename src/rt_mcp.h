// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP2. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1, 3.4 and 3.5). The owner
// refines this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the agent. The application's table for libdesktop's agent session (rt_mcp_table: its name, instructions, topics,
// tools and hooks) with the twelve application tools of app_mcp.cpp, byte for byte in their names, descriptions, schemas,
// arguments and results. libdesktop serves the session and the generic tools; this module says what only Rethinkify knows.

#ifndef RT_MCP_H
#define RT_MCP_H

#include "rt_base.h"

#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/snapshot.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// How many calls may wait for their answer at once. Each keeps copies of the arguments its answer reads.
enum
{
	RT_MCP_WAITS = 8,
};

// review's actions, as a call that waits for its answer names them.
typedef enum rt_mcp_review_action
{
	RT_MCP_REVIEW_LIST = 0,
	RT_MCP_REVIEW_CHECKPOINT,
	RT_MCP_REVIEW_CLEAR_CHECKPOINT,
	RT_MCP_REVIEW_MARK_REVIEWED,
	RT_MCP_REVIEW_NOTE,
	RT_MCP_REVIEW_PROMPT,
} rt_mcp_review_action;

// What a call that waits for its answer keeps of its arguments: the call's own last only while its tool runs.
typedef struct rt_mcp_wait
{
	bool used;
	bool exclude_tests;          // code_quality
	bool exclude_generated;      // code_quality
	rt_mcp_review_action action; // review
	uint32_t max_files;          // change_briefing
	uint32_t quality_limit;      // code_quality
	size_t limit;                // search_files and symbols: the matches shown
	dd_string text;              // search_files or symbols query, or code_quality path
	dd_string prefix;            // code_quality path_prefix
	dd_string scope;             // symbols
	dd_string sort;              // symbols
} rt_mcp_wait;

// The agent's state (rt_app.agent): what the session allows and has offered, and the arenas and waits its tools use. The
// arenas are made on first use; the scratch is restored after each use, and the waits' text when no call waits.
typedef struct rt_mcp_state
{
	bool started;         // the session has its window
	ui_agent_allow allow; // the tiers the session allows, from -mcp-allow
	size_t withheld;      // application tools the session did not offer
	bool arenas_ready;
	dd_arena scratch;    // the working text and JSON of a tool
	dd_arena waits_text; // the copies the waiting calls keep
	dd_arena_mark waits_mark;
	rt_mcp_wait waits[RT_MCP_WAITS];
} rt_mcp_state;

// The application's agent table, for pf_config.agent. It is static data and outlives the run.
const ui_agent_app* rt_mcp_table(void);

// The application's twelve tools, in source order (rd-mcp.md section 1), and how many there are.
const ui_agent_tool* rt_mcp_tools(size_t* count);

// Hook: what is busy - a load, a search, a review or an Explore model being built.
void rt_mcp_busy(void* ctx, ui_agent_list* out);

// Hook: what the window shows, and the first `listed` of what it lists, as words and as the structured view.
void rt_mcp_view(void* ctx, ui_agent_out* out, size_t listed);

// Whether a snapshot holds a modal root - one that holds the pointer and the keyboard, so input waits behind it.
bool rt_mcp_snapshot_modal(const ui_snapshot* snapshot);

// The refusal a call answers with while a modal root holds the window, naming the tools that show and answer it.
dd_string rt_mcp_modal_refusal(void);

// Frees the agent's arenas at exit and forgets the calls that wait: no wait is left to read the copies. The next use makes
// the arenas again.
void rt_mcp_free(void);

#endif
