// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The address box: its session and its router, the rows it shows (quick open's answers, or the help and the
// text entry this file makes), and what a chosen row does (rt_quick.h's kinds).

#include "rt_address.h"

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_cmd.h"
#include "rt_docview.h"
#include "rt_find.h"
#include "rt_flow.h"
#include "rt_path.h"
#include "rt_quick.h"
#include "rt_review.h"
#include "rt_search.h"
#include "rt_searchview.h"
#include "rt_settings.h"
#include "rt_sys.h"
#include "rt_tree.h"
#include "rt_ui.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"

#include <string.h>

enum
{
	// The most rows the completions list: libdesktop's popup holds no more.
	ADDRESS_ROWS = 96,
	// The address arena's chunk: the typed text, a mode's strings and the rows' texts are short.
	ADDRESS_CHUNK = 4096,
};

// The routes the help lists, in the order the box shows them: the prefix each takes, what it is for, and its icon.
static const struct
{
	const char* prefix;
	const char* text;
	uint32_t icon;
} help_routes[] = {
	{"", "Go to File", RT_ICON_DOCUMENT},
	{">", "Show and Run Commands", RT_ICON_COMMAND},
	{":", "Go to Line", RT_ICON_GO_TO_LINE},
	{"@", "Go to Symbol in File", RT_ICON_SYMBOL},
	{"#", "Go to Symbol in Workspace", RT_ICON_WORKSPACE_SYMBOL},
	{"/", "Find in the Document", RT_ICON_FIND},
	{"%", "Search for Text in Files", RT_ICON_TEXT_SEARCH},
	{"?", "Help", RT_ICON_HELP},
};

static bool is_mode(rt_address_prefix prefix)
{
	return prefix >= RT_PREFIX_RECENT_FOLDERS;
}

// The text a prefix opens the box with (the box holds the prefix as it is typed).
static dd_string prefix_text(rt_address_prefix prefix)
{
	switch (prefix)
	{
	case RT_PREFIX_COMMAND: return dd_string_cstr(">");
	case RT_PREFIX_LINE: return dd_string_cstr(":");
	case RT_PREFIX_SYMBOL: return dd_string_cstr("@");
	case RT_PREFIX_WORKSPACE_SYMBOL: return dd_string_cstr("#");
	case RT_PREFIX_DOCUMENT_TEXT: return dd_string_cstr("/");
	case RT_PREFIX_TEXT: return dd_string_cstr("%");
	case RT_PREFIX_HELP: return dd_string_cstr("?");
	case RT_PREFIX_FILE:
	case RT_PREFIX_RECENT_FOLDERS:
	case RT_PREFIX_HISTORY:
	case RT_PREFIX_ENTRY: return (dd_string){0};
	}
	return (dd_string){0};
}

// The parts joined, in arena, for the texts the box and its rows show.
static dd_string join_text(dd_arena* arena, const dd_string* parts, size_t count)
{
	size_t total = 0;
	for (size_t i = 0; i < count; ++i) total += parts[i].len;
	if (total == 0) return (dd_string){0};
	uint8_t* p = (uint8_t*)dd_arena_alloc_uninit(arena, total, 1);
	if (p == NULL) return (dd_string){0};
	size_t at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (parts[i].len != 0) memcpy(p + at, parts[i].p, parts[i].len);
		at += parts[i].len;
	}
	return dd_string_make(p, total);
}

static dd_string number_of(dd_arena* arena, int64_t value)
{
	uint8_t digits[TXT_NUMBER_INTEGER_TEXT_MAX];
	const dd_slice_u8 out = {digits, sizeof digits};
	dd_string text = {0};
	if (txt_number_int64_text(value, out, &text) != DD_OK) return (dd_string){0};
	return join_text(arena, &text, 1);
}

// The typed text's copy in the address arena, which each change restores to the mark after the mode's own strings.
static void keep_text(rt_address_state* a, dd_string text)
{
	dd_arena_restore(&a->query, a->base);
	a->text = dd_arena_string(&a->query, text);
}

