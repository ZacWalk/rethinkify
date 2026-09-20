// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_sidebar.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_flow.h"
#include "rt_queue.h"
#include "rt_search.h"
#include "rt_searchview.h"
#include "rt_tree.h"
#include "rt_ui.h"

#include "libdesktop/sys/log.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

// clang-format off
static const ui_def sidebar_def[] = {
	{.kind = UI_COLUMN, .children = 2, .id = RT_SIDE_COLUMN, .state = offsetof(rt_sidebar_view, column)},
	{.kind = UI_TABS, .children = 2, .id = RT_SIDE_TABS, .state = offsetof(rt_sidebar_view, tabs), .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_SIDE_TAB_FILES, .text = DD_STR("Files")},
	{.kind = UI_LABEL, .id = RT_SIDE_TAB_SEARCH, .text = DD_STR("Search")},
	{.kind = UI_SWITCH, .children = 3, .id = RT_SIDE_PAGES, .grow = 1, .state = offsetof(rt_sidebar_view, pages)},
	// RT_TAB_FILES: optional filter chip and workspace tree
	{.kind = UI_SCROLL, .children = 1, .id = RT_SIDE_FILES_SCROLL, .grow = 1,
	 .state = offsetof(rt_sidebar_view, files_scroll), .text = DD_STR("Files panel"), .flags = UI_SCROLL_SPLIT_RAIL},
	{.kind = UI_COLUMN, .children = 2},
	{.kind = UI_ROW, .children = 2, .id = RT_SIDE_FILTER, .height = 24, .pad_x = 8, .gap = 4, .align = UI_ALIGN_CENTRE,
	 .state = offsetof(rt_sidebar_view, filter_row), .flags = UI_PANEL | UI_HIDDEN},
	{.kind = UI_LABEL, .id = RT_SIDE_FILTER_LABEL, .grow = 1, .state = offsetof(rt_sidebar_view, filter_label),
	 .buffer = offsetof(rt_sidebar_view, filter_text), .capacity = sizeof(((rt_sidebar_view*)0)->filter_text),
	 .style = UI_TEXT_SMALL},
	{.kind = UI_BUTTON, .id = RT_SIDE_FILTER_CLEAR, .width = 20, .height = 20,
	 .state = offsetof(rt_sidebar_view, filter_clear), .icon = RT_ICON_CLOSE, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS},
	{.kind = UI_LIST, .id = RT_SIDE_FILES, .style = UI_LIST_TREE, .state = offsetof(rt_sidebar_view, files),
	 .text = DD_STR("Files"), .flags = UI_SCROLL_CONTENT},
	// RT_TAB_SEARCH: the query, the mode switch, the count and the results
	{.kind = UI_COLUMN, .children = 2, .grow = 1},
	{.kind = UI_COLUMN, .children = 3, .pad = 4, .gap = 4},
	{.kind = UI_EDIT, .id = RT_SIDE_QUERY, .state = offsetof(rt_sidebar_view, query),
	 .buffer = offsetof(rt_sidebar_view, query_text), .capacity = sizeof(((rt_sidebar_view*)0)->query_text),
	 .extra = offsetof(rt_sidebar_view, query_undo), .extra_capacity = sizeof(((rt_sidebar_view*)0)->query_undo),
	 .text = DD_STR("Search in files"), .style = UI_EDIT_SEARCH},
	{.kind = UI_TABS, .children = 3, .id = RT_SIDE_SEARCH_MODE, .state = offsetof(rt_sidebar_view, search_mode),
	 .text = DD_STR("Search mode"), .height = 26, .style = UI_TABS_SEGMENTED, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_SIDE_MODE_TEXT, .text = DD_STR("Text")},
	{.kind = UI_LABEL, .id = RT_SIDE_MODE_WORD, .text = DD_STR("Word")},
	{.kind = UI_LABEL, .id = RT_SIDE_MODE_REFS, .text = DD_STR("Refs")},
	{.kind = UI_LABEL, .id = RT_SIDE_SEARCH_COUNT, .state = offsetof(rt_sidebar_view, search_count),
	 .buffer = offsetof(rt_sidebar_view, search_count_text), .capacity = sizeof(((rt_sidebar_view*)0)->search_count_text),
	 .style = UI_TEXT_SMALL},
	{.kind = UI_SCROLL, .children = 1, .id = RT_SIDE_RESULTS_SCROLL, .grow = 1,
	 .state = offsetof(rt_sidebar_view, results_scroll), .flags = UI_SCROLL_SPLIT_RAIL},
	{.kind = UI_LIST, .id = RT_SIDE_RESULTS, .style = UI_LIST_TREE, .state = offsetof(rt_sidebar_view, results),
	 .text = DD_STR("Search results"), .flags = UI_SCROLL_CONTENT},
	// RT_TAB_REVIEW: the summary, then the queue
	{.kind = UI_COLUMN, .children = 2, .grow = 1},
	{.kind = UI_LABEL, .id = RT_SIDE_REVIEW_SUMMARY, .pad = 4, .state = offsetof(rt_sidebar_view, review_summary),
	 .buffer = offsetof(rt_sidebar_view, review_summary_text), .capacity = sizeof(((rt_sidebar_view*)0)->review_summary_text)},
	{.kind = UI_SCROLL, .children = 1, .id = RT_SIDE_REVIEW_SCROLL, .grow = 1,
	 .state = offsetof(rt_sidebar_view, review_scroll), .flags = UI_SCROLL_SPLIT_RAIL},
	{.kind = UI_LIST, .id = RT_SIDE_REVIEW, .style = UI_LIST_TREE, .state = offsetof(rt_sidebar_view, review),
	 .text = DD_STR("Review"), .flags = UI_SCROLL_CONTENT},
};

