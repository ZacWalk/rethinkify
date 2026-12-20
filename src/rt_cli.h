// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP2. The contract drafted by the design owner (rethinkify-design.md, sections 3.1 and 3.5). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the command-line modes. The ones that print and exit without a window (/test, /spell, /projects, /index,
// /audit, /audit-json) run here and return their exit code; the agent's sessions (-mcp, -tool:) are libdesktop's and
// are only recognised here; a plain path argument is the window's starting folder or file. The output of each mode is
// the output of the C++ program, byte for byte.

#ifndef RT_CLI_H
#define RT_CLI_H

#include "rt_base.h"

#include <stdbool.h>
#include <stdint.h>

// Runs the console mode the arguments name (program first, as pf_start gives them), and returns its exit code. Returns
// -1 when the program should open its window: no console mode was named, or only an agent session was (-mcp, which
// libdesktop serves), or a -tool: call, which libdesktop makes once the program has started. Writes no configuration.
int32_t rt_cli_run(dd_view_string args);

// True when the arguments name the agent's session (-mcp, -tool:), which libdesktop serves.
bool rt_cli_is_agent(dd_view_string args);

// The path a window opens on: the last plain argument, where "." is the working folder. False when there is none.
// The text is copied into a static arena that nothing restores or frees, so it lasts for the run.
bool rt_cli_path_argument(dd_view_string args, dd_string* path);
// Releases the static arenas held for the command-line modes and path arguments.
void rt_cli_free(void);

// What the audit modes read from the arguments: /commits:<n>, which is thirty when none is given or it is not a number
// above zero, and /since:<date>, empty when none. The texts lie in the arguments.
typedef struct rt_cli_audit_options
{
	size_t commits;
	dd_string since;
} rt_cli_audit_options;
rt_cli_audit_options rt_cli_audit_options_of(dd_view_string args);

// What /spell prints for word, written into arena: whether a checker is available, whether the word is valid, its
// suggestions and the diagnostics line.
typedef struct rt_cli_spell_result
{
	bool available;
	bool valid;
	dd_view_string suggestions;
	dd_string diagnostics;
} rt_cli_spell_result;

dd_status rt_cli_spell_report(dd_string word, const rt_cli_spell_result* spell, dd_arena* arena, dd_string* out);

#endif