// Asks for the box's list: a session starts with it open. ui asks a view nothing while the view is being called, and what
// begins a session is mostly one of the title bar's own events, so the list is posted for to another view.
static void list_rows(void)
{
	ui_view* status = rt_ui_status_view();
	if (ui_view_shown(status)) (void)pf_post(status, RT_POST_LIST_ADDRESS, status->generation, (dd_view_u8){0});
}

// Whether the box still shows the path the reader clicked into.
static bool untouched(const rt_address_state* a)
{
	return a->place.len > 0 && dd_string_eq(a->text, a->place);
}

// The query's text after its prefix: the whole text for a mode, which takes no prefix, and none for a path not yet changed.
// The path begins with the workspace's own folder, which the files are not listed under.
static dd_string query_rest(const rt_address_state* a)
{
	if (untouched(a)) return (dd_string){0};
	dd_string rest = a->text;
	if (is_mode(a->prefix)) return rest;
	if (rt_address_prefix_of(a->text, &rest) != RT_PREFIX_FILE || a->place.len == 0) return rest;
	const dd_string leaf = rt_path_leaf(rt_flow_root());
	if (leaf.len > 0 && rest.len > leaf.len && memcmp(rest.p, leaf.p, leaf.len) == 0 &&
	    rt_path_is_separator(rest.p[leaf.len]))
		return dd_string_make(rest.p + leaf.len + 1, rest.len - leaf.len - 1);
	return rest;
}

void rt_address_list(void)
{
	rt_title_view* title = &rt_state()->chrome.title;
	if (!rt_state()->address.open || !ui_view_shown(&title->view)) return;
	if (untouched(&rt_state()->address))
	{
		// The press that began the session put the caret down after it: typing is to replace the whole path.
		ui_line* line = &title->address.line;
		line->anchor = 0;
		line->caret = line->len;
		line->selecting = 0;
		ui_update(&title->view, RT_TITLE_ADDRESS);
	}
	const ui_action expand = {.kind = UI_DO_EXPAND,
	                          .via = UI_VIA_KEY,
	                          .view = title->view.index,
	                          .id = RT_TITLE_ADDRESS};
	(void)ui_window_act(title->view.window, &expand);
}

static void set_box_text(rt_address_state* a, dd_string text)
{
	keep_text(a, text);
	++a->version;
	rt_title_view* title = &rt_state()->chrome.title;
	if (ui_view_shown(&title->view)) (void)ui_set_text(&title->view, RT_TITLE_ADDRESS, a->text);
	rt_flow_invalidate(RT_INVALID_TITLE);
}

static dd_string cue_of(const rt_address_state* a);

// Makes the address arena on first use: a zeroed arena has no storage, so every string it was asked for would be empty.
static void ensure_arena(rt_address_state* a)
{
	if (a->query.alloc != NULL) return;
	dd_arena_init_growable(&a->query, rt_alloc(), ADDRESS_CHUNK);
	a->base = dd_arena_save(&a->query);
}

// Forgets the last session's strings, so the box holds only what the next session needs.
static void reset(rt_address_state* a)
{
	ensure_arena(a);
	dd_arena_free(&a->query);
	a->base = dd_arena_save(&a->query);
	a->text = (dd_string){0};
	a->place = (dd_string){0};
	a->subject = (dd_string){0};
	a->placeholder = (dd_string){0};
	a->describe = (dd_string){0};
}

// Whether view is one of the window's own beside the title, showing now: History takes the place of Code's.
static bool takes_keyboard(const ui_view* view)
{
	const rt_history_state* history = &rt_state()->timeline;
	if (!history->shown) return view == rt_ui_docs_view() || view == rt_ui_sidebar_view();
	return view == &history->commits.view || view == &history->files.view || view == &history->patch.view;
}

