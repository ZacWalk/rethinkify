// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. The title bar and the status bar (app_bars.cpp) as two views: their constant definitions, the sync that
// writes their blocks from the state, the address box's path, the split ratios and the message line.

#include "rt_chrome.h"

#include "rt_address.h"
#include "rt_app.h"
#include "rt_changes.h"
#include "rt_cmd.h"
#include "rt_docview.h"
#include "rt_flow.h"
#include "rt_menu.h"
#include "rt_path.h"
#include "rt_queue.h"
#include "rt_ui.h"
#include "rt_updates.h"

#include "libdesktop/draw/text.h"
#include "libdesktop/platform/image.h"
#include "libdesktop/sys/log.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

// clang-format off
static const ui_def title_def[] = {
	{.kind = UI_ROW, .children = 4, .id = RT_TITLE_BAR, .height = 48, .pad_x = 8, .gap = 8,
	 .state = offsetof(rt_title_view, bar), .flags = UI_CAPTION | UI_CHROME},
	{.kind = UI_PICTURE, .id = RT_TITLE_ICON, .state = offsetof(rt_title_view, icon), .width = 32, .height = 32,
	 .text = DD_STR("Rethinkify: Recent workspaces"), .flags = UI_NO_FOCUS | UI_TOOLTIP},
	// The padding is bar that no control covers: it drags the window however narrow the window is.
	{.kind = UI_COLUMN, .children = 1, .grow = 1, .pad_x = 32},
	{.kind = UI_ROW, .children = 6, .gap = 4, .align = UI_ALIGN_CENTRE},
	{.kind = UI_BUTTON, .id = RT_TITLE_NEW_VERSION, .state = offsetof(rt_title_view, new_version), .icon = RT_ICON_LIGHTBULB,
	 .width = 32, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_HELP_NEW_VERSION, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = RT_TITLE_BACK, .state = offsetof(rt_title_view, back), .icon = RT_ICON_BACK,
	 .width = 32, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_NAV_BACK, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_TITLE_FORWARD, .state = offsetof(rt_title_view, forward), .icon = RT_ICON_FORWARD,
	 .width = 32, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_NAV_FORWARD, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_TITLE_UP, .state = offsetof(rt_title_view, up), .icon = RT_ICON_PREVIOUS,
	 .width = 32, .height = 36, .command = RT_CMD_ID_BASE + RT_CMD_NAV_PARENT, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_EDIT, .id = RT_TITLE_ADDRESS, .width = 420, .height = 36, .grow = 1, .state = offsetof(rt_title_view, address),
	 .buffer = offsetof(rt_title_view, address_text), .capacity = sizeof(((rt_title_view*)0)->address_text),
	 .extra = offsetof(rt_title_view, address_undo), .extra_capacity = sizeof(((rt_title_view*)0)->address_undo),
	 .text = DD_STR("Type to search"), .style = UI_EDIT_PICK},
	{.kind = UI_ROW, .children = 3, .id = RT_TITLE_CHANGED_GROUP, .gap = 4, .state = offsetof(rt_title_view, changed_group)},
	// Not icon-only buttons, which have no ground until the pointer is on them: at this width the label gives way to the
	// arrow, and the ground and border say that it can be pressed.
	{.kind = UI_BUTTON, .id = RT_TITLE_PREVIOUS_CHANGED, .width = 32, .height = 32, .state = offsetof(rt_title_view, previous_changed),
	 .icon = RT_ICON_CHEVRON_LEFT, .command = RT_CMD_ID_BASE + RT_CMD_GIT_PREVIOUS_CHANGE, .style = UI_BUTTON_PUSH,
	 .flags = UI_NO_FOCUS | UI_TOOLTIP},
	{.kind = UI_LABEL, .id = RT_TITLE_CHANGED, .state = offsetof(rt_title_view, changed), .buffer = offsetof(rt_title_view, changed_text),
	 .capacity = sizeof(((rt_title_view*)0)->changed_text)},
	{.kind = UI_BUTTON, .id = RT_TITLE_NEXT_CHANGED, .width = 32, .height = 32, .state = offsetof(rt_title_view, next_changed),
	 .icon = RT_ICON_CHEVRON_RIGHT, .command = RT_CMD_ID_BASE + RT_CMD_GIT_NEXT_CHANGE, .style = UI_BUTTON_PUSH,
	 .flags = UI_NO_FOCUS | UI_TOOLTIP},
	{.kind = UI_ROW, .children = 3, .gap = 4},
	{.kind = UI_TABS, .children = 2, .id = RT_TITLE_VIEW, .state = offsetof(rt_title_view, mode), .text = DD_STR("Show"),
	 .height = 32, .style = UI_TABS_SEGMENTED, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_TITLE_CODE, .text = DD_STR("Code")},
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
	{.kind = UI_ROW, .children = 6, .id = RT_STATUS_BAR, .height = 36, .pad_x = 12, .gap = 8,
	 .state = offsetof(rt_status_view, bar), .flags = UI_CHROME},
	{.kind = UI_BUTTON, .id = RT_STATUS_FOLDER, .height = 24, .max_width = 200, .state = offsetof(rt_status_view, folder),
	 .buffer = offsetof(rt_status_view, folder_text), .capacity = sizeof(((rt_status_view*)0)->folder_text),
	 .icon = RT_ICON_OPEN_FOLDER, .group = RT_MENU_FOLDER, .style = UI_BUTTON_MENU, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_STATUS_REPOSITORY, .state = offsetof(rt_status_view, repository), .buffer = offsetof(rt_status_view, repository_text),
	 .capacity = sizeof(((rt_status_view*)0)->repository_text), .max_width = 268, .style = UI_TEXT_MUTED, .flags = UI_HIDDEN},
	{.kind = UI_LABEL, .id = RT_STATUS_MESSAGE, .grow = 1, .state = offsetof(rt_status_view, message), .buffer = offsetof(rt_status_view, message_text),
	 .capacity = sizeof(((rt_status_view*)0)->message_text), .style = UI_TEXT_MUTED},
	{.kind = UI_ROW, .children = 3, .gap = 2},
	{.kind = UI_BUTTON, .id = RT_STATUS_CURSOR, .state = offsetof(rt_status_view, cursor), .buffer = offsetof(rt_status_view, cursor_text),
	 .capacity = sizeof(((rt_status_view*)0)->cursor_text), .command = RT_CMD_ID_BASE + RT_CMD_NAV_GO_TO_LINE, .style = UI_BUTTON_FLAT,
	 .height = 24, .max_width = 172, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_CHANGES, .state = offsetof(rt_status_view, changes), .buffer = offsetof(rt_status_view, changes_text),
	 .capacity = sizeof(((rt_status_view*)0)->changes_text), .height = 24, .max_width = 218, .group = RT_MENU_CHANGES, .style = UI_BUTTON_MENU,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = RT_STATUS_ZOOM, .state = offsetof(rt_status_view, zoom), .buffer = offsetof(rt_status_view, zoom_text),
	 .capacity = sizeof(((rt_status_view*)0)->zoom_text), .height = 24, .group = RT_MENU_ZOOM, .style = UI_BUTTON_MENU,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_ROW, .children = 2, .id = RT_STATUS_MODES, .state = offsetof(rt_status_view, modes), .gap = 2},
	{.kind = UI_BUTTON, .id = RT_STATUS_READ, .state = offsetof(rt_status_view, read), .text = DD_STR("Read"),
	 .height = 24, .icon = RT_ICON_NAVIGATE, .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_EDIT, .state = offsetof(rt_status_view, edit), .text = DD_STR("Edit"),
	 .height = 24, .icon = RT_ICON_EDIT, .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_STATUS_COMPACT_MODE, .state = offsetof(rt_status_view, compact_mode),
	 .width = 32, .height = 24, .command = RT_CMD_ID_BASE + RT_CMD_VIEW_READ_MODE, .icon = RT_ICON_NAVIGATE,
	 .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS | UI_HIDDEN | UI_TOOLTIP | UI_BUTTON_ICON_ONLY},
};
// clang-format on

