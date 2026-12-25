// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the document views - the editor, the read-only text, Markdown, hex and the Changes diff - as one view in
// the window's documents slot: a switch over UI_CODE, UI_MARKDOWN, UI_HEX and UI_DIFF, plus the empty page. The code view
// binds the active document, its find matches, changed lines, review gutter marks and annotations.

#ifndef RT_DOCVIEW_H
#define RT_DOCVIEW_H

#include "rt_base.h"
#include "rt_csv.h"

#include "libdesktop/text/buffer.h"
#include "libdesktop/text/syntax.h"
#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rt_doc rt_doc;

// Syntax of the source editor, including implementation headers not known to the generic extension lookup.
txt_language rt_docview_syntax(dd_string path);

// A gutter mark: a line the review changed or found something on. kind is 0 for a changed line, 1 for a finding.
typedef struct rt_mark
{
	int32_t line;  // 0-based
	uint8_t kind;  // 0 changed, 1 finding
	uint8_t level; // a finding's level, as rt_signals' level (0 info, 1 caution, 2 warning); 0 for a changed line
} rt_mark;

// The documents view's controls (ui_def.id).
typedef enum rt_docview_id
{
	RT_DOCVIEW_SWITCH = 1,
	RT_DOCVIEW_EMPTY,
	RT_DOCVIEW_CODE,
	RT_DOCVIEW_MARKDOWN,
	RT_DOCVIEW_HEX,
	RT_DOCVIEW_DIFF,
	RT_DOCVIEW_CODE_PAGE,
	RT_DOCVIEW_SCOPE,
	RT_DOCVIEW_CSV,
	RT_DOCVIEW_SCOPE_STRIP,
	RT_DOCVIEW_FOLDER_HEADING,
	RT_DOCVIEW_FOLDER_FILES,
} rt_docview_id;

enum
{
	RT_DOCVIEW_FIND_TEXT = 256,
};

// The documents view's block: ui_view first, then the switch and each document control's state.
typedef struct rt_docview_block
{
	ui_view view;
	ui_switch_state pages;
	ui_box_state empty;
	ui_box_state code_page;
	ui_box_state scope_strip;
	ui_button_state scope;
	char scope_text[512];
	ui_code_state code;
	char find_text[RT_DOCVIEW_FIND_TEXT];
	ui_markdown_state markdown;
	ui_hex_state hex;
	ui_diff_state diff;
	ui_table_state csv;
	ui_label_state folder_heading;
	char folder_text[128];
	ui_list_state folder_files;
} rt_docview_block;

// The document views' state (rt_app.docview): the view block, the requested reveal, the expanded finding annotation and the
// arenas holding bound ranges, annotations, Markdown text and hex bytes.
typedef struct rt_docview_state
{
	rt_docview_block view;
	uint64_t reveal_key;
	uint64_t reveal_ticket;
	txt_location reveal_at;
	uint64_t finding_key;
	uint64_t hover_key;
	int32_t finding_line;
	dd_arena hooks;     // ranges, marks and annotations of the bound document, restored on each sync
	dd_arena md_arena;  // Markdown text joined for UI_MARKDOWN
	dd_arena hex_arena; // raw bytes joined for UI_HEX
	dd_arena csv_arena;
	dd_arena folder_arena;
	rt_csv csv;
	ui_field csv_fields[UI_TABLE_COLUMNS + 2];
	char csv_headings[UI_TABLE_COLUMNS][sizeof "Column 4294967295"];
	bool csv_prepared;
	dd_status csv_status;
	const dd_block* scope_index;
	const dd_block* scope_reverse;
	const dd_block* scope_overlay;
	uint64_t scope_revision;
	uint32_t scope_top;
	uint32_t scope_document;
	int32_t scope_line;
	bool scope_cached;
	const rt_doc* bound_doc;
	uint64_t bound_rev;
	uint64_t bound_key;
	uint32_t doc_generation;
	uint32_t md_generation;
	uint32_t hex_generation;
	uint32_t bound_page;
	bool focus_text;
} rt_docview_state;

// Sets the view's definition into its block; called once before the view is shown.
void rt_docview_init(void);

// The documents view header, which rt_ui_open shows in the documents slot.
ui_view* rt_docview_view(void);

// The view's callback, which rt_ui_open shows in RT_SLOT_DOCS.
uint32_t rt_docview_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

// Updates the documents switch, binds the active document or diff and calls rt_cparse_request when a document opens,
// closes or changes. Called by rt_ui_sync.
void rt_docview_sync(uint32_t bits);
void rt_docview_sync_scope(void);
dd_string rt_docview_scope_text(void);
bool rt_docview_csv_preview(void);

// Reveals a 0-based line at the caret's byte if the caret is on it, without changing the selection.
void rt_docview_reveal(int32_t line);

// The review's marks for the file at path (its path key), written into out, at most cap. Returns how many were written.
size_t rt_docview_marks(dd_string path, rt_mark* out, size_t cap);

// The focused text view's clipboard and selection commands. A can_ function says whether the command applies now; an action
// answers whether it did.
bool rt_docview_focus_is_text(void);
dd_string rt_docview_hover_text(void);
bool rt_docview_can_cut(void);
bool rt_docview_can_copy(void);
bool rt_docview_can_paste(void);
bool rt_docview_cut(void);
bool rt_docview_copy(void);
bool rt_docview_paste(void);
void rt_docview_select_all(void);

// True when the active document is an editable text view (C++'s can_edit_document).
bool rt_docview_editable(void);

// View/WordWrap: toggles the wrapping of the active document's lines.
void rt_docview_toggle_word_wrap(void);

// Deletes the selection of the focused text view (C++'s delete_selected_text); can_delete says whether it applies now.
bool rt_docview_can_delete(void);
bool rt_docview_delete(void);

// The name under the caret of the active document, for references and definitions. The name lies in the document's buffer and
// is valid until the document changes. False when no name is under the caret.
bool rt_docview_name_at_caret(dd_string* name);

// The active document's single-line selection, or the word under the caret if nothing is selected. View into the buffer.
bool rt_docview_search_term(dd_string* term);

// The identifier under the caret of buffer, as a view into its line: the run of letters, digits and underscores that the caret
// is in or at the end of. False when there is none.
bool rt_docview_word_at(txt_buffer* buffer, dd_string* name);

#endif