// Gives the keyboard back as the box closes, at once: a command chosen here goes to the control that has it.
static void return_keyboard(const rt_address_state* a)
{
	ui_window* w = rt_ui_window();
	if (w == NULL) return;
	if (rt_state()->flow.focus == RT_FOCUS_ADDRESS)
	{
		rt_flow_set_focus((rt_view_focus)a->return_focus);
		if (takes_keyboard(a->return_view)) ui_window_set_focus(w, a->return_view);
	}
	// What was chosen may have moved it on, and the box may have opened from a press on it or from History.
	if (takes_keyboard(ui_window_focus(w))) return;
	if (rt_state()->timeline.shown) rt_history_focus();
	else if (rt_state()->flow.focus == RT_FOCUS_LIST) rt_sidebar_focus();
	else rt_docview_focus();
}

// Begins a session: the box shows text, takes the keyboard, and the keyboard goes back to where it was when the box closes.
static void begin(rt_address_prefix prefix, dd_string text)
{
	rt_address_state* a = &rt_state()->address;
	if (!a->open)
	{
		a->return_focus = (uint32_t)(rt_state()->flow.focus == RT_FOCUS_ADDRESS ? RT_FOCUS_TEXT
		                                                                        : rt_state()->flow.focus);
		a->commands = rt_state()->cmd;
		a->return_view = rt_ui_window() != NULL ? ui_window_focus(rt_ui_window()) : NULL;
	}
	a->open = true;
	a->prefix = prefix;
	keep_text(a, text);
	++a->version;
	++a->begin;
	rt_title_view* title = &rt_state()->chrome.title;
	if (ui_view_shown(&title->view))
	{
		(void)ui_set_text(&title->view, RT_TITLE_ADDRESS, a->text);
		(void)ui_focus(&title->view, RT_TITLE_ADDRESS);
	}
	rt_flow_set_focus(RT_FOCUS_ADDRESS);
	rt_flow_invalidate(RT_INVALID_TITLE);
	// The status bar says what the session is for.
	rt_chrome_set_message(cue_of(a));
	// The router answers the text the box opens with, so its rows are ready when the list is asked for.
	if (prefix != RT_PREFIX_HELP && prefix != RT_PREFIX_ENTRY)
		(void)rt_quick_query(prefix, query_rest(a), ++a->query_number);
	list_rows();
}

rt_address_prefix rt_address_prefix_of(dd_string text, dd_string* rest)
{
	*rest = text;
	if (text.len == 0) return RT_PREFIX_FILE;
	rt_address_prefix prefix = RT_PREFIX_FILE;
	switch (text.p[0])
	{
	case '>': prefix = RT_PREFIX_COMMAND; break;
	case ':': prefix = RT_PREFIX_LINE; break;
	case '@': prefix = RT_PREFIX_SYMBOL; break;
	case '#': prefix = RT_PREFIX_WORKSPACE_SYMBOL; break;
	case '/': prefix = RT_PREFIX_DOCUMENT_TEXT; break;
	case '%': prefix = RT_PREFIX_TEXT; break;
	case '?': prefix = RT_PREFIX_HELP; break;
	default: return RT_PREFIX_FILE;
	}
	*rest = dd_string_make(text.p + 1, text.len - 1);
	return prefix;
}

void rt_address_open(rt_address_prefix prefix)
{
	reset(&rt_state()->address);
	begin(prefix, prefix_text(prefix));
}

static void open_mode(rt_address_prefix prefix)
{
	rt_address_state* a = &rt_state()->address;
	reset(a);
	a->base = dd_arena_save(&a->query);
	begin(prefix, (dd_string){0});
}

// Begins a session as the keyboard enters the box: it keeps the path it shows, and the files last read are listed.
static void begin_place(void)
{
	if (rt_state()->timeline.shown)
	{
		rt_address_open_history();
		return;
	}
	rt_address_state* a = &rt_state()->address;
	char buffer[RT_CHROME_ADDRESS];
	reset(a);
	a->place = dd_arena_string(&a->query, rt_chrome_place(buffer, sizeof buffer));
	a->base = dd_arena_save(&a->query);
	begin(RT_PREFIX_FILE, a->place);
}

