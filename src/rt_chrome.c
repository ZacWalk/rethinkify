// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The title bar and the status bar (app_bars.cpp) as two views: their constant definitions, the sync that
// writes their blocks from the state, the breadcrumbs' paths, the split ratios and the message line.

#include "rt_chrome.h"

#include "rt_address.h"
#include "rt_app.h"
#include "rt_changes.h"
#include "rt_cmd.h"
#include "rt_explore.h"
#include "rt_flow.h"
#include "rt_menu.h"
#include "rt_path.h"
#include "rt_queue.h"
#include "rt_ui.h"
#include "rt_updates.h"

#include "libdesktop/platform/image.h"
#include "libdesktop/sys/log.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

// clang-format off
static const ui_def title_def[] = {
	{.kind = UI_ROW, .children = 3, .id = RT_TITLE_BAR, .height = 48, .pad_x = 8, .gap = 12,
	 .state = offsetof(rt_title_view, bar), .flags = UI_CAPTION | UI_CHROME},
	{.kind = UI_PICTURE, .id = RT_TITLE_ICON, .state = offsetof(rt_title_view, icon), .width = 32, .height = 32,
	 .text = DD_STR("Rethinkify: Recent workspaces"), .flags = UI_NO_FOCUS | UI_TOOLTIP},
	{.kind = UI_ROW, .children = 3, .grow = 1, .gap = 8},
	{.kind = UI_ROW, .children = 5, .gap = 4},
	{.kind = UI_BUTTON, .id = RT_TITLE_NEW_VERSION, .state = offsetof(rt_title_view, new_version), .icon = RT_ICON_LIGHTBULB,
	 .width = 32, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_HELP_NEW_VERSION, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = RT_TITLE_BACK, .state = offsetof(rt_title_view, back), .icon = RT_ICON_BACK,
	 .width = 32, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_NAV_BACK, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_TITLE_FORWARD, .state = offsetof(rt_title_view, forward), .icon = RT_ICON_FORWARD,
	 .width = 32, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_NAV_FORWARD, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_TITLE_FOLDER, .state = offsetof(rt_title_view, folder), .buffer = offsetof(rt_title_view, folder_text),
	 .capacity = sizeof(((rt_title_view*)0)->folder_text), .icon = RT_ICON_OPEN_FOLDER, .group = RT_MENU_FOLDER, .style = UI_BUTTON_MENU,
	 .max_width = 144, .height = 36, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_TITLE_FOLDER_ICON, .state = offsetof(rt_title_view, folder_icon),
	 .text = DD_STR("Open Folder"), .icon = RT_ICON_OPEN_FOLDER, .group = RT_MENU_FOLDER, .style = UI_BUTTON_MENU,
	 .width = 36, .height = 36, .flags = UI_NO_FOCUS | UI_HIDDEN | UI_TOOLTIP | UI_BUTTON_ICON_ONLY},
	{.kind = UI_SWITCH, .children = 2, .id = RT_TITLE_ADDRESS_SWITCH, .grow = 1, .height = 36,
	 .state = offsetof(rt_title_view, address_switch)},
	// The column takes caption hits beyond the measured breadcrumbs, including the empty History bar.
	{.kind = UI_COLUMN, .children = 1, .state = offsetof(rt_title_view, crumb_area)},
	{.kind = UI_BREADCRUMB, .id = RT_TITLE_CRUMBS, .grow = 1, .align = UI_ALIGN_START,
	 .state = offsetof(rt_title_view, crumbs), .buffer = offsetof(rt_title_view, crumb_line),
	 .capacity = sizeof(((rt_title_view*)0)->crumb_line), .extra = offsetof(rt_title_view, crumb_items), .extra_capacity = sizeof(((rt_title_view*)0)->crumb_items),
	 .text = DD_STR("Address")},
	{.kind = UI_EDIT, .id = RT_TITLE_ADDRESS, .state = offsetof(rt_title_view, address), .buffer = offsetof(rt_title_view, address_text),
	 .capacity = sizeof(((rt_title_view*)0)->address_text), .extra = offsetof(rt_title_view, address_undo), .extra_capacity = sizeof(((rt_title_view*)0)->address_undo),
	 .text = DD_STR("Address"), .style = UI_EDIT_PATH},
	{.kind = UI_ROW, .children = 3, .gap = 4},
	{.kind = UI_TABS, .children = 2, .id = RT_TITLE_VIEW, .state = offsetof(rt_title_view, mode), .text = DD_STR("Show"),
	 .height = 32, .style = UI_TABS_SEGMENTED, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_TITLE_NAVIGATE, .text = DD_STR("Navigate")},
	{.kind = UI_LABEL, .id = RT_TITLE_HISTORY, .text = DD_STR("History")},
	{.kind = UI_BUTTON, .id = RT_TITLE_COMPACT_VIEW, .state = offsetof(rt_title_view, compact_view),
	 .width = 36, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_VIEW_HISTORY, .icon = RT_ICON_HISTORY,
	 .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS | UI_HIDDEN | UI_TOOLTIP | UI_BUTTON_ICON_ONLY},
	{.kind = UI_BUTTON, .id = RT_TITLE_MENU, .state = offsetof(rt_title_view, menu), .width = 36, .height = 36,
	 .text = DD_STR("Settings and more"), .icon = RT_ICON_MORE, .group = RT_MENU_MAIN,
	 .style = UI_BUTTON_MENU, .flags = UI_NO_FOCUS | UI_TOOLTIP | UI_BUTTON_ICON_ONLY},
	{.kind = UI_ROW, .children = 3, .gap = 2},
	{.kind = UI_BUTTON, .id = RT_TITLE_MINIMISE, .state = offsetof(rt_title_view, minimise), .icon = RT_ICON_MINIMIZE,
	 .width = 40, .height = 36, .command = UI_CMD_MINIMISE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_TITLE_MAXIMISE, .state = offsetof(rt_title_view, maximise), .icon = RT_ICON_MAXIMIZE,
	 .width = 40, .height = 36, .command = UI_CMD_MAXIMISE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS,
	 .restore_icon = RT_ICON_RESTORE},
	{.kind = UI_BUTTON, .id = RT_TITLE_CLOSE, .state = offsetof(rt_title_view, close), .icon = RT_ICON_CLOSE,
	 .width = 40, .height = 36, .command = UI_CMD_CLOSE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
};

static const ui_def status_def[] = {
	{.kind = UI_ROW, .children = 5, .id = RT_STATUS_BAR, .height = 36, .pad_x = 12, .gap = 8,
	 .state = offsetof(rt_status_view, bar), .flags = UI_CHROME},
	{.kind = UI_LABEL, .id = RT_STATUS_REPOSITORY, .state = offsetof(rt_status_view, repository), .buffer = offsetof(rt_status_view, repository_text),
	 .capacity = sizeof(((rt_status_view*)0)->repository_text), .max_width = 268, .style = UI_TEXT_MUTED, .flags = UI_HIDDEN},
	{.kind = UI_LABEL, .id = RT_STATUS_MESSAGE, .grow = 1, .state = offsetof(rt_status_view, message), .buffer = offsetof(rt_status_view, message_text),
	 .capacity = sizeof(((rt_status_view*)0)->message_text), .style = UI_TEXT_MUTED},
	{.kind = UI_ROW, .children = 4, .gap = 2},
	{.kind = UI_BUTTON, .id = RT_STATUS_CURSOR, .state = offsetof(rt_status_view, cursor), .buffer = offsetof(rt_status_view, cursor_text),
	 .capacity = sizeof(((rt_status_view*)0)->cursor_text), .command = RT_CMD_ID_BASE + RT_CMD_NAV_GO_TO_LINE, .style = UI_BUTTON_FLAT,
	 .height = 24, .max_width = 172, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_WRAP, .state = offsetof(rt_status_view, wrap), .text = DD_STR("Wrap"),
	 .height = 24, .command = RT_CMD_ID_BASE + RT_CMD_VIEW_WORD_WRAP, .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS},
	{.kind = UI_ROW, .children = 3, .id = RT_STATUS_LAYOUTS, .state = offsetof(rt_status_view, layouts), .gap = 2, .flags = UI_HIDDEN},
	{.kind = UI_BUTTON, .id = RT_STATUS_MARKERS, .state = offsetof(rt_status_view, markers), .text = DD_STR("Markers"),
	 .height = 24, .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_INLINE, .state = offsetof(rt_status_view, inline_diff), .text = DD_STR("Inline"),
	 .height = 24, .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_SIDE_BY_SIDE, .state = offsetof(rt_status_view, side_by_side), .text = DD_STR("Side by side"),
	 .height = 24, .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_ZOOM, .state = offsetof(rt_status_view, zoom), .buffer = offsetof(rt_status_view, zoom_text),
	 .capacity = sizeof(((rt_status_view*)0)->zoom_text), .height = 24, .group = RT_MENU_ZOOM, .style = UI_BUTTON_MENU,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_ROW, .children = 2, .id = RT_STATUS_MODES, .state = offsetof(rt_status_view, modes), .gap = 2},
	{.kind = UI_BUTTON, .id = RT_STATUS_NAVIGATE, .state = offsetof(rt_status_view, navigate), .text = DD_STR("Navigate"),
	 .height = 24, .icon = RT_ICON_NAVIGATE, .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_EDIT, .state = offsetof(rt_status_view, edit), .text = DD_STR("Edit"),
	 .height = 24, .icon = RT_ICON_EDIT, .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_COMPACT_MODE, .state = offsetof(rt_status_view, compact_mode),
	 .width = 32, .height = 24, .command = RT_CMD_ID_BASE + RT_CMD_VIEW_NAVIGATE_MODE, .icon = RT_ICON_NAVIGATE,
	 .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS | UI_HIDDEN | UI_TOOLTIP | UI_BUTTON_ICON_ONLY},
};
// clang-format on

void rt_bar_fit(ui_view* view, float reserved, const rt_bar_part* parts, size_t count)
{
	float needed = reserved;
	for (size_t i = 0; i < count; ++i)
	{
		if (parts[i].available) needed += (float)parts[i].width;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const rt_bar_part* part = &parts[i];
		const bool compact = part->available && needed > view->bounds.width;
		if (compact) needed -= (float)(part->width - part->compact_width);
		ui_show(view, part->full, part->available && !compact);
		if (part->compact != 0) ui_show(view, part->compact, compact);
	}
}

// Copies text into a buffer of cap bytes, cut to fit, ending in a zero.
static void put_text(char* out, size_t cap, dd_string text)
{
	const size_t n = text.len < cap - 1 ? text.len : cap - 1;
	if (n > 0) memcpy(out, text.p, n);
	out[n] = '\0';
}

// The message line's text, which the status bar shows.
static dd_string message_text(void)
{
	const rt_chrome_state* chrome = &rt_state()->chrome;
	return dd_string_make((const uint8_t*)chrome->message, chrome->message_length);
}

// The innermost symbol of the document that holds its caret's line, from the C/C++ index (app_bars.cpp
// active_symbol_at_caret). None while the changes are shown, and for a document the index does not know.
static bool symbol_at_caret(rt_doc* doc, dd_string* name)
{
	uint32_t file = 0;
	rt_symbol symbol;
	const dd_string path = doc != NULL ? rt_doc_path(doc) : (dd_string){0};
	if (path.len == 0 || rt_changes_shown() || !rt_index_find_file(path, &file)) return false;
	const txt_location at = txt_buffer_cursor(rt_doc_buffer(doc));
	if (!rt_index_enclosing(file, (uint32_t)at.y, &symbol)) return false;
	*name = rt_index_name(symbol.name);
	return name->len > 0;
}

// Appends a part of the breadcrumbs: its label, and where the path it names ends in the copy the state keeps.
static void add_crumb(rt_chrome_state* chrome, dd_string label, size_t end, uint32_t icon)
{
	const size_t at = chrome->crumb_count;
	if (at >= RT_CHROME_CRUMBS) return;
	ui_crumb_item* item = &chrome->title.crumb_items[at];
	memset(item, 0, sizeof *item);
	item->key = (uint64_t)at + 1;
	item->icon = icon;
	item->flags = UI_CRUMB_DIVIDER;
	put_text(item->text, sizeof item->text, label);
	chrome->crumb_end[at] = end;
	chrome->crumb_count = at + 1;
}

// The folders and the file below from, each a part: the text of the path after from, split at its separators.
static void add_parts(rt_chrome_state* chrome, dd_string path, size_t from)
{
	size_t start = from;
	while (start < path.len)
	{
		size_t end = start;
		while (end < path.len && !rt_path_is_separator(path.p[end])) ++end;
		if (end > start) add_crumb(chrome, dd_string_make(path.p + start, end - start), end, 0);
		start = end + 1;
	}
}

// The breadcrumbs (app_bars.cpp update_breadcrumbs): the workspace's name and the folders below it down to the document,
// or, for a document outside the workspace, its top folder and the folders below that; then the symbol at the caret.
static void sync_crumbs(rt_chrome_state* chrome)
{
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	const dd_string root = rt_flow_root();
	const dd_string folder = rt_state()->flow.changes_folder;
	if (folder.len != 0) doc = NULL;
	const dd_string path = doc != NULL ? rt_doc_path(doc) : folder;
	const dd_string source = path.len > 0 ? path : root;
	chrome->crumb_count = 0;
	chrome->crumb_path_length = source.len < RT_CHROME_PATH ? source.len : RT_CHROME_PATH;
	if (chrome->crumb_path_length > 0) memcpy(chrome->crumb_path, source.p, chrome->crumb_path_length);
	const dd_string text = dd_string_make((const uint8_t*)chrome->crumb_path, chrome->crumb_path_length);

	if (root.len > 0 && (path.len == 0 || rt_path_contains(root, path)))
	{
		const dd_string name = rt_path_leaf(root);
		add_crumb(chrome, name.len > 0 ? name : root, root.len, RT_ICON_FOLDER);
		if (path.len > 0) add_parts(chrome, text, root.len);
	}
	else if (path.len > 0)
	{
		size_t first = 0;
		while (first < text.len && !rt_path_is_separator(text.p[first])) ++first;
		const size_t top = first < text.len ? first + 1 : text.len;
		add_crumb(chrome, dd_string_make(text.p, first), top, RT_ICON_FOLDER);
		add_parts(chrome, text, top);
	}

	dd_string symbol = {0};
	chrome->crumb_symbol = doc != NULL && symbol_at_caret(doc, &symbol);
	if (chrome->crumb_symbol) add_crumb(chrome, symbol, text.len, RT_ICON_SYMBOL);
	chrome->crumb_document = doc != NULL && path.len > 0;
	chrome->title.crumbs.count = (uint32_t)chrome->crumb_count;
}

// A part of the breadcrumbs pressed opens its folder in the address box. The document's own part and the symbol's open
// the symbols instead (app_bars.cpp breadcrumb_pressed).
static void crumb_pressed(size_t index)
{
	const rt_chrome_state* chrome = &rt_state()->chrome;
	if (index >= chrome->crumb_count) return;
	const size_t end = chrome->crumb_end[index];
	if (chrome->crumb_document && end == chrome->crumb_path_length)
	{
		rt_address_open(RT_PREFIX_SYMBOL);
	}
	else
	{
		rt_address_open_folder(dd_string_make((const uint8_t*)chrome->crumb_path, end));
	}
}

static void sync_repository(rt_status_view* v, rt_doc* doc)
{
	v->repository_text[0] = '\0';
	if (doc == NULL || rt_doc_path(doc).len == 0) return;
	const uint32_t index = rt_workspace_repo_index_of(rt_doc_path(doc));
	rt_repo repo;
	if (index == RT_WORKSPACE_NO_REPO || !rt_workspace_repo_at(index, &repo) || !repo.git) return;
	rt_repo_status status = {0};
	(void)rt_workspace_repo_status(index, &status);
	const dd_string detail = status.known ? status.branch : status.error;
	if (detail.len == 0) put_text(v->repository_text, sizeof v->repository_text, repo.name);
	else
		(void)snprintf(v->repository_text, sizeof v->repository_text, "%.*s  \xC2\xB7  %.*s", (int)repo.name.len,
		               repo.name.p, (int)detail.len, detail.p);
}

static void init_view(ui_view* view, const ui_def* def, uint32_t count, uint32_t size, const char* name)
{
	view->def = def;
	view->count = count;
	view->size = size;
	view->name = dd_string_cstr(name);
}

void rt_chrome_init(void)
{
	rt_chrome_state* chrome = &rt_state()->chrome;
	init_view(&chrome->title.view, title_def, (uint32_t)(sizeof title_def / sizeof title_def[0]),
	          (uint32_t)sizeof chrome->title, "title");
	init_view(&chrome->status.view, status_def, (uint32_t)(sizeof status_def / sizeof status_def[0]),
	          (uint32_t)sizeof chrome->status, "status");
}

static void fit_title(rt_title_view* v)
{
	const bool history = rt_state()->timeline.shown;
	const float address = rt_state()->address.open ? 260.0f : history ? 0.0f : 200.0f;
	const float caption = (pf_capabilities() & PF_CAP_DRAWN_CAPTION) != 0 ? 124.0f : 0.0f;
	// Padding, logo, gaps, main menu and (outside History) Back never compete with the input.
	const float fixed = 16 + 32 + 24 + 16 + 36 + caption + (history ? 0.0f : 36.0f);
	// Even below the normal minimum, leave a typing area. Open Folder and History also live in the main menu.
	const float room = v->view.bounds.width - fixed - (rt_state()->address.open ? 80.0f : 0.0f);
	const rt_bar_part parts[] = {
		{RT_TITLE_FOLDER, RT_TITLE_FOLDER_ICON, 144, 36, room >= 36},
		{RT_TITLE_NEW_VERSION, 0, 36, 0, rt_updates_available_version().len > 0},
		{RT_TITLE_FORWARD, 0, 36, 0, !history},
		{RT_TITLE_VIEW, RT_TITLE_COMPACT_VIEW, 192, 40, room >= 36 + 40},
	};
	ui_show(&v->view, RT_TITLE_BACK, !history);
	ui_show(&v->view, RT_TITLE_CRUMBS, !history && v->crumbs.count != 0);
	rt_bar_fit(&v->view, fixed + address, parts, sizeof parts / sizeof parts[0]);
}

void rt_chrome_sync_title(void)
{
	rt_chrome_state* chrome = &rt_state()->chrome;
	rt_title_view* v = &chrome->title;
	const dd_string root = rt_flow_root();
	dd_string name = root.len > 0 ? rt_path_leaf(root) : (dd_string){0};
	if (name.len == 0) name = root.len > 0 ? root : dd_string_cstr("Open Folder");
	put_text(v->folder_text, sizeof v->folder_text, name);
	const bool history = rt_state()->timeline.shown;
	v->mode.selected = history ? RT_TITLE_HISTORY : RT_TITLE_NAVIGATE;
	v->compact_view.checked = history ? 1u : 0u;
	sync_crumbs(chrome);
	v->address_switch.shown = rt_state()->address.open ? 1u : 0u;
	if (!ui_view_shown(&v->view)) return;
	fit_title(v);
	ui_update(&v->view, 0);
}

void rt_chrome_sync_status(void)
{
	rt_status_view* v = &rt_state()->chrome.status;
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (rt_state()->flow.changes_folder.len != 0) doc = NULL;
	const rt_view_content content = rt_state()->flow.mode.content;
	const bool history = rt_state()->timeline.shown;
	const bool explore = rt_explore_shown() || history;
	const bool changes = rt_changes_shown();
	const bool document_controls = doc != NULL && !explore && content != RT_VIEW_HEX;
	const bool editing_text = document_controls && !changes && content == RT_VIEW_EDIT_TEXT;
	sync_repository(v, explore ? NULL : doc);
	const dd_string hover = rt_docview_hover_text();
	put_text(v->message_text, sizeof v->message_text, hover.len == 0 ? message_text() : hover);
	if (history) put_text(v->message_text, sizeof v->message_text, dd_string_cstr(rt_state()->timeline.message));
	if (doc != NULL)
	{
		const txt_location at = txt_buffer_cursor(rt_doc_buffer(doc));
		(void)snprintf(v->cursor_text, sizeof v->cursor_text, "Ln %d, Col %d", (int)at.y + 1, (int)at.x + 1);
	}
	const int32_t zoom = rt_flow_zoom_percent(RT_ZOOM_TEXT);
	(void)snprintf(v->zoom_text, sizeof v->zoom_text, "%d%%", (int)zoom);
	const bool navigating = rt_state()->settings.navigate;
	v->navigate.checked = (uint8_t)(navigating ? 1u : 0u);
	v->edit.checked = (uint8_t)(navigating ? 0u : 1u);
	v->compact_mode.icon = navigating ? RT_ICON_NAVIGATE : RT_ICON_EDIT;
	v->compact_mode.checked = v->navigate.checked;
	const bool markers = rt_state()->settings.diff_markers && !changes;
	v->markers.checked = markers ? 1u : 0u;
	v->inline_diff.checked = !markers && rt_state()->settings.inline_diff ? 1u : 0u;
	v->side_by_side.checked = !markers && !rt_state()->settings.inline_diff ? 1u : 0u;
	if (!ui_view_shown(&v->view)) return;
	const bool layouts = navigating && !explore &&
	                     (changes || (document_controls && (rt_changes_can_show_git(rt_doc_path(doc)) ||
	                                                        txt_buffer_is_modified(rt_doc_buffer(doc)))));
	const rt_bar_part parts[] = {
		{RT_STATUS_REPOSITORY, 0, 276, 0, v->repository_text[0] != '\0'},
		{RT_STATUS_ZOOM, 0, 88, 0, !explore && zoom != 100},
		{RT_STATUS_WRAP, 0, 68, 0, editing_text},
		{RT_STATUS_CURSOR, 0, 174, 0, editing_text},
		{RT_STATUS_MODES, RT_STATUS_COMPACT_MODE, 200, 32, document_controls},
		{RT_STATUS_LAYOUTS, 0, 272, 0, layouts},
	};
	rt_bar_fit(&v->view, 24 + 16 + (v->message_text[0] != '\0' ? 200.0f : 0.0f), parts, sizeof parts / sizeof parts[0]);
	ui_update(&v->view, 0);
}

static void load_title_icon(rt_title_view* title)
{
	draw_textures* textures = pf_textures();
	if (textures == NULL) return;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	dd_pack pack = dd_pack_alloc(rt_alloc());
	const pf_image_block* image = NULL;
	dd_status status = pf_image_app_icon(&pack, &scratch, &image);
	if (status == DD_OK)
	{
		const dd_image_view pixels = pf_image_view(image);
		status = draw_textures_put(textures, pixels, &title->icon.texture);
		title->icon.size = (ld_size){pixels.width, pixels.height};
		rt_block_free(&image->header);
	}
	dd_arena_free(&scratch);
	if (status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("title icon"), dd_status_name(status));
	}
}