float rt_bar_fit(ui_view* view, float reserved, const rt_bar_part* parts, size_t count)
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
	return needed;
}

// Copies text into a buffer of cap bytes, cut to fit, ending in a zero.
static void put_text(char* out, size_t cap, dd_string text)
{
	if (cap == 0) return;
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

dd_string rt_chrome_place(char* out, size_t cap)
{
	if (cap == 0) return (dd_string){0};
	const dd_string root = rt_flow_root();
	dd_string path = rt_state()->flow.changes_folder;
	if (path.len == 0) path = rt_changes_file_shown();
	if (path.len == 0) path = root;
	if (root.len > 0 && (rt_path_compare(root, path) == 0 || rt_path_contains(root, path)))
	{
		const dd_string leaf = rt_path_leaf(root);
		const size_t from = leaf.len > 0 ? (size_t)(leaf.p - root.p) : 0;
		path = dd_string_make(path.p + from, path.len - from);
	}
	if (path.len >= cap)
	{
		// The end of a path says the most.
		size_t start = path.len - (cap - 1);
		while (start < path.len && (path.p[start] & 0xC0) == 0x80) ++start;
		path = dd_string_make(path.p + start, path.len - start);
	}
	put_text(out, cap, path);
	return dd_string_make((const uint8_t*)out, path.len);
}

// The workspace folder's name, as the status bar's button shows it: the whole path for a drive or a share.
static dd_string folder_name(void)
{
	const dd_string root = rt_flow_root();
	const dd_string leaf = root.len > 0 ? rt_path_leaf(root) : (dd_string){0};
	return leaf.len > 0 ? leaf : root;
}

static void sync_repository(rt_status_view* v, dd_string path)
{
	v->repository_text[0] = '\0';
	if (path.len == 0) return;
	const uint32_t index = rt_workspace_repo_index_of(path);
	rt_repo repo;
	if (index == RT_WORKSPACE_NO_REPO || !rt_workspace_repo_at(index, &repo) || !repo.git) return;
	rt_repo_status status = {0};
	(void)rt_workspace_repo_status(index, &status);
	const dd_string detail = status.known ? status.branch : status.error;
	// The folder button beside it has already said the name.
	if (detail.len > 0 && dd_string_eq(repo.name, folder_name()))
	{
		put_text(v->repository_text, sizeof v->repository_text, detail);
		return;
	}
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

enum
{
	ADDRESS_WIDTH = 420, // the address box's, in title_def
	ADDRESS_MIN = 100,   // what the box keeps while the rest of the bar gives way
	ADDRESS_PAD = 24,    // the box's edges and padding beside its text
	TITLE_WIDE = 1000,   // a title bar this wide says "12 of 157", a narrower one "12/157"
};

static float text_width(dd_string text)
{
	const float guess = (float)text.len * 7.0f;
	draw_text_cache* cache = pf_text_cache();
	if (cache == NULL) return guess;
	draw_font_desc desc;
	draw_font font = 0;
	ld_size size = {0, 0};
	memset(&desc, 0, sizeof desc);
	desc.family = dd_string_cstr("sans-serif");
	desc.size = 14.0f;
	desc.weight = 400;
	if (draw_font_make(cache, &desc, &font) != DD_OK ||
	    draw_text_measure(cache, font, DRAW_TEXT_SINGLE_LINE, text, INT32_MAX, 0, &size) != DD_OK)
		return guess;
	return (float)size.width;
}

// Shows where the reader is in the closed box. A path wider than the room loses its first folders, never the file's name.
static void show_place(rt_title_view* v, float room)
{
	if (rt_state()->address.open) return;
	char buffer[RT_CHROME_ADDRESS];
	char shown[RT_CHROME_ADDRESS];
	// History's panes say which commit and file they show, so its box is empty and says what it is for.
	dd_string text = rt_state()->timeline.shown ? (dd_string){0} : rt_chrome_place(buffer, sizeof buffer);
	dd_string rest = text;
	while (text_width(text) > room)
	{
		size_t next = 1;
		while (next < rest.len && !rt_path_is_separator(rest.p[next])) ++next;
		if (next >= rest.len) break;
		rest = dd_string_make(rest.p + next, rest.len - next);
		const int n = snprintf(shown, sizeof shown, "\xE2\x80\xA6%.*s", (int)rest.len, (const char*)rest.p);
		if (n < 0 || (size_t)n >= sizeof shown) break;
		text = dd_string_make((const uint8_t*)shown, (size_t)n);
	}
	if (!dd_string_eq(text, dd_string_cstr(v->address_text))) (void)ui_set_text(&v->view, RT_TITLE_ADDRESS, text);
}

static void fit_title(rt_title_view* v)
{
	const bool code = !rt_state()->timeline.shown;
	const float width = v->view.bounds.width;
	const float caption = (pf_capabilities() & PF_CAP_DRAWN_CAPTION) != 0 ? 124.0f : 0.0f;
	// The padding, the logo, the gaps, the bar that drags the window and the menu.
	const float fixed = 16 + 32 + 24 + 64 + 36 + caption;
	// In the narrowest window History keeps its switch back to Code, and has no box.
	const bool box = code || rt_state()->address.open || width - fixed >= 40.0f + (float)ADDRESS_MIN;
	const float address = box ? (float)ADDRESS_MIN : 0.0f;
	size_t at = 0;
	size_t count = 0;
	if (code) rt_queue_changed_position(&at, &count);
	else rt_history_position(&at, &count);
	const bool wide = width >= (float)TITLE_WIDE;
	if (at > 0) (void)snprintf(v->changed_text, sizeof v->changed_text, wide ? "%zu of %zu" : "%zu/%zu", at, count);
	else if (count > 0) (void)snprintf(v->changed_text, sizeof v->changed_text, wide ? "%zu changed" : "%zu", count);
	else if (code ? rt_state()->review.block == NULL : rt_state()->timeline.running != RT_HISTORY_IDLE)
		put_text(v->changed_text, sizeof v->changed_text, dd_string_cstr("\xE2\x80\xA6"));
	else put_text(v->changed_text, sizeof v->changed_text, dd_string_cstr(wide ? "No changes" : "0"));
	// In the order they give way: all of these are in the menus or on the keyboard too.
	const rt_bar_part parts[] = {
		{RT_TITLE_NEW_VERSION, 0, 36, 0, rt_updates_available_version().len > 0},
		{RT_TITLE_VIEW, RT_TITLE_COMPACT_VIEW, 192, 40, width - fixed >= 40.0f + address},
		{RT_TITLE_FORWARD, 0, 36, 0, code},
		{RT_TITLE_CHANGED_GROUP, 0, 80 + (int)text_width(dd_string_cstr(v->changed_text)), 0, rt_cmd_any_git_repo()},
		{RT_TITLE_UP, 0, 36, 0, code},
		{RT_TITLE_BACK, 0, 36, 0, code},
	};
	const float needed = rt_bar_fit(&v->view, fixed + address, parts, sizeof parts / sizeof parts[0]);
	const float room = width - (needed - address);
	ui_show(&v->view, RT_TITLE_ADDRESS, box);
	show_place(v, (room < (float)ADDRESS_WIDTH ? room : (float)ADDRESS_WIDTH) - (float)ADDRESS_PAD);
}

void rt_chrome_sync_title(void)
{
	rt_title_view* v = &rt_state()->chrome.title;
	const bool history = rt_state()->timeline.shown;
	v->mode.selected = history ? RT_TITLE_HISTORY : RT_TITLE_CODE;
	v->compact_view.checked = history ? 1u : 0u;
	if (!ui_view_shown(&v->view)) return;
	fit_title(v);
	ui_update(&v->view, 0);
}

static float width_up_to(float width, float most)
{
	return width < most ? width : most;
}

void rt_chrome_sync_status(void)
{
	rt_status_view* v = &rt_state()->chrome.status;
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	const bool folder_changes = rt_state()->flow.changes_folder.len != 0;
	const dd_string shown = folder_changes ? (dd_string){0} : rt_changes_file_shown();
	// A deleted file Changes shows leaves the last document open behind it
	if (doc != NULL && (folder_changes || rt_path_compare(shown, rt_doc_path(doc)) != 0)) doc = NULL;
	const rt_view_content content = rt_state()->flow.mode.content;
	const bool history = rt_state()->timeline.shown;
	const bool changes = rt_changes_shown();
	const bool document_controls = doc != NULL && !history && content != RT_VIEW_HEX;
	const bool editing_text = document_controls && !changes && content == RT_VIEW_EDIT_TEXT;
	const dd_string folder = folder_name();
	put_text(v->folder_text, sizeof v->folder_text, folder.len > 0 ? folder : dd_string_cstr("Open Folder"));
	sync_repository(v, history ? (dd_string){0} : shown);
	const dd_string hover = rt_docview_hover_text();
	put_text(v->message_text, sizeof v->message_text, hover.len == 0 ? message_text() : hover);
	if (history && !rt_state()->address.open)
		put_text(v->message_text, sizeof v->message_text, dd_string_cstr(rt_state()->timeline.message));
	if (doc != NULL)
	{
		const txt_location at = txt_buffer_cursor(rt_doc_buffer(doc));
		(void)snprintf(v->cursor_text, sizeof v->cursor_text, "Ln %d, Col %d", (int)at.y + 1, (int)at.x + 1);
	}
	const int32_t zoom = rt_flow_zoom_percent(RT_ZOOM_TEXT);
	(void)snprintf(v->zoom_text, sizeof v->zoom_text, "%d%%", (int)zoom);
	const bool reading = rt_state()->settings.navigate;
	v->read.checked = (uint8_t)(reading ? 1u : 0u);
	v->edit.checked = (uint8_t)(reading ? 0u : 1u);
	v->compact_mode.icon = reading ? RT_ICON_NAVIGATE : RT_ICON_EDIT;
	v->compact_mode.checked = v->read.checked;
	static const char* const layouts[] = {
		[RT_CHANGES_MARKERS] = "Changes: Markers",
		[RT_CHANGES_INLINE] = "Changes: Inline",
		[RT_CHANGES_SIDE_BY_SIDE] = "Changes: Side by side",
	};
	put_text(v->changes_text, sizeof v->changes_text, dd_string_cstr(layouts[rt_changes_layout()]));
	if (!ui_view_shown(&v->view)) return;
	// Each button's padding, icon and arrow, and the gap after it, beside its text.
	const float folder_width = width_up_to(72.0f + text_width(dd_string_cstr(v->folder_text)), 208.0f);
	const float repository_width = width_up_to(8.0f + text_width(dd_string_cstr(v->repository_text)), 276.0f);
	const float changes_width = width_up_to(48.0f + text_width(dd_string_cstr(v->changes_text)), 220.0f);
	const rt_bar_part parts[] = {
		{RT_STATUS_REPOSITORY, 0, (int)repository_width, 0, v->repository_text[0] != '\0'},
		{RT_STATUS_ZOOM, 0, 88, 0, !history && zoom != 100},
		{RT_STATUS_CURSOR, 0, 174, 0, editing_text},
		{RT_STATUS_MODES, RT_STATUS_COMPACT_MODE, 200, 32, document_controls},
		{RT_STATUS_CHANGES, 0, (int)changes_width, 0, reading && rt_changes_layout_available()},
	};
	// The padding, the gaps, the folder and the message.
	(void)rt_bar_fit(&v->view, 24 + 16 + folder_width + (v->message_text[0] != '\0' ? 200.0f : 0.0f), parts,
	                 sizeof parts / sizeof parts[0]);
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
	// The keyboard leaving the bar names no control.
	if (e->id == RT_TITLE_ADDRESS || (e->type == UI_EV_FOCUS && e->in.value == 0))
	{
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
		if (e->id == RT_STATUS_READ)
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