void rt_address_open_find(void)
{
	rt_address_open(RT_PREFIX_DOCUMENT_TEXT);
}

void rt_address_open_recent(void)
{
	open_mode(RT_PREFIX_RECENT_FOLDERS);
}

void rt_address_open_history(void)
{
	open_mode(RT_PREFIX_HISTORY);
}

void rt_address_open_note(dd_string subject, int32_t line)
{
	rt_address_state* a = &rt_state()->address;
	reset(a);
	a->subject = dd_arena_string(&a->query, subject);
	a->entry_line = line;
	dd_string where = rt_path_leaf(subject);
	if (line >= 0)
	{
		const dd_string with_line[] = {where, dd_string_cstr(":"), number_of(&a->query, line + 1)};
		where = join_text(&a->query, with_line, 3);
	}
	const dd_string placeholder[] = {dd_string_cstr("A note on "), where, dd_string_cstr(" for the agent")};
	const dd_string describe[] = {dd_string_cstr("Add the note on "), where};
	a->placeholder = join_text(&a->query, placeholder, 3);
	a->describe = join_text(&a->query, describe, 2);
	a->base = dd_arena_save(&a->query);
	begin(RT_PREFIX_ENTRY, (dd_string){0});
}

void rt_address_answer(uint32_t query_number)
{
	const rt_address_state* a = &rt_state()->address;
	if (a->open && query_number == a->query_number) rt_flow_invalidate(RT_INVALID_TITLE);
}

// ---- What the box shows ------------------------------------------------------------------------------------------------

static dd_string cue_of(const rt_address_state* a)
{
	switch (a->prefix)
	{
	case RT_PREFIX_COMMAND: return dd_string_cstr("Type the name of a command");
	case RT_PREFIX_LINE: return dd_string_cstr("Type a line number");
	case RT_PREFIX_SYMBOL: return dd_string_cstr("Type the name of a symbol in the document");
	case RT_PREFIX_WORKSPACE_SYMBOL: return dd_string_cstr("Type the name of a declaration in the workspace");
	case RT_PREFIX_DOCUMENT_TEXT: return dd_string_cstr("Type text to find in the document");
	case RT_PREFIX_TEXT: return dd_string_cstr("Type text to search for in files");
	case RT_PREFIX_RECENT_FOLDERS: return dd_string_cstr("Open a folder opened before");
	case RT_PREFIX_HISTORY: return dd_string_cstr("Search commits by message, author, repository or hash");
	case RT_PREFIX_ENTRY: return a->placeholder;
	case RT_PREFIX_HELP: return dd_string_cstr("Choose what to go to");
	case RT_PREFIX_FILE: return dd_string_cstr("Search files by name");
	}
	return (dd_string){0};
}

// The row Return takes: the row quick open selected, else the first one.
static size_t selected_row(const size_t count)
{
	uint32_t query = 0;
	int32_t selected = -1;
	dd_string message = {0};
	rt_quick_answer_info(&query, &selected, &message);
	return selected >= 0 && (size_t)selected < count ? (size_t)selected : 0;
}