enum
{
	FILE_TITLE = 2,
	FILE_BADGE = 3,
	FILE_ICON = 4,
	TREE_FIELDS = 7,
	FILE_ADDED = TREE_FIELDS + 1,
	FILE_REMOVED,
};

static const ui_field tree_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(rt_side_record, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, title)},
	{.use = UI_USE_BADGE, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, badge)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(rt_side_record, icon)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(rt_side_record, state)},
	{.use = UI_USE_DEPTH, .type = UI_TYPE_U32, .at = offsetof(rt_side_record, depth)},
	{.use = UI_USE_HAS_CHILDREN, .type = UI_TYPE_BOOL, .at = offsetof(rt_side_record, has_children)},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, added)},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, removed)},
	{.use = UI_USE_COLOR, .type = UI_TYPE_COLOR, .at = offsetof(rt_side_record, tint)},
};

static const ui_def file_row[] = {
	{.kind = UI_ROW, .children = 5, .gap = 4, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON, .field = FILE_ICON},
	// Give the name the remaining space rather than clipping digits off the counts.
	{.kind = UI_LABEL, .width = 1, .grow = 1, .field = FILE_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .field = FILE_BADGE},
	{.kind = UI_LABEL, .style = UI_TEXT_BADGE, .field = FILE_ADDED},
	{.kind = UI_LABEL, .style = UI_TEXT_ERROR, .field = FILE_REMOVED},
};
static const ui_template file_template = {file_row, sizeof file_row / sizeof file_row[0], 0, 0};

static const ui_def change_row[] = {
	{.kind = UI_ROW, .children = 5, .gap = 8, .pad_y = 3, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON, .field = FILE_ICON},
	{.kind = UI_LABEL, .field = FILE_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .field = FILE_BADGE},
	{.kind = UI_LABEL, .style = UI_TEXT_BADGE, .field = FILE_ADDED},
	{.kind = UI_LABEL, .style = UI_TEXT_ERROR, .field = FILE_REMOVED},
};
static const ui_template change_template = {change_row, sizeof change_row / sizeof change_row[0], 0, 0};

// clang-format on

ui_binding rt_file_binding(rt_side_record* rows, uint32_t count)
{
	return (ui_binding){.records = rows,
	                    .count = count,
	                    .stride = sizeof *rows,
	                    .fields = tree_fields,
	                    .field_count = sizeof tree_fields / sizeof tree_fields[0],
	                    .templates = &change_template,
	                    .template_count = 1};
}

static rt_sidebar_view* view_block(void)
{
	return &rt_state()->sidebar.view;
}