uint32_t rt_chrome_title_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	rt_title_view* title = &rt_state()->chrome.title;
	if (e->type == UI_EV_OPENED) load_title_icon(title);
	if (e->type == UI_EV_PRESS && e->id == RT_TITLE_ICON)
	{
		(void)ui_menu_show(view, RT_MENU_FOLDER, 0, 0, (ld_pointf){8.0f, view->bounds.height});
		return UI_DONE;
	}
	if (e->type == UI_EV_RESIZED) fit_title(title);
	if (e->type == UI_EV_CLOSED && title->icon.texture.generation != 0)
	{
		draw_textures* textures = pf_textures();
		if (textures != NULL) draw_textures_remove(textures, title->icon.texture);
		title->icon.texture = (draw_texture_ref){0};
	}
	if (e->type == UI_EV_SELECT && e->id == RT_TITLE_VIEW)
	{
		rt_history_show(e->in.value == RT_TITLE_HISTORY);
		return UI_DONE;
	}
	if (e->id == RT_TITLE_ADDRESS || e->id == RT_TITLE_CRUMBS)
	{
		if (e->type == UI_EV_SELECT && e->id == RT_TITLE_CRUMBS)
		{
			crumb_pressed((size_t)(e->item > 0 ? e->item - 1 : 0));
			return UI_DONE;
		}
		const uint32_t heard = rt_address_event(view, e, reply);
		if (heard != UI_DEFAULT) return heard;
	}
	return rt_ui_common(view, e, reply);
}