// The completions: the help's routes, the text entry's one row, or quick open's answer.
static void answer_rows(rt_address_state* a, ui_reply* reply)
{
	if (a->prefix == RT_PREFIX_HELP)
	{
		for (size_t i = 0; i < sizeof help_routes / sizeof help_routes[0]; ++i)
		{
			const bool default_route = help_routes[i].prefix[0] == '\0';
			ui_choice choice = {0};
			choice.text = dd_string_cstr(help_routes[i].prefix);
			choice.detail = dd_string_cstr(help_routes[i].text);
			if (default_route) choice.text = dd_string_cstr(help_routes[i].text);
			choice.item = (uint64_t)i + 1;
			choice.icon = help_routes[i].icon;
			if (i == 0) choice.flags = UI_CHOICE_DEFAULT;
			(void)ui_reply_choice(reply, &choice);
		}
		return;
	}
	if (a->prefix == RT_PREFIX_ENTRY)
	{
		const dd_string text = txt_str_trim(a->text);
		if (text.len == 0) return;
		ui_choice choice = {0};
		choice.text = text;
		choice.detail = a->describe;
		choice.item = 1;
		choice.icon = RT_ICON_NOTE;
		choice.flags = UI_CHOICE_DEFAULT;
		(void)ui_reply_choice(reply, &choice);
		return;
	}
	size_t count = 0;
	const rt_quick_row* rows = rt_quick_rows(&count);
	const size_t selected = selected_row(count);
	const dd_string message = rt_quick_message();
	if (count == 0 && message.len != 0)
	{
		// Why there is nothing to choose.
		ui_choice choice = {0};
		choice.text = message;
		choice.item = 1;
		choice.flags = UI_CHOICE_DISABLED;
		(void)ui_reply_choice(reply, &choice);
		return;
	}
	// A list longer than the popup shows the rows around the selected one.
	const size_t shown = count < ADDRESS_ROWS ? count : ADDRESS_ROWS;
	size_t start = selected < shown ? 0 : selected - shown / 2;
	if (start > count - shown) start = count - shown;
	for (size_t i = start; i < start + shown; ++i)
	{
		const dd_string description = rt_quick_text(rows[i].description);
		ui_choice choice = {0};
		choice.text = rt_quick_text(rows[i].label);
		choice.detail = description.len > 0 ? description : rt_quick_text(rows[i].right);
		choice.item = (uint64_t)i + 1;
		choice.icon = rows[i].icon;
		if (rows[i].kind == RT_QUICK_MESSAGE) choice.flags = UI_CHOICE_DISABLED;
		else if (i == selected && !untouched(a)) choice.flags = UI_CHOICE_DEFAULT;
		(void)ui_reply_choice(reply, &choice);
	}
}

// ---- Choosing ----------------------------------------------------------------------------------------------------------

// Selects what a range of lines and columns in the active document names, and shows it.
static void select_in_document(int32_t line, int32_t column, int32_t length)
{
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc == NULL || line < 0) return;
	txt_buffer* buffer = rt_doc_buffer(doc);
	const txt_location start = {column < 0 ? 0 : column, line};
	const txt_location end = {start.x + (length > 0 ? length : 0), line};
	txt_buffer_select(buffer, (txt_selection){start, end});
	rt_docview_reveal(line);
}

static void accept_entry(rt_address_state* a)
{
	const dd_string text = txt_str_trim(a->text);
	if (text.len == 0) return;
	const dd_status status = rt_review_note_add(a->subject, a->entry_line, text, NULL);
	if (status != DD_OK)
	{
		rt_chrome_set_message(dd_status_name(status));
		return;
	}
	rt_flow_invalidate(RT_INVALID_REVIEW);
	const dd_string parts[] = {dd_string_cstr("Noted. "), number_of(&a->query, (int64_t)rt_state()->notes.count),
	                           dd_string_cstr(rt_state()->notes.count == 1
	                                              ? " note so far; Copy as Prompt gathers it for the agent."
	                                              : " notes so far; Copy as Prompt gathers them for the agent.")};
	rt_chrome_set_message(join_text(&a->query, parts, 3));
}

static void query(rt_address_state* a, dd_string text);