void rt_sidebar_init(void)
{
	rt_sidebar_view* v = view_block();
	v->view.def = sidebar_def;
	v->view.count = (uint32_t)(sizeof sidebar_def / sizeof sidebar_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("sidebar");
}

static dd_arena bound_rows[3];

void rt_sidebar_free(void)
{
	for (size_t i = 0; i < sizeof bound_rows / sizeof bound_rows[0]; ++i) dd_arena_free(&bound_rows[i]);
}

dd_status rt_sidebar_bind(uint32_t id, const rt_side_record* records, uint32_t count, rt_side_record** bound)
{
	if (bound != NULL) *bound = NULL;
	rt_sidebar_view* v = view_block();
	if (!ui_view_shown(&v->view)) return DD_NOT_FOUND;
	size_t slot;
	switch (id)
	{
	case RT_SIDE_FILES: slot = 0; break;
	case RT_SIDE_RESULTS: slot = 1; break;
	case RT_SIDE_REVIEW: slot = 2; break;
	default: return DD_INVALID_ARGUMENT;
	}
	// Keep the old binding live during rebind, even if its source model has already been replaced.
	dd_arena next;
	dd_arena_init_growable(&next, rt_alloc(), 16 * 1024);
	rt_side_record* rows = count == 0 ? NULL : dd_arena_array(&next, count, sizeof *rows, _Alignof(rt_side_record));
	dd_status status = count != 0 && rows == NULL ? DD_NO_MEMORY : DD_OK;
	for (uint32_t i = 0; status == DD_OK && i < count; ++i)
	{
		rows[i] = records[i];
		if (records[i].title.len != 0) rows[i].title = dd_arena_string(&next, records[i].title);
		if (records[i].badge.len != 0) rows[i].badge = dd_arena_string(&next, records[i].badge);
		if (records[i].added.len != 0) rows[i].added = dd_arena_string(&next, records[i].added);
		if (records[i].removed.len != 0) rows[i].removed = dd_arena_string(&next, records[i].removed);
		if (rows[i].title.len != records[i].title.len || rows[i].badge.len != records[i].badge.len ||
		    rows[i].added.len != records[i].added.len || rows[i].removed.len != records[i].removed.len)
			status = DD_NO_MEMORY;
	}
	ui_binding binding = rt_file_binding(rows, count);
	if (id == RT_SIDE_FILES) binding.templates = &file_template;
	else
	{
		binding.templates = NULL;
		binding.template_count = 0;
		binding.field_count = TREE_FIELDS;
	}
	if (status == DD_OK) status = ui_bind(&v->view, id, binding);
	if (status != DD_OK)
	{
		dd_arena_free(&next);
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("Bind sidebar rows"), dd_status_name(status));
		return status;
	}
	dd_arena_free(&bound_rows[slot]);
	bound_rows[slot] = next;
	if (bound != NULL) *bound = rows;
	return DD_OK;
}

uint8_t rt_sidebar_item_state(bool selected, bool focused, bool open)
{
	uint8_t state = 0;
	if (selected) state |= UI_ITEM_SELECTED;
	if (focused) state |= UI_ITEM_FOCUSED;
	if (open) state |= UI_ITEM_EXPANDED;
	return state;
}

// The tab label's id of a tab, which the tabs' state selects by.
static uint32_t tab_id(rt_sidebar_tab tab)
{
	switch (tab)
	{
	case RT_TAB_FILES: return RT_SIDE_TAB_FILES;
	case RT_TAB_SEARCH: return RT_SIDE_TAB_SEARCH;
	case RT_TAB_REVIEW: return 0;
	}
	return RT_SIDE_TAB_FILES;
}