uint32_t rt_chrome_status_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	if (e->type == UI_EV_RESIZED) rt_chrome_sync_status();
	if (e->type == UI_EV_TOGGLE || e->type == UI_EV_PRESS)
	{
		if (e->id == RT_STATUS_MARKERS || e->id == RT_STATUS_INLINE || e->id == RT_STATUS_SIDE_BY_SIDE)
		{
			if (e->id != RT_STATUS_MARKERS) rt_state()->settings.inline_diff = e->id == RT_STATUS_INLINE;
			rt_changes_set_markers(e->id == RT_STATUS_MARKERS);
			return UI_DONE;
		}
		if (e->id == RT_STATUS_NAVIGATE)
		{
			rt_flow_set_navigating(true);
			return UI_DONE;
		}
		if (e->id == RT_STATUS_EDIT)
		{
			rt_flow_set_navigating(false);
			return UI_DONE;
		}
	}
	return rt_ui_common(view, e, reply);
}

// The ratio the settings keep to, from 0.05 to 0.95 (Splitter/PanelRatio and Splitter/ReviewRatio).
static double clamped_ratio(double ratio)
{
	if (ratio < 0.05) return 0.05;
	if (ratio > 0.95) return 0.95;
	return ratio;
}

double rt_chrome_split_ratio(bool review)
{
	return clamped_ratio(review ? rt_state()->settings.review_ratio : rt_state()->settings.panel_ratio);
}

void rt_chrome_set_split_ratio(bool review, double ratio)
{
	if (review)
	{
		rt_state()->settings.review_ratio = clamped_ratio(ratio);
	}
	else
	{
		rt_state()->settings.panel_ratio = clamped_ratio(ratio);
	}
}

void rt_chrome_set_message(dd_string text)
{
	rt_chrome_state* chrome = &rt_state()->chrome;
	const size_t length = text.len < sizeof chrome->message ? text.len : sizeof chrome->message;
	if (length > 0) memcpy(chrome->message, text.p, length);
	chrome->message_length = length;
	rt_flow_invalidate(RT_INVALID_STATUS);
}

dd_string rt_chrome_message(void)
{
	return message_text();
}