// What a chosen row of quick open does (rt_quick_kind).
static void perform(rt_address_state* a, const rt_quick_row* row)
{
	const dd_string path = rt_quick_text(row->path);
	const dd_string text = rt_quick_text(row->edit_text);
	switch ((rt_quick_kind)row->kind)
	{
	case RT_QUICK_FILE:
	case RT_QUICK_PATH:
	case RT_QUICK_FOLDER:
		if ((rt_quick_kind)row->kind != RT_QUICK_FILE && row->target != 0) (void)rt_flow_set_root(path);
		else (void)rt_flow_open_path(path, row->line, row->column);
		break;
	case RT_QUICK_COMMIT:
		rt_history_select_commit(row->target);
		a->return_view = NULL; // the arrow keys go on from the commit
		break;
	case RT_QUICK_OPEN_FOLDER: rt_flow_show_open_folder(); break;
	case RT_QUICK_REPOSITORY:
		rt_tree_select_path(path);
		rt_flow_set_focus(RT_FOCUS_LIST);
		break;
	case RT_QUICK_LINE: select_in_document(row->line, row->column, 0); break;
	case RT_QUICK_SYMBOL: select_in_document(row->line, row->column, row->length); break;
	case RT_QUICK_WORKSPACE_SYMBOL: (void)rt_flow_open_range(path, row->line, row->column, row->length); break;
	case RT_QUICK_MATCH:
		(void)rt_find_set(query_rest(a));
		select_in_document(row->line, row->column, row->length);
		break;
	case RT_QUICK_TEXT_SEARCH: rt_searchview_show(text, RT_SEARCH_TEXT, false); break;
	case RT_QUICK_COMMAND: // choose() runs it
	case RT_QUICK_MESSAGE: break;
	}
}

// 0 when nothing exists at path, 1 for a file, 2 for a folder.
static int path_kind_of(dd_string path)
{
	sys_file_info info;
	dd_error error;
	memset(&info, 0, sizeof info);
	memset(&error, 0, sizeof error);
	if (rt_ld_status(sys_path_info(rt_sys_text(path), &info, &error)) != DD_OK) return 0;
	return info.kind == SYS_KIND_DIRECTORY ? 2 : 1;
}

// Return with no row chosen: a file's path, typed, opens as it is (files_provider::commit).
static void commit(rt_address_state* a, dd_string typed)
{
	if (a->prefix != RT_PREFIX_FILE) return;
	dd_string pattern = {0};
	int32_t line = 0;
	int32_t column = 0;
	rt_quick_parse_position(typed, &pattern, &line, &column);
	if (pattern.len == 0) return;
	const dd_string root = rt_flow_root();
	dd_string path = pattern;
	const bool absolute = rt_path_is_absolute(pattern);
	if (!absolute && root.len != 0)
	{
		dd_string joined = {0};
		if (rt_path_join(&a->query, root, pattern, &joined) == DD_OK) path = joined;
	}
	const int kind = path_kind_of(path);
	if (absolute && kind == 2) (void)rt_flow_set_root(path);
	else if (kind != 0) (void)rt_flow_open_path(path, line - 1, column - 1);
	else
	{
		const dd_string parts[] = {dd_string_cstr("No file matches '"), typed, dd_string_cstr("'.")};
		rt_chrome_set_message(join_text(&a->query, parts, 3));
	}
}

// Return, or a press: the row chosen (item, from 1), else the row quick open selected, else the typed text itself.
static void choose(rt_address_state* a, uint64_t item, uint16_t via)
{
	if (item == 0 && untouched(a))
	{
		rt_address_close();
		return;
	}
	if (a->prefix == RT_PREFIX_HELP)
	{
		if (item == 0 || item > sizeof help_routes / sizeof help_routes[0]) return;
		const dd_string route = dd_string_cstr(help_routes[item - 1].prefix);
		set_box_text(a, route);
		query(a, route);
		list_rows();
		return;
	}
	if (a->prefix == RT_PREFIX_ENTRY)
	{
		accept_entry(a);
		rt_address_close();
		return;
	}
	size_t count = 0;
	const rt_quick_row* rows = rt_quick_rows(&count);
	const size_t chosen = item != 0 ? (size_t)item - 1 : selected_row(count);
	if (chosen >= count || rows[chosen].kind == RT_QUICK_MESSAGE)
	{
		commit(a, query_rest(a));
	}
	else if (rows[chosen].kind == RT_QUICK_COMMAND)
	{
		// The box closes first: the command acts where the keyboard was, and may open the box again itself.
		const uint32_t command = rows[chosen].target;
		(void)rt_text_list_push(&rt_state()->session.recent_commands, rt_quick_text(rows[chosen].label));
		rt_address_close();
		(void)rt_cmd_choose(command, via);
		return;
	}
	else perform(a, &rows[chosen]);
	rt_address_close();
}