static void sync_filter_label(const rt_sidebar_state* s, rt_sidebar_view* v)
{
	v->filter_text[0] = '\0';
	const bool has_cat = s->filter_category < RT_CODE_COUNT;
	const bool has_day = s->filter_day != 0;
	if (!has_cat && !has_day) return;

	uint8_t buffer[256];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_of(buffer, sizeof buffer));
	dd_string day_str = dd_string_make(NULL, 0);
	if (has_day) (void)rt_code_format_short_day(s->filter_day, &arena, &day_str);
	const dd_string cat_str = has_cat ? rt_code_category_short_name(s->filter_category) : dd_string_make(NULL, 0);

	if (has_cat && has_day)
	{
		(void)snprintf(v->filter_text, sizeof v->filter_text, "Filter: %.*s \xC2\xB7 %.*s", (int)cat_str.len,
		               (const char*)cat_str.p, (int)day_str.len, (const char*)day_str.p);
	}
	else if (has_cat)
	{
		(void)snprintf(v->filter_text, sizeof v->filter_text, "Filter: %.*s", (int)cat_str.len, (const char*)cat_str.p);
	}
	else
	{
		(void)snprintf(v->filter_text, sizeof v->filter_text, "Filter: %.*s", (int)day_str.len, (const char*)day_str.p);
	}
}

void rt_sidebar_sync(uint32_t bits)
{
	rt_sidebar_state* s = &rt_state()->sidebar;
	rt_sidebar_view* v = &s->view;
	if ((bits & (RT_INVALID_LISTS | RT_INVALID_REVIEW)) == 0) return;
	// Search mode shows the Search page over the tab the user chose, as C++'s search panel takes the list's place
	const rt_sidebar_tab shown = rt_state()->flow.mode.search ? RT_TAB_SEARCH : s->tab;
	v->tabs.selected = tab_id(shown);
	v->pages.shown = (uint32_t)shown;
	if (!ui_view_shown(&v->view)) return;
	if ((bits & RT_INVALID_LISTS) != 0)
	{
		const bool filter_on = s->filter_category < RT_CODE_COUNT || s->filter_day != 0;
		sync_filter_label(s, v);
		ui_show(&v->view, RT_SIDE_FILTER, filter_on);
		rt_tree_bind();
		rt_searchview_bind();
	}
	rt_queue_bind();
	ui_update_view(&v->view);
}

uint32_t rt_sidebar_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	if (e->type == UI_EV_OPENED)
	{
		rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_REVIEW);
		return UI_DONE;
	}
	if (e->type == UI_EV_PRESS && e->id == RT_SIDE_FILTER_CLEAR)
	{
		rt_sidebar_clear_filter();
		return UI_DONE;
	}
	if (e->type == UI_EV_SELECT && e->id == RT_SIDE_TABS)
	{
		switch (e->in.value)
		{
		case RT_SIDE_TAB_FILES:
			rt_flow_set_search(false);
			rt_sidebar_select(RT_TAB_FILES);
			break;
		case RT_SIDE_TAB_SEARCH: rt_flow_set_search(true); break;
		default: break;
		}
		return UI_DONE;
	}
	if (e->type == UI_EV_SELECT && e->id == RT_SIDE_SEARCH_MODE)
	{
		switch (e->in.value)
		{
		case RT_SIDE_MODE_TEXT: (void)rt_search_set_mode(RT_SEARCH_TEXT); break;
		case RT_SIDE_MODE_WORD: (void)rt_search_set_mode(RT_SEARCH_WORD); break;
		case RT_SIDE_MODE_REFS: (void)rt_search_set_mode(RT_SEARCH_REFS); break;
		default: break;
		}
		return UI_DONE;
	}
	if (e->type == UI_EV_FOCUS && e->in.value == 1 &&
	    (e->id == RT_SIDE_FILES || e->id == RT_SIDE_QUERY || e->id == RT_SIDE_RESULTS || e->id == RT_SIDE_REVIEW))
	{
		rt_state()->flow.focus = RT_FOCUS_LIST;
		rt_state()->flow.zoom = RT_ZOOM_LIST;
	}
	uint32_t heard = UI_DEFAULT;
	// A command's id is the command's, and in.value the control it came from: Copy in the tree copies its rows' paths
	const uint32_t control = e->type == UI_EV_COMMAND ? (e->id == UI_CMD_COPY ? (uint32_t)e->in.value : 0) : e->id;
	switch (control)
	{
	case RT_SIDE_FILES: heard = rt_tree_event(view, e, reply); break;
	case RT_SIDE_QUERY:
	case RT_SIDE_RESULTS: heard = rt_searchview_event(view, e, reply); break;
	case RT_SIDE_REVIEW: heard = rt_queue_event(view, e, reply); break;
	case RT_SIDE_RESULTS_SCROLL:
		if (e->type == UI_EV_CONTEXT) heard = rt_searchview_event(view, e, reply);
		break;
	case RT_SIDE_REVIEW_SCROLL:
		if (e->type == UI_EV_CONTEXT) heard = rt_queue_event(view, e, reply);
		break;
	default: break;
	}
	if (heard != UI_DEFAULT) return heard;
	return rt_ui_common(view, e, reply);
}

