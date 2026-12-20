// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The contract drafted by the design owner (rethinkify-design.md, sections 2.1 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the edit operations of the document - sort and remove duplicates, reformat JSON, format the document through
// clang-format, calculate the selection and the spell-check mode. Each is one undo step of the active document's buffer,
// as the C++ operations are.

#ifndef RT_EDIT_H
#define RT_EDIT_H

#include "rt_base.h"

#include "rt_doc.h"
#include "rt_job.h"

#include <stdint.h>

// The operations, as the commands that run them name them (rd-app-cmds.md section 1).
typedef enum rt_edit_op
{
	RT_EDIT_SORT_REMOVE_DUPLICATES = 0, // edit_sort_remove_duplicates
	RT_EDIT_REFORMAT_JSON,              // edit_reformat
	RT_EDIT_FORMAT_DOCUMENT,            // edit_format_document, through clang-format
	RT_EDIT_CALCULATE_SELECTION,        // edit_calc_selection, through rt_calc.h
	RT_EDIT_SPELL_CHECK,                // edit_spell_check: toggles the document's spell check
} rt_edit_op;

// The edit state (rt_app.edit): scratch for an operation's text, in an arena restored after each run.
typedef struct rt_edit_state
{
	dd_arena scratch;
	uint32_t runs;
	rt_input format_input;
	const rt_doc* format_doc;
	uint64_t format_revision;
	uint32_t format_doc_generation;
} rt_edit_state;

// The codes of the edit operations are RT_EDIT_ACT_BASE + offset, in the RT_ACT_DOC range after the views (rt_docview.h).
enum
{
	RT_EDIT_ACT_BASE = 21000,
};

// Runs one operation on the active document. DD_INVALID_ARGUMENT when there is none, DD_ACCESS_DENIED when it is read only.
dd_status rt_edit_run(rt_edit_op op);
void rt_edit_format_done(rt_ticket ticket, const dd_block* result);

// The text the sort and the JSON layout make of a text, in arena, for tests that run without a document. Sort: the lines in
// byte order with duplicates removed; a final line break stays where the file ends. JSON: the text laid out as VS Code lays
// JSON out, with out holding the result; false, and out untouched, when the text is not one JSON value.
dd_status rt_edit_sort_text(dd_arena* arena, dd_string text, dd_string* out);
bool rt_edit_json_text(dd_arena* arena, dd_string text, dd_string* out);

// Applies the application's spell-check mode to a document as it becomes active: on or off, or by its file's name in auto.
void rt_edit_apply_spell_mode(rt_doc* doc);

#endif