// The text was typed or changed: the router takes it, and the answer comes back at once.
static void query(rt_address_state* a, dd_string text)
{
	const bool cued = a->open && dd_string_eq(rt_chrome_message(), cue_of(a));
	keep_text(a, text);
	++a->query_number;
	// An absolute path on Linux begins as a find does.
	if (untouched(a)) a->prefix = RT_PREFIX_FILE;
	else if (!is_mode(a->prefix)) a->prefix = rt_address_prefix_of(a->text, &(dd_string){0});
	if (cued) rt_chrome_set_message(cue_of(a));
	rt_flow_invalidate(RT_INVALID_TITLE);
	if (a->prefix == RT_PREFIX_HELP || a->prefix == RT_PREFIX_ENTRY) return;
	const dd_status status = rt_quick_query(a->prefix, query_rest(a), a->query_number);
	if (status != DD_OK) rt_chrome_set_message(dd_status_name(status));
}

// ---- The contract ------------------------------------------------------------------------------------------------------

// Ends the session; the box shows where the reader is again.
static void end_session(rt_address_state* a)
{
	a->open = false;
	// What the box was for goes with it; what a choice said stays.
	if (dd_string_eq(rt_chrome_message(), cue_of(a))) rt_chrome_set_message((dd_string){0});
	// The path is not left selected in a box that no longer has the keyboard.
	ui_line* line = &rt_state()->chrome.title.address.line;
	line->anchor = line->caret = line->len;
	line->selecting = 0;
	rt_flow_invalidate(RT_INVALID_TITLE);
}

void rt_address_close(void)
{
	rt_address_state* a = &rt_state()->address;
	if (!a->open) return;
	end_session(a);
	return_keyboard(a);
}

void rt_address_free(void)
{
	rt_address_state* a = &rt_state()->address;
	dd_arena_free(&a->query);
	a->base = dd_arena_save(&a->query);
	a->text = (dd_string){0};
	a->place = (dd_string){0};
	a->subject = (dd_string){0};
	a->placeholder = (dd_string){0};
	a->describe = (dd_string){0};
}

uint32_t rt_address_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	rt_address_state* a = &rt_state()->address;
	// The bar's view loses the keyboard with no session open too, which leaves nothing to do.
	if (e->type == UI_EV_FOCUS && e->in.value == 0 && !a->open) return UI_DEFAULT;
	ensure_arena(a);
	switch (e->type)
	{
	case UI_EV_FOCUS:
		if (e->in.value != 0)
		{
			if (!a->open) begin_place();
		}
		else if (a->open)
		{
			// The keyboard has gone where the reader put it, so it is not brought back.
			end_session(a);
			if (rt_state()->flow.focus == RT_FOCUS_ADDRESS) rt_state()->flow.focus = (rt_view_focus)a->return_focus;
		}
		return UI_DEFAULT;
	case UI_EV_CHANGE:
		if (e->item != 0) return UI_DONE; // a row, which its commit chooses
		query(a, e->in.text);
		return UI_DONE;
	case UI_Q_COMPLETIONS:
		if (!dd_string_eq(e->in.text, a->text)) query(a, e->in.text);
		answer_rows(a, reply);
		return UI_ANSWERED;
	case UI_EV_COMMIT:
		// The keyboard leaving the box commits it too: only a row pressed, Return or the agent chooses.
		if (e->item == 0)
		{
			if (e->via == UI_VIA_NONE || e->via == UI_VIA_POINTER || e->via == UI_VIA_TOUCH) return UI_DONE;
			if (!dd_string_eq(e->in.text, a->text)) query(a, e->in.text);
		}
		choose(a, e->item, e->via);
		return UI_DONE;
	case UI_EV_CANCEL: rt_address_close(); return UI_DONE;
	default: return UI_DEFAULT;
	}
}