void rt_sidebar_clear_filter(void)
{
	rt_sidebar_state* s = &rt_state()->sidebar;
	s->filter_category = RT_CODE_COUNT;
	s->filter_day = 0;
	rt_flow_invalidate(RT_INVALID_LISTS);
}

void rt_sidebar_reset(void)
{
	rt_sidebar_state* s = &rt_state()->sidebar;
	s->tab = RT_TAB_FILES;
	s->filter_category = RT_CODE_COUNT; // no category: zero is C++ source
	s->filter_day = 0;
	s->projects_expanded = true;
	rt_flow_invalidate(RT_INVALID_LISTS);
}

void rt_sidebar_select(rt_sidebar_tab tab)
{
	rt_state()->sidebar.tab = tab;
	if (tab == RT_TAB_REVIEW && rt_state()->review.generation == 0) rt_review_restart();
	rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_REVIEW);
}

void rt_sidebar_menu_run(rt_side_op op, uint32_t side, uint64_t item)
{
	switch ((rt_side_id)side)
	{
	case RT_SIDE_FILES:
		if (op == RT_SIDE_OP_COLLAPSE_FOLDERS) rt_tree_collapse_all();
		break;
	case RT_SIDE_RESULTS: rt_searchview_menu_run((uint32_t)op, item); break;
	case RT_SIDE_REVIEW: rt_queue_menu_run((uint32_t)op, item); break;
	case RT_SIDE_COLUMN:
	case RT_SIDE_TABS:
	case RT_SIDE_TAB_FILES:
	case RT_SIDE_TAB_SEARCH:
	case RT_SIDE_PAGES:
	case RT_SIDE_FILES_SCROLL:
	case RT_SIDE_RESULTS_SCROLL:
	case RT_SIDE_REVIEW_SCROLL:
	case RT_SIDE_FILTER:
	case RT_SIDE_FILTER_LABEL:
	case RT_SIDE_FILTER_CLEAR:
	case RT_SIDE_QUERY:
	case RT_SIDE_SEARCH_MODE:
	case RT_SIDE_MODE_TEXT:
	case RT_SIDE_MODE_WORD:
	case RT_SIDE_MODE_REFS:
	case RT_SIDE_SEARCH_COUNT:
	case RT_SIDE_REVIEW_SUMMARY: break;
	}
}

dd_string rt_sidebar_record_path(uint32_t side, uint64_t item)
{
	switch ((rt_side_id)side)
	{
	case RT_SIDE_FILES: return rt_tree_path_of(item);
	case RT_SIDE_RESULTS: return rt_searchview_path_of(item);
	case RT_SIDE_REVIEW: return rt_queue_path_of(item);
	case RT_SIDE_COLUMN:
	case RT_SIDE_TABS:
	case RT_SIDE_TAB_FILES:
	case RT_SIDE_TAB_SEARCH:
	case RT_SIDE_PAGES:
	case RT_SIDE_FILES_SCROLL:
	case RT_SIDE_RESULTS_SCROLL:
	case RT_SIDE_REVIEW_SCROLL:
	case RT_SIDE_FILTER:
	case RT_SIDE_FILTER_LABEL:
	case RT_SIDE_FILTER_CLEAR:
	case RT_SIDE_QUERY:
	case RT_SIDE_SEARCH_MODE:
	case RT_SIDE_MODE_TEXT:
	case RT_SIDE_MODE_WORD:
	case RT_SIDE_MODE_REFS:
	case RT_SIDE_SEARCH_COUNT:
	case RT_SIDE_REVIEW_SUMMARY: break;
	}
	return (dd_string){0};
}
