// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the F4 Explore view (view_explore.cpp) on libdesktop's views API and rt_explore_model.h: the lens tabs,
// colour/scope switches, treemap/graph/DSM/hotspots/trends canvas, timeline list, hover readout and zoom.

#include "rt_explore_view.h"

#include "rt_app.h"
#include "rt_changes.h"
#include "rt_chrome.h"
#include "rt_code.h"
#include "rt_explore_model.h"
#include "rt_explore_wire.h"
#include "rt_flow.h"
#include "rt_palette.h"
#include "rt_path.h"
#include "rt_sidebar.h"
#include "rt_trends.h"
#include "rt_ui.h"

#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"

#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// clang-format off
static const ui_def explore_def[] = {
	{.kind = UI_COLUMN, .children = 4, .id = RT_EXPLORE_COLUMN, .state = offsetof(rt_explore_view_block, column)},
	{.kind = UI_ROW, .children = 8, .id = RT_EXPLORE_TOPBAR, .height = 34, .pad_x = 8, .gap = 6, .align = UI_ALIGN_CENTRE,
	 .state = offsetof(rt_explore_view_block, topbar)},
	{.kind = UI_TABS, .children = 5, .id = RT_EXPLORE_LENSES, .state = offsetof(rt_explore_view_block, lenses), .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_EXPLORE_TAB_MAP, .text = DD_STR("Map")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_TAB_CHANGES, .text = DD_STR("Changes")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_TAB_DEPS, .text = DD_STR("Dependencies")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_TAB_HOTSPOTS, .text = DD_STR("Hotspots")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_TAB_TRENDS, .text = DD_STR("Trends")},
	{.kind = UI_DROPDOWN, .id = RT_EXPLORE_LENS_PICKER, .grow = 1, .text = DD_STR("Lens"),
	 .state = offsetof(rt_explore_view_block, lens_picker), .flags = UI_HIDDEN},
	{.kind = UI_SPACER, .grow = 1, .id = RT_EXPLORE_SPACE, .state = offsetof(rt_explore_view_block, space)},
	{.kind = UI_SWITCH, .children = 4, .id = RT_EXPLORE_OPTIONS, .state = offsetof(rt_explore_view_block, options)},
	{.kind = UI_TABS, .children = 5, .id = RT_EXPLORE_COLORS, .state = offsetof(rt_explore_view_block, colors),
	 .style = UI_TABS_SEGMENTED, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_EXPLORE_COL_LANG, .text = DD_STR("Language")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_COL_HEAT, .text = DD_STR("Heat")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_COL_HEALTH, .text = DD_STR("Health")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_COL_GIT, .text = DD_STR("Git")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_COL_FINDINGS, .text = DD_STR("Findings")},
	{.kind = UI_TABS, .children = 2, .id = RT_EXPLORE_CHANGES_MODE, .state = offsetof(rt_explore_view_block, changes_mode),
	 .style = UI_TABS_SEGMENTED, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_EXPLORE_CHG_GRAPH, .text = DD_STR("Impact Graph")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_CHG_MAP, .text = DD_STR("Change Map")},
	{.kind = UI_TABS, .children = 5, .id = RT_EXPLORE_DEP_SCOPES, .state = offsetof(rt_explore_view_block, dep_scopes),
	 .style = UI_TABS_SEGMENTED, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_EXPLORE_DEP_INC, .text = DD_STR("Includes")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_DEP_FILE, .text = DD_STR("File")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_DEP_REPOS, .text = DD_STR("Repos")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_DEP_TARGETS, .text = DD_STR("Targets")},
	{.kind = UI_LABEL, .id = RT_EXPLORE_DEP_DSM, .text = DD_STR("Matrix")},
	{.kind = UI_SPACER},
	{.kind = UI_DROPDOWN, .id = RT_EXPLORE_OPTION_PICKER, .grow = 1, .text = DD_STR("Lens options"),
	 .state = offsetof(rt_explore_view_block, option_picker), .flags = UI_HIDDEN},
	{.kind = UI_BUTTON, .id = RT_EXPLORE_UP, .state = offsetof(rt_explore_view_block, up), .text = DD_STR("Up"),
	 .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = RT_EXPLORE_TIMELINE_BTN, .state = offsetof(rt_explore_view_block, timeline_btn),
	 .text = DD_STR("Timeline"), .style = UI_BUTTON_TOGGLE, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = RT_EXPLORE_TIMELINE_ICON, .state = offsetof(rt_explore_view_block, timeline_icon),
	 .text = DD_STR("Timeline"), .icon = RT_ICON_HISTORY, .width = 32, .style = UI_BUTTON_TOGGLE,
	 .flags = UI_NO_FOCUS | UI_HIDDEN | UI_TOOLTIP | UI_BUTTON_ICON_ONLY},
	{.kind = UI_LABEL, .id = RT_EXPLORE_BRIEFING, .pad_x = 10, .pad_y = 4, .state = offsetof(rt_explore_view_block, briefing),
	 .buffer = offsetof(rt_explore_view_block, briefing_text), .capacity = sizeof(((rt_explore_view_block*)0)->briefing_text),
	 .style = UI_TEXT_SMALL, .flags = UI_HIDDEN},
	{.kind = UI_ROW, .children = 2, .id = RT_EXPLORE_BODY, .grow = 1, .state = offsetof(rt_explore_view_block, body)},
	{.kind = UI_CANVAS, .id = RT_EXPLORE_CANVAS, .grow = 1, .state = offsetof(rt_explore_view_block, canvas),
	 .text = DD_STR("Explore canvas"), .align = UI_ALIGN_STRETCH, .flags = UI_FOCUSABLE},
	{.kind = UI_LIST, .id = RT_EXPLORE_TIMELINE, .width = 280, .state = offsetof(rt_explore_view_block, timeline),
	 .text = DD_STR("Timeline"), .align = UI_ALIGN_STRETCH},
	{.kind = UI_ROW, .children = 2, .id = RT_EXPLORE_FOOTER_ROW, .height = 24, .pad_x = 10, .gap = 12,
	 .align = UI_ALIGN_CENTRE, .state = offsetof(rt_explore_view_block, footer_row)},
	{.kind = UI_LABEL, .id = RT_EXPLORE_FOOTER, .grow = 1, .state = offsetof(rt_explore_view_block, footer),
	 .buffer = offsetof(rt_explore_view_block, footer_text), .capacity = sizeof(((rt_explore_view_block*)0)->footer_text),
	 .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL, .id = RT_EXPLORE_LEGEND, .state = offsetof(rt_explore_view_block, legend),
	 .buffer = offsetof(rt_explore_view_block, legend_text), .capacity = sizeof(((rt_explore_view_block*)0)->legend_text),
	 .style = UI_TEXT_SMALL},
};

static const ui_field timeline_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(rt_explore_tl_record, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(rt_explore_tl_record, title)},
	{.use = UI_USE_BADGE, .type = UI_TYPE_STRING, .at = offsetof(rt_explore_tl_record, badge)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(rt_explore_tl_record, state)},
};
// clang-format on

typedef struct graph_box
{
	uint32_t node_index;
	ld_rectf rect;
} graph_box;

enum
{
	EXPLORE_TILES_MAX = 4096,
	EXPLORE_GRAPH_MAX = 512,
	EXPLORE_TIMELINE_UNCOMMITTED_KEY = 1,
};

static rt_explore_view_block explore_view;

static bool changes_as_map;
static bool timeline_shown = true;
static uint32_t zoom_node;
static uint8_t zoom_folder[RT_PATH_MAX];
static size_t zoom_folder_len;

// Cached layout & hover state (canvas dip coordinates)
static dd_arena view_arena;
static dd_arena_mark view_arena_base;
static bool view_arena_ready;
static dd_arena tl_arena;

static rt_explore_tile cached_tiles[EXPLORE_TILES_MAX];
static size_t cached_tile_count;
static const dd_block* cached_tiles_model;
static uint32_t cached_tiles_zoom;
static ld_sizef cached_tiles_size;

static graph_box cached_graph[EXPLORE_GRAPH_MAX];
static size_t cached_graph_count;
static const dd_block* cached_graph_model;
static rt_explore_lens cached_graph_lens;
static rt_explore_dep_scope cached_graph_scope;
static ld_sizef cached_graph_size;

static int32_t hover_tile = -1;
static int32_t hover_graph = -1;
static int32_t hover_hotspot = -1;
static int32_t hover_dsm_row = -1;
static int32_t hover_dsm_col = -1;
static int32_t hover_week = -1;
static uint64_t hover_tl_key;

static dd_arena* ensure_view_arena(void)
{
	if (!view_arena_ready)
	{
		dd_arena_init_growable(&view_arena, rt_alloc(), 64 * 1024);
		view_arena_base = dd_arena_save(&view_arena);
		view_arena_ready = true;
	}
	dd_arena_restore(&view_arena, view_arena_base);
	return &view_arena;
}

static void put_text(char* out, const size_t cap, const dd_string text)
{
	const size_t n = text.len < cap - 1 ? text.len : cap - 1;
	if (n != 0) memcpy(out, text.p, n);
	out[n] = '\0';
}

static void clear_hover(void)
{
	hover_tile = -1;
	hover_graph = -1;
	hover_hotspot = -1;
	hover_dsm_row = -1;
	hover_dsm_col = -1;
	hover_week = -1;
}

static bool showing_treemap(const rt_explore_state* es)
{
	return es->lens == RT_LENS_MAP || (es->lens == RT_LENS_CHANGES && changes_as_map);
}

static bool showing_graph(const rt_explore_state* es)
{
	return (es->lens == RT_LENS_DEPENDENCIES && es->dep_scope != RT_DEP_DSM) ||
	       (es->lens == RT_LENS_CHANGES && !changes_as_map);
}

static bool showing_dsm(const rt_explore_state* es)
{
	return es->lens == RT_LENS_DEPENDENCIES && es->dep_scope == RT_DEP_DSM;
}

static bool timeline_visible(const rt_explore_state* es)
{
	return timeline_shown && (es->lens == RT_LENS_MAP || es->lens == RT_LENS_HOTSPOTS);
}

static rt_explore_graph_id current_graph_id(const rt_explore_state* es)
{
	if (es->lens == RT_LENS_CHANGES) return RT_GRAPH_IMPACT;
	switch (es->dep_scope)
	{
	case RT_DEP_REPOS: return RT_GRAPH_REPOS;
	case RT_DEP_TARGETS: return RT_GRAPH_TARGETS;
	case RT_DEP_ACTIVE_FILE: return RT_GRAPH_ACTIVE_FILE;
	case RT_DEP_INCLUDES:
	case RT_DEP_DSM:
	case RT_DEP_SCOPE_COUNT: return RT_GRAPH_INCLUDES;
	}
	return RT_GRAPH_INCLUDES;
}

// ---- Colours ----------------------------------------------------------------------------------------------------------

static ui_color category_color(const uint8_t cat)
{
	switch ((rt_code_category)cat)
	{
	case RT_CODE_CPP_SOURCE: return rt_rgb(86, 156, 214);
	case RT_CODE_CPP_HEADER: return rt_rgb(197, 134, 192);
	case RT_CODE_RUST: return rt_rgb(222, 122, 74);
	case RT_CODE_CSHARP: return rt_rgb(104, 194, 114);
	case RT_CODE_TYPESCRIPT: return rt_rgb(232, 202, 84);
	case RT_CODE_BUILD: return rt_rgb(218, 156, 86);
	case RT_CODE_DOCS: return rt_rgb(78, 201, 176);
	case RT_CODE_SCRIPTS: return rt_rgb(148, 202, 128);
	case RT_CODE_DATA: return rt_rgb(186, 176, 132);
	case RT_CODE_OTHER:
	case RT_CODE_COUNT: return rt_rgb(130, 142, 156);
	}
	return rt_rgb(130, 142, 156);
}

static float log_fraction(const uint64_t value, const uint64_t max_value)
{
	if (value == 0 || max_value <= 1) return 0.0f;
	const double num = log1p((double)value);
	const double den = log1p((double)max_value);
	if (den <= 0.0) return 0.0f;
	const double f = num / den;
	return f < 0.0 ? 0.0f : (f > 1.0 ? 1.0f : (float)f);
}

static ui_color heat_color(const float t)
{
	const float u = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
	if (u < 0.35f) return rt_colour_lerp(rt_rgb(46, 56, 72), rt_rgb(56, 146, 152), u / 0.35f);
	if (u < 0.7f) return rt_colour_lerp(rt_rgb(56, 146, 152), rt_rgb(224, 158, 66), (u - 0.35f) / 0.35f);
	return rt_colour_lerp(rt_rgb(224, 158, 66), rt_rgb(226, 82, 74), (u - 0.7f) / 0.3f);
}

static ui_color health_color(const float score)
{
	const float s = score < 1.0f ? 1.0f : (score > 10.0f ? 10.0f : score);
	if (s >= 9.0f) return rt_rgb(58, 174, 118);
	if (s >= 7.5f) return rt_colour_lerp(rt_rgb(196, 174, 72), rt_rgb(58, 174, 118), (s - 7.5f) / 1.5f);
	if (s >= 5.0f) return rt_colour_lerp(rt_rgb(222, 134, 62), rt_rgb(196, 174, 72), (s - 5.0f) / 2.5f);
	return rt_colour_lerp(rt_rgb(218, 68, 72), rt_rgb(222, 134, 62), (s - 1.0f) / 4.0f);
}

static ui_color tile_colour(const dd_block* model, const rt_explore_head* h, const rt_explore_file* files,
                            size_t file_count, const rt_explore_node* tree, size_t tree_count,
                            const rt_explore_tile* tile, const rt_explore_state* es)
{
	if (tile->node >= tree_count) return rt_palette_current()->panel;
	const rt_explore_node* node = &tree[tile->node];
	const rt_explore_file* f = tile->file_id >= 0 && (size_t)tile->file_id < file_count ? &files[tile->file_id] : NULL;
	const rt_explore_color eff = es->lens == RT_LENS_CHANGES ? RT_COLOR_GIT : es->color;
	(void)model;
	switch (eff)
	{
	case RT_COLOR_LANGUAGE: return category_color(f != NULL ? f->cat : node->dominant_cat);
	case RT_COLOR_HEAT:
	{
		const int64_t churn = f != NULL ? (f->churn_lines + (int64_t)f->commits * 20)
		                                : (node->churn_lines + (int64_t)node->commits * 20);
		const uint64_t c = churn > 0 ? (uint64_t)churn : 0;
		const uint64_t max_c = h->max_file_churn > 1 ? (uint64_t)h->max_file_churn : 1;
		return heat_color(log_fraction(c, max_c));
	}
	case RT_COLOR_HEALTH:
		if (f != NULL)
			return rt_code_is_code_category((rt_code_category)f->cat) ? health_color(f->health_score)
			                                                          : rt_rgb(56, 60, 70);
		return health_color(node->avg_health);
	case RT_COLOR_GIT:
		if (f != NULL)
		{
			const bool changed = f->in_review || f->git_code != 0;
			if (changed && f->is_reviewed) return rt_rgb(92, 118, 96);
			if (f->git_code == 'A' || f->git_code == 'U') return rt_rgb(104, 198, 138);
			if (f->git_code == 'D') return rt_rgb(224, 108, 117);
			if (changed) return rt_rgb(232, 174, 82);
			if (f->is_blast_radius) return rt_rgb(58, 148, 194);
			return rt_rgb(44, 48, 56);
		}
		if (node->dirty_files > 0) return rt_rgb(196, 148, 76);
		if (node->blast_files > 0) return rt_rgb(52, 118, 156);
		return rt_rgb(42, 46, 54);
	case RT_COLOR_FINDINGS:
		if (f != NULL)
		{
			if (f->findings > 0) return rt_finding_colour((int32_t)f->worst_finding);
			if (f->in_review) return rt_rgb(82, 150, 108);
			return rt_rgb(46, 50, 58);
		}
		if (node->findings > 0)
			return rt_colour_lerp(rt_rgb(46, 50, 58), rt_finding_colour((int32_t)node->worst_finding), 0.78f);
		return node->dirty_files > 0 ? rt_rgb(64, 112, 84) : rt_rgb(44, 48, 56);
	case RT_COLOR_COUNT: break;
	}
	return rt_palette_current()->panel;
}

// ---- Layouts in canvas dips -------------------------------------------------------------------------------------------

static void ensure_treemap(const dd_block* model, const ld_sizef size)
{
	if (model == NULL || size.width < 12.0f || size.height < 12.0f)
	{
		cached_tile_count = 0;
		return;
	}
	if (cached_tiles_model == model && cached_tiles_zoom == zoom_node && cached_tiles_size.width == size.width &&
	    cached_tiles_size.height == size.height)
	{
		return;
	}
	dd_arena* arena = ensure_view_arena();
	const rt_explore_rect bounds = {6, 6, (int32_t)size.width - 6, (int32_t)size.height - 6};
	rt_explore_tiles tiles = {0};
	if (rt_explore_layout_treemap(model, zoom_node, bounds, 18, 4, arena, &tiles) == DD_OK && tiles.p != NULL)
	{
		const size_t n = tiles.len < EXPLORE_TILES_MAX ? tiles.len : EXPLORE_TILES_MAX;
		memcpy(cached_tiles, tiles.p, n * sizeof(rt_explore_tile));
		cached_tile_count = n;
	}
	else
	{
		cached_tile_count = 0;
	}
	cached_tiles_model = model;
	cached_tiles_zoom = zoom_node;
	cached_tiles_size = size;
}

static void ensure_graph(const dd_block* model, const rt_explore_state* es, const ld_sizef size)
{
	if (model == NULL || size.width < 60.0f || size.height < 60.0f)
	{
		cached_graph_count = 0;
		return;
	}
	if (cached_graph_model == model && cached_graph_lens == es->lens && cached_graph_scope == es->dep_scope &&
	    cached_graph_size.width == size.width && cached_graph_size.height == size.height)
	{
		return;
	}
	cached_graph_model = model;
	cached_graph_lens = es->lens;
	cached_graph_scope = es->dep_scope;
	cached_graph_size = size;
	cached_graph_count = 0;

	const rt_explore_graph_id gid = current_graph_id(es);
	size_t n_count = 0;
	const rt_explore_dep_node* nodes = rt_explore_graph_nodes(model, gid, &n_count);
	if (nodes == NULL || n_count == 0) return;
	if (n_count > EXPLORE_GRAPH_MAX) n_count = EXPLORE_GRAPH_MAX;

	uint32_t col_counts[3] = {0, 0, 0};
	for (size_t i = 0; i < n_count; ++i)
	{
		const uint8_t layer = nodes[i].layer <= 2 ? nodes[i].layer : 2;
		++col_counts[layer];
	}
	int32_t active_cols = 0;
	for (int ci = 0; ci < 3; ++ci)
	{
		if (col_counts[ci] != 0) ++active_cols;
	}
	if (active_cols == 0) return;

	const float inner_w = size.width - 28.0f;
	const float inner_h = size.height - 28.0f;
	const float col_w = (inner_w / (float)active_cols) < 320.0f ? (inner_w / (float)active_cols) : 320.0f;
	float box_w = col_w - 22.0f;
	if (box_w < 80.0f) box_w = 80.0f;
	if (box_w > 210.0f) box_w = 210.0f;
	const float left = 14.0f + (inner_w - col_w * (float)active_cols) * 0.5f;

	uint32_t seen[3] = {0, 0, 0};
	int32_t col_slot_of[3] = {0, 0, 0};
	int32_t next_slot = 0;
	for (int ci = 0; ci < 3; ++ci)
	{
		if (col_counts[ci] != 0) col_slot_of[ci] = next_slot++;
	}

	for (size_t i = 0; i < n_count; ++i)
	{
		const uint8_t layer = nodes[i].layer <= 2 ? nodes[i].layer : 2;
		const uint32_t n = col_counts[layer];
		const float cx = left + (float)col_slot_of[layer] * col_w + (col_w - box_w) * 0.5f;
		float slot_h = inner_h / (float)(n > 0 ? n : 1);
		if (slot_h < 22.0f) slot_h = 22.0f;
		if (slot_h > 54.0f) slot_h = 54.0f;
		float box_h = slot_h - 6.0f;
		if (box_h < 18.0f) box_h = 18.0f;
		if (box_h > 30.0f) box_h = 30.0f;
		const float total_h = (float)n * slot_h;
		const float start_y = 14.0f + (inner_h > total_h ? (inner_h - total_h) * 0.5f : 0.0f);
		const float y = start_y + (float)seen[layer] * slot_h + (slot_h - box_h) * 0.5f;
		cached_graph[cached_graph_count++] = (graph_box){.node_index = (uint32_t)i, .rect = {cx, y, box_w, box_h}};
		++seen[layer];
	}
}

static ld_rectf hotspot_plot_rect(const ld_sizef size)
{
	return (ld_rectf){36.0f, 28.0f, size.width > 72.0f ? size.width - 72.0f : 1.0f,
	                  size.height > 56.0f ? size.height - 56.0f : 1.0f};
}

static ld_pointf hotspot_point_pos(const rt_explore_hotspot* pt, const ld_rectf plot)
{
	return (ld_pointf){plot.x + pt->x_norm * plot.width, plot.y + plot.height - pt->y_norm * plot.height};
}

// ---- Drawing helpers --------------------------------------------------------------------------------------------------

static ld_rect px_rect(const ld_rect origin, const float scale, const float x, const float y, const float w,
                       const float h)
{
	const int32_t x0 = origin.left + (int32_t)(x * scale);
	const int32_t y0 = origin.top + (int32_t)(y * scale);
	const int32_t x1 = origin.left + (int32_t)((x + w) * scale);
	const int32_t y1 = origin.top + (int32_t)((y + h) * scale);
	return (ld_rect){x0, y0, x1 > x0 ? x1 : x0 + 1, y1 > y0 ? y1 : y0 + 1};
}

static ld_pointf px_point(const ld_rect origin, const float scale, const float x, const float y)
{
	return (ld_pointf){(float)origin.left + x * scale, (float)origin.top + y * scale};
}

typedef struct paint_ctx
{
	draw_recorder* rec;
	draw_text_cache* text;
	dd_arena* scratch;
	draw_font font;
	draw_font small_font;
	ld_rect origin;
	float scale;
} paint_ctx;

static draw_font make_canvas_font(draw_text_cache* tc, const float scale, const float dips, const int32_t weight)
{
	if (tc == NULL) return 0;
	uint8_t family_buf[256];
	size_t family_len = 0;
	dd_string family = dd_string_cstr("sans-serif");
	if (draw_font_family_resolve(tc, family, dd_slice_of(family_buf, sizeof family_buf), &family_len) == DD_OK &&
	    family_len > 0)
	{
		family = dd_string_make(family_buf, family_len);
	}
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = family;
	desc.size = dips * scale;
	desc.weight = weight;
	draw_font font = 0;
	if (draw_font_make(tc, &desc, &font) != DD_OK) return 0;
	return font;
}

static void paint_text_box(const paint_ctx* pc, const dd_string text, const ld_rectf box_dips, const draw_font font,
                           const draw_text_style style, const ui_color color)
{
	if (pc->text == NULL || pc->scratch == NULL || font == 0 || text.len == 0) return;
	const ld_rect r = px_rect(pc->origin, pc->scale, box_dips.x, box_dips.y, box_dips.width, box_dips.height);
	const int32_t w = r.right - r.left;
	const int32_t h = r.bottom - r.top;
	if (w <= 2 || h <= 2) return;
	const draw_text_layout* layout = NULL;
	if (draw_text_layout_build(pc->text, pc->scratch, font, style, text, w, h, &layout) != DD_OK || layout == NULL)
		return;
	int32_t y = r.top;
	if (style == DRAW_TEXT_SINGLE_LINE || style == DRAW_TEXT_SINGLE_LINE_CENTRE || style == DRAW_TEXT_SINGLE_LINE_FAR)
	{
		y = r.top + (h - layout->extent.height) / 2;
	}
	else if (style == DRAW_TEXT_MULTILINE_CENTRE)
	{
		y = r.top + (h - layout->extent.height) / 2;
		if (y < r.top) y = r.top;
	}
	draw_list_clip_push(pc->rec, r);
	draw_list_text(pc->rec, layout, (ld_point){r.left, y}, ui_color_draw(color), (draw_highlight_view){NULL, 0});
	draw_list_clip_pop(pc->rec);
}

static dd_string format_scratch(dd_arena* scratch, const char* fmt, ...)
{
	if (scratch == NULL) return dd_string_make(NULL, 0);
	char buf[256];
	va_list args;
	va_start(args, fmt);
	const int n = vsnprintf(buf, sizeof buf, fmt, args);
	va_end(args);
	if (n <= 0) return dd_string_make(NULL, 0);
	const size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
	return dd_arena_string(scratch, dd_string_make((const uint8_t*)buf, len));
}

typedef struct dsm_geo
{
	float label_w;
	float x0;
	float y0;
	float cell;
	float inner_left;
	float inner_top;
	float inner_right;
	size_t n;
} dsm_geo;

static bool compute_dsm_geo(const ld_sizef size, const size_t n_count, dsm_geo* g)
{
	if (n_count == 0) return false;
	const float inner_w = size.width - 24.0f;
	const float inner_h = size.height - 46.0f;
	if (inner_w < 80.0f || inner_h < 24.0f) return false;
	float label_w = inner_w / 3.0f;
	if (label_w < 110.0f) label_w = 110.0f;
	if (label_w > 190.0f) label_w = 190.0f;
	if (label_w > inner_w - 40.0f) label_w = inner_w - 40.0f;
	const float avail_w = inner_w - label_w - 8.0f;
	const float avail_h = inner_h;
	const float min_wh = avail_w < avail_h ? avail_w : avail_h;
	float cell = min_wh / (float)n_count;
	if (cell > 22.0f) cell = 22.0f;
	if (cell < 4.0f) cell = min_wh / (float)n_count;
	const float grid_sz = cell * (float)n_count;
	g->label_w = label_w;
	g->inner_left = 12.0f;
	g->inner_top = 12.0f;
	g->inner_right = size.width - 12.0f;
	g->x0 = 12.0f + label_w + 6.0f + (avail_w > grid_sz ? (avail_w - grid_sz) * 0.5f : 0.0f);
	g->y0 = 30.0f + (avail_h > grid_sz ? (avail_h - grid_sz) * 0.5f : 0.0f);
	g->cell = cell;
	g->n = n_count;
	return cell >= 2.0f;
}

static void paint_treemap(const paint_ctx* pc, const ld_sizef size, const dd_block* model, const rt_explore_state* es)
{
	const rt_scheme* scheme = rt_palette_current();
	ensure_treemap(model, size);
	if (cached_tile_count == 0)
	{
		paint_text_box(pc, dd_string_cstr("No files indexed in this folder."),
		               (ld_rectf){0.0f, 0.0f, size.width, size.height}, pc->font, DRAW_TEXT_SINGLE_LINE_CENTRE,
		               scheme->text_dim);
		return;
	}

	const rt_explore_head* h = rt_explore_head_of(model);
	size_t file_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &file_count);
	size_t tree_count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &tree_count);

	for (size_t i = 0; i < cached_tile_count; ++i)
	{
		const rt_explore_tile* t = &cached_tiles[i];
		const float tw = (float)(t->rect.right - t->rect.left);
		const float th = (float)(t->rect.bottom - t->rect.top);
		const ld_rect r = px_rect(pc->origin, pc->scale, (float)t->rect.left, (float)t->rect.top, tw, th);
		const bool hov = (int32_t)i == hover_tile;
		const dd_string name = t->node < tree_count ? rt_explore_text(model, tree[t->node].name) : dd_string_cstr("");
		if (t->is_group_header)
		{
			const ui_color bg = hov ? scheme->hover : scheme->frame;
			draw_list_fill_rect(pc->rec, r, ui_color_draw(bg));
			paint_text_box(pc, name,
			               (ld_rectf){(float)t->rect.left + 4.0f, (float)t->rect.top, tw > 8.0f ? tw - 8.0f : 0.0f, th},
			               pc->small_font, DRAW_TEXT_SINGLE_LINE, scheme->text);
			continue;
		}
		ui_color fill = tile_colour(model, h, files, file_count, tree, tree_count, t, es);
		if (hov) fill = rt_colour_lerp(fill, rt_rgb(255, 255, 255), 0.18f);
		draw_list_fill_rect(pc->rec, r, ui_color_draw(fill));
		const ui_color border = hov ? scheme->accent : scheme->canvas;
		draw_list_stroke_rect(pc->rec, r, hov ? 2 : 1, ui_color_draw(border));
		if (tw >= 44.0f && th >= 16.0f)
		{
			const draw_color fc = ui_color_draw(fill);
			const float lum = (float)fc.r * 0.299f + (float)fc.g * 0.587f + (float)fc.b * 0.114f;
			const ui_color ink = lum > 118.0f ? rt_rgb(18, 20, 24) : rt_rgb(228, 232, 238);
			paint_text_box(pc, name,
			               (ld_rectf){(float)t->rect.left + 4.0f, (float)t->rect.top + 1.0f, tw - 8.0f, th - 2.0f},
			               pc->small_font, DRAW_TEXT_SINGLE_LINE, ink);
		}
	}
}

static dd_string graph_empty_message(const rt_explore_state* es)
{
	if (es->lens == RT_LENS_CHANGES) return dd_string_cstr("Nothing changed since the checkpoint.");
	switch (es->dep_scope)
	{
	case RT_DEP_TARGETS: return dd_string_cstr("No build targets discovered yet (CMake, Cargo.toml, or .csproj).");
	case RT_DEP_REPOS:
		return dd_string_cstr("Single repository workspace (open a multi-repo folder to view repo graph).");
	case RT_DEP_ACTIVE_FILE:
		return dd_string_cstr("Open a source file (or right-click a node) to view its 1-hop neighborhood.");
	case RT_DEP_INCLUDES:
	case RT_DEP_DSM:
	case RT_DEP_SCOPE_COUNT: return dd_string_cstr("No #include or import edges indexed yet.");
	}
	return dd_string_cstr("No graph data available.");
}

static void paint_graph(const paint_ctx* pc, const ld_sizef size, const dd_block* model, const rt_explore_state* es)
{
	const rt_scheme* scheme = rt_palette_current();
	ensure_graph(model, es, size);
	if (cached_graph_count == 0)
	{
		paint_text_box(pc, graph_empty_message(es),
		               (ld_rectf){16.0f, 16.0f, size.width > 32.0f ? size.width - 32.0f : 1.0f,
		                          size.height > 32.0f ? size.height - 32.0f : 1.0f},
		               pc->font, DRAW_TEXT_MULTILINE_CENTRE, scheme->text_dim);
		return;
	}

	const rt_explore_graph_id gid = current_graph_id(es);
	size_t n_count = 0;
	const rt_explore_dep_node* nodes = rt_explore_graph_nodes(model, gid, &n_count);
	size_t e_count = 0;
	const rt_explore_edge* edges = rt_explore_graph_edges(model, gid, &e_count);

	if (es->lens == RT_LENS_CHANGES && n_count > 0)
	{
		bool col_used[3] = {false, false, false};
		for (size_t i = 0; i < n_count; ++i) col_used[nodes[i].layer <= 2 ? nodes[i].layer : 2] = true;
		int32_t active_cols = 0;
		for (int ci = 0; ci < 3; ++ci)
		{
			if (col_used[ci]) ++active_cols;
		}
		if (active_cols > 0)
		{
			static const char* const col_titles[3] = {"1. Changed Core", "2. Changed Logic", "3. Blast Radius & Tests"};
			const float col_w = (size.width - 28.0f) / (float)active_cols;
			int32_t slot = 0;
			for (int ci = 0; ci < 3; ++ci)
			{
				if (!col_used[ci]) continue;
				const float cx = 14.0f + (float)slot * col_w;
				paint_text_box(pc, dd_string_cstr(col_titles[ci]), (ld_rectf){cx, 4.0f, col_w, 20.0f}, pc->small_font,
				               DRAW_TEXT_SINGLE_LINE_CENTRE, scheme->text_dim);
				++slot;
			}
		}
	}

	uint32_t box_of[EXPLORE_GRAPH_MAX];
	for (size_t i = 0; i < EXPLORE_GRAPH_MAX; ++i) box_of[i] = UINT32_MAX;
	for (size_t i = 0; i < cached_graph_count; ++i)
	{
		if (cached_graph[i].node_index < EXPLORE_GRAPH_MAX) box_of[cached_graph[i].node_index] = (uint32_t)i;
	}

	const int32_t hov_node = hover_graph >= 0 && (size_t)hover_graph < cached_graph_count
	                             ? (int32_t)cached_graph[hover_graph].node_index
	                             : -1;
	for (size_t i = 0; i < e_count; ++i)
	{
		const rt_explore_edge e = edges[i];
		if (e.from >= EXPLORE_GRAPH_MAX || e.to >= EXPLORE_GRAPH_MAX) continue;
		const uint32_t bf = box_of[e.from];
		const uint32_t bt = box_of[e.to];
		if (bf == UINT32_MAX || bt == UINT32_MAX) continue;
		const ld_rectf rf = cached_graph[bf].rect;
		const ld_rectf rt = cached_graph[bt].rect;
		const bool hot = hov_node >= 0 && ((int32_t)e.from == hov_node || (int32_t)e.to == hov_node);
		const ui_color c = e.in_cycle ? rt_rgb(228, 78, 78) : (hot ? scheme->accent : scheme->text_faint);
		const float w = (e.in_cycle || hot) ? 2.0f * pc->scale : 1.0f * pc->scale;
		const ld_pointf p0 = px_point(pc->origin, pc->scale, rf.x + rf.width, rf.y + rf.height * 0.5f);
		const ld_pointf p1 = px_point(pc->origin, pc->scale, rt.x, rt.y + rt.height * 0.5f);
		draw_list_line(pc->rec, p0, p1, w, ui_color_draw(c));
	}

	for (size_t i = 0; i < cached_graph_count; ++i)
	{
		const graph_box gb = cached_graph[i];
		if (gb.node_index >= n_count) continue;
		const rt_explore_dep_node* dn = &nodes[gb.node_index];
		const bool hov = (int32_t)i == hover_graph;
		ui_color bg = scheme->panel;
		ui_color border = dn->in_cycle ? rt_rgb(228, 78, 78) : scheme->hairline;
		if (dn->change_role == RT_CHANGE_CORE) bg = rt_colour_lerp(scheme->panel, rt_rgb(228, 168, 76), 0.25f);
		else if (dn->change_role == RT_CHANGE_IMPL) bg = rt_colour_lerp(scheme->panel, rt_rgb(232, 174, 82), 0.22f);
		else if (dn->change_role == RT_CHANGE_BLAST) bg = rt_colour_lerp(scheme->panel, rt_rgb(58, 148, 194), 0.25f);
		else if (dn->change_role == RT_CHANGE_MISSING_TWIN) border = rt_rgb(226, 94, 88);
		else if (dn->change_role == RT_CHANGE_TEST_UPDATED)
			bg = rt_colour_lerp(scheme->panel, rt_rgb(82, 194, 128), 0.22f);
		if (hov)
		{
			bg = scheme->hover;
			border = scheme->accent;
		}
		const ld_rect r = px_rect(pc->origin, pc->scale, gb.rect.x, gb.rect.y, gb.rect.width, gb.rect.height);
		draw_list_fill_rounded_rect(pc->rec, r, 4, ui_color_draw(bg));
		draw_list_stroke_rounded_rect(pc->rec, r, 4, hov ? 2.0f : 1.0f, ui_color_draw(border));
		const dd_string lbl = rt_explore_text(model, dn->label);
		paint_text_box(pc, lbl,
		               (ld_rectf){gb.rect.x + 4.0f, gb.rect.y + 1.0f,
		                          gb.rect.width > 8.0f ? gb.rect.width - 8.0f : 0.0f,
		                          gb.rect.height > 2.0f ? gb.rect.height - 2.0f : 0.0f},
		               pc->small_font, DRAW_TEXT_SINGLE_LINE_CENTRE, scheme->text);
	}
}

static void paint_dsm(const paint_ctx* pc, const ld_sizef size, const dd_block* model)
{
	const rt_scheme* scheme = rt_palette_current();
	size_t n_count = 0;
	const rt_explore_dep_node* nodes = rt_explore_dsm_nodes(model, &n_count);
	size_t c_count = 0;
	const uint8_t* cells = rt_explore_dsm_cells(model, &c_count);
	if (n_count == 0 || nodes == NULL || cells == NULL || c_count < n_count * n_count)
	{
		paint_text_box(pc, dd_string_cstr("No dependency matrix available yet."),
		               (ld_rectf){16.0f, 16.0f, size.width > 32.0f ? size.width - 32.0f : 1.0f,
		                          size.height > 32.0f ? size.height - 32.0f : 1.0f},
		               pc->font, DRAW_TEXT_MULTILINE_CENTRE, scheme->text_dim);
		return;
	}

	dsm_geo g;
	if (!compute_dsm_geo(size, n_count, &g)) return;

	const rt_explore_head* h = rt_explore_head_of(model);
	const dd_string hdr = h != NULL
	                          ? format_scratch(pc->scratch,
	                                           "Row depends on Column   \xC2\xB7   NCCD %.2f   \xC2\xB7   %u cycles",
	                                           (double)h->nccd, h->cycle_count)
	                          : dd_string_cstr("Row depends on Column");
	paint_text_box(pc, hdr, (ld_rectf){g.inner_left, g.inner_top, g.inner_right - g.inner_left, 16.0f}, pc->small_font,
	               DRAW_TEXT_SINGLE_LINE, scheme->text_dim);

	for (size_t row = 0; row < n_count; ++row)
	{
		const float ry = g.y0 + (float)row * g.cell;
		const bool hot = (int32_t)row == hover_dsm_row || (int32_t)row == hover_dsm_col;
		const ui_color txt_clr = nodes[row].in_cycle ? rt_rgb(232, 112, 112) : (hot ? scheme->text : scheme->text_dim);
		const dd_string lbl = rt_explore_text(model, nodes[row].label);
		const dd_string row_text = format_scratch(pc->scratch, "%2zu %.*s", row + 1, (int)lbl.len, (const char*)lbl.p);
		if (g.cell >= 10.0f)
		{
			paint_text_box(pc, row_text, (ld_rectf){g.inner_left, ry, g.x0 - g.inner_left - 6.0f, g.cell},
			               pc->small_font, DRAW_TEXT_SINGLE_LINE_FAR, txt_clr);
		}
		for (size_t col = 0; col < n_count; ++col)
		{
			const uint8_t v = cells[row * n_count + col];
			const bool cell_hot = (int32_t)row == hover_dsm_row || (int32_t)col == hover_dsm_col;
			ui_color c = row == col ? scheme->frame : scheme->panel;
			if (v == 1) c = rt_rgb(68, 164, 212);
			else if (v == 2) c = rt_rgb(226, 84, 80);
			else if (cell_hot) c = scheme->hover;
			const ld_rect r = px_rect(pc->origin, pc->scale, g.x0 + (float)col * g.cell, ry,
			                          g.cell > 2.0f ? g.cell - 1.0f : g.cell, g.cell > 2.0f ? g.cell - 1.0f : g.cell);
			draw_list_fill_rect(pc->rec, r, ui_color_draw(c));
		}
	}
}

static void paint_hotspots(const paint_ctx* pc, const ld_sizef size, const dd_block* model)
{
	const rt_scheme* scheme = rt_palette_current();
	size_t h_count = 0;
	const rt_explore_hotspot* pts = rt_explore_hotspots(model, &h_count);
	size_t f_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &f_count);
	const ld_rectf plot = hotspot_plot_rect(size);
	const ld_rect pr = px_rect(pc->origin, pc->scale, plot.x, plot.y, plot.width, plot.height);
	draw_list_fill_rect(pc->rec, pr, ui_color_draw(scheme->panel));
	draw_list_stroke_rect(pc->rec, pr, 1, ui_color_draw(scheme->hairline));
	if (pts == NULL || h_count == 0)
	{
		paint_text_box(pc, dd_string_cstr("No hotspot data available yet."), plot, pc->font,
		               DRAW_TEXT_SINGLE_LINE_CENTRE, scheme->text_dim);
		return;
	}

	const rt_explore_head* h = rt_explore_head_of(model);
	const bool has_commits = h != NULL && h->total_commits > 0;
	const dd_string x_axis = dd_string_cstr(has_commits ? "Cognitive Complexity (log) \xE2\x86\x92"
	                                                    : "Size (log bytes) \xE2\x86\x92");
	const dd_string y_axis = dd_string_cstr(has_commits ? "\xE2\x86\x91 Churn / Edits"
	                                                    : "\xE2\x86\x91 Cognitive Complexity");
	paint_text_box(pc, x_axis, (ld_rectf){plot.x, plot.y + plot.height + 4.0f, plot.width, 20.0f}, pc->small_font,
	               DRAW_TEXT_SINGLE_LINE_CENTRE, scheme->text_dim);
	paint_text_box(pc, y_axis, (ld_rectf){plot.x + 4.0f, 4.0f, 220.0f, 20.0f}, pc->small_font, DRAW_TEXT_SINGLE_LINE,
	               scheme->text_dim);
	paint_text_box(pc, dd_string_cstr("High complexity \xC3\x97 churn"),
	               (ld_rectf){plot.x + plot.width * 0.5f + 8.0f, plot.y + 4.0f, plot.width * 0.5f - 16.0f, 18.0f},
	               pc->small_font, DRAW_TEXT_SINGLE_LINE, rt_rgb(226, 128, 118));

	for (size_t i = h_count; i > 0; --i)
	{
		const size_t idx = i - 1;
		const rt_explore_hotspot* pt = &pts[idx];
		const ld_pointf p = hotspot_point_pos(pt, plot);
		const bool hov = (int32_t)idx == hover_hotspot;
		const float rad = hov ? 7.0f : 4.5f;
		const float hs = pt->file_id < f_count ? files[pt->file_id].health_score : 7.0f;
		const ui_color col = hov ? scheme->accent : health_color(hs);
		const ld_rect er = px_rect(pc->origin, pc->scale, p.x - rad, p.y - rad, rad * 2.0f, rad * 2.0f);
		draw_list_fill_ellipse(pc->rec, er, ui_color_draw(col));
		if (hov && pt->file_id < f_count)
		{
			const dd_string fname = rt_explore_text(model, files[pt->file_id].name);
			const dd_string wfn = rt_explore_text(model, files[pt->file_id].worst_fn_name);
			const dd_string lbl = wfn.len != 0 ? format_scratch(pc->scratch, "%.*s \xC2\xB7 %.*s (cx %u)",
			                                                    (int)fname.len, (const char*)fname.p, (int)wfn.len,
			                                                    (const char*)wfn.p, files[pt->file_id].max_complexity)
			                                   : fname;
			const bool flip_left = p.x > plot.x + plot.width - 220.0f;
			const ld_rectf lr = flip_left
			                        ? (ld_rectf){p.x - 240.0f > plot.x + 4.0f ? p.x - 240.0f : plot.x + 4.0f,
			                                     p.y - 9.0f,
			                                     p.x - rad - 6.0f -
			                                         (p.x - 240.0f > plot.x + 4.0f ? p.x - 240.0f : plot.x + 4.0f),
			                                     19.0f}
			                        : (ld_rectf){p.x + rad + 6.0f, p.y - 9.0f,
			                                     (plot.x + plot.width - 4.0f) - (p.x + rad + 6.0f), 19.0f};
			paint_text_box(pc, lbl, lr, pc->small_font, flip_left ? DRAW_TEXT_SINGLE_LINE_FAR : DRAW_TEXT_SINGLE_LINE,
			               scheme->text);
		}
	}
}

static void paint_trends(const paint_ctx* pc, const ld_sizef size)
{
	const rt_app* app = rt_state();
	size_t week_count = 0;
	const rt_trend_week* weeks = rt_trends_weeks(app->trends.trends, &week_count);
	const rt_scheme* scheme = rt_palette_current();
	const ld_rectf plot = hotspot_plot_rect(size);
	const ld_rect pr = px_rect(pc->origin, pc->scale, plot.x, plot.y, plot.width, plot.height);
	draw_list_fill_rect(pc->rec, pr, ui_color_draw(scheme->panel));
	draw_list_stroke_rect(pc->rec, pr, 1, ui_color_draw(scheme->hairline));
	if (weeks == NULL || week_count == 0)
	{
		paint_text_box(pc, dd_string_cstr("No git history for trends."), plot, pc->font, DRAW_TEXT_SINGLE_LINE_CENTRE,
		               scheme->text_dim);
		return;
	}

	paint_text_box(pc, dd_string_cstr("Weekly code churn (green = complexity falling, amber = rising)"),
	               (ld_rectf){plot.x, 4.0f, plot.width, 20.0f}, pc->small_font, DRAW_TEXT_SINGLE_LINE,
	               scheme->text_dim);

	int64_t max_lines = 1;
	for (size_t i = 0; i < week_count; ++i)
	{
		const int64_t total = weeks[i].added + weeks[i].removed;
		if (total > max_lines) max_lines = total;
	}
	const float bw = plot.width / (float)week_count;
	const size_t step = bw > 0.0f && bw < 56.0f ? (size_t)((56.0f + bw - 0.1f) / bw) : 1;
	for (size_t i = 0; i < week_count; ++i)
	{
		const int64_t total = weeks[i].added + weeks[i].removed;
		const float frac = (float)total / (float)max_lines;
		const float bh = frac * (plot.height - 8.0f);
		const bool hov = (int32_t)i == hover_week;
		const ui_color c = hov ? scheme->accent
		                       : (weeks[i].complexity_added > weeks[i].complexity_removed ? rt_rgb(224, 158, 66)
		                                                                                  : rt_rgb(78, 185, 138));
		const ld_rect bar = px_rect(pc->origin, pc->scale, plot.x + (float)i * bw + 2.0f, plot.y + plot.height - bh,
		                            bw > 4.0f ? bw - 4.0f : bw, bh > 2.0f ? bh : 2.0f);
		draw_list_fill_rect(pc->rec, bar, ui_color_draw(c));
		if (i % step == 0 && pc->scratch != NULL)
		{
			dd_string day_lbl = dd_string_make(NULL, 0);
			if (rt_code_format_short_day((int32_t)weeks[i].first_day, pc->scratch, &day_lbl) == DD_OK)
			{
				paint_text_box(pc, day_lbl,
				               (ld_rectf){plot.x + (float)i * bw, plot.y + plot.height + 4.0f, bw * (float)step, 18.0f},
				               pc->small_font, DRAW_TEXT_SINGLE_LINE, scheme->text_dim);
			}
		}
	}
}

// ---- Hit tests & footer -----------------------------------------------------------------------------------------------

static int32_t hit_tile(const ld_pointf at)
{
	for (size_t i = cached_tile_count; i > 0; --i)
	{
		const rt_explore_rect r = cached_tiles[i - 1].rect;
		if (at.x >= (float)r.left && at.x < (float)r.right && at.y >= (float)r.top && at.y < (float)r.bottom)
			return (int32_t)(i - 1);
	}
	return -1;
}

static int32_t hit_graph(const ld_pointf at)
{
	for (size_t i = 0; i < cached_graph_count; ++i)
	{
		const ld_rectf r = cached_graph[i].rect;
		if (at.x >= r.x && at.x < r.x + r.width && at.y >= r.y && at.y < r.y + r.height) return (int32_t)i;
	}
	return -1;
}

static int32_t hit_hotspot(const dd_block* model, const ld_sizef size, const ld_pointf at)
{
	size_t h_count = 0;
	const rt_explore_hotspot* pts = rt_explore_hotspots(model, &h_count);
	if (pts == NULL || h_count == 0) return -1;
	const ld_rectf plot = hotspot_plot_rect(size);
	int32_t best = -1;
	float best_d2 = 100.0f;
	for (size_t i = 0; i < h_count; ++i)
	{
		const ld_pointf p = hotspot_point_pos(&pts[i], plot);
		const float dx = p.x - at.x;
		const float dy = p.y - at.y;
		const float d2 = dx * dx + dy * dy;
		if (d2 <= best_d2)
		{
			best_d2 = d2;
			best = (int32_t)i;
		}
	}
	return best;
}

static void hit_dsm(const dd_block* model, const ld_sizef size, const ld_pointf at, int32_t* out_row, int32_t* out_col)
{
	*out_row = -1;
	*out_col = -1;
	size_t n_count = 0;
	(void)rt_explore_dsm_nodes(model, &n_count);
	dsm_geo g;
	if (!compute_dsm_geo(size, n_count, &g)) return;
	const int32_t col = (int32_t)((at.x - g.x0) / g.cell);
	const int32_t row = (int32_t)((at.y - g.y0) / g.cell);
	if (at.x >= g.x0 && at.y >= g.y0 && col >= 0 && (size_t)col < n_count && row >= 0 && (size_t)row < n_count)
	{
		*out_row = row;
		*out_col = col;
	}
}

static int32_t hit_week(const ld_sizef size, const ld_pointf at)
{
	size_t week_count = 0;
	const rt_trend_week* weeks = rt_trends_weeks(rt_state()->trends.trends, &week_count);
	if (weeks == NULL || week_count == 0) return -1;
	const ld_rectf plot = hotspot_plot_rect(size);
	if (at.x < plot.x || at.x >= plot.x + plot.width || at.y < plot.y || at.y >= plot.y + plot.height) return -1;
	const float bw = plot.width / (float)week_count;
	const int32_t wk = (int32_t)((at.x - plot.x) / bw);
	return wk >= 0 && (size_t)wk < week_count ? wk : -1;
}

static void format_footer(const dd_block* model, const rt_explore_state* es, char* out, const size_t cap)
{
	if (model == NULL)
	{
		put_text(out, cap, dd_string_cstr(es->running ? "Building Explore model..." : "Open a folder to explore."));
		return;
	}
	const rt_explore_head* h = rt_explore_head_of(model);
	size_t f_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &f_count);
	size_t t_count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &t_count);

	if (showing_treemap(es) && hover_tile >= 0 && (size_t)hover_tile < cached_tile_count)
	{
		const rt_explore_tile* t = &cached_tiles[hover_tile];
		if (t->file_id >= 0 && (size_t)t->file_id < f_count)
		{
			const rt_explore_file* f = &files[t->file_id];
			const dd_string rel = rt_explore_text(model, f->rel_path);
			(void)snprintf(out, cap,
			               "%.*s \xC2\xB7 Health %.1f/10 \xC2\xB7 cx %" PRIu32 " \xC2\xB7 Ca %" PRIu32 "/Ce %" PRIu32,
			               (int)rel.len, (const char*)rel.p, (double)f->health_score, (uint32_t)f->max_complexity,
			               f->in_degree, f->out_degree);
			return;
		}
		if (t->node < t_count)
		{
			const rt_explore_node* n = &tree[t->node];
			const dd_string rel = n->rel_path.len != 0 ? rt_explore_text(model, n->rel_path)
			                                           : rt_explore_text(model, n->name);
			(void)snprintf(out, cap, "%.*s \xC2\xB7 %" PRIu32 " files \xC2\xB7 Health %.1f/10 \xC2\xB7 click to zoom",
			               (int)rel.len, (const char*)rel.p, n->file_count, (double)n->avg_health);
			return;
		}
	}
	if (showing_graph(es) && hover_graph >= 0 && (size_t)hover_graph < cached_graph_count)
	{
		size_t n_count = 0;
		const rt_explore_dep_node* nodes = rt_explore_graph_nodes(model, current_graph_id(es), &n_count);
		const uint32_t ni = cached_graph[hover_graph].node_index;
		if (ni < n_count)
		{
			const dd_string lbl = rt_explore_text(model, nodes[ni].label);
			(void)snprintf(out, cap,
			               "%.*s \xC2\xB7 Ca %" PRIu32 " / Ce %" PRIu32 " \xC2\xB7 I=%.2f \xC2\xB7 Health %.1f/10%s",
			               (int)lbl.len, (const char*)lbl.p, nodes[ni].in_degree, nodes[ni].out_degree,
			               (double)nodes[ni].instability, (double)nodes[ni].health_score,
			               nodes[ni].in_cycle ? " \xC2\xB7 IN CYCLE" : "");
			return;
		}
	}
	if (showing_dsm(es) && hover_dsm_row >= 0)
	{
		size_t n_count = 0;
		const rt_explore_dep_node* nodes = rt_explore_dsm_nodes(model, &n_count);
		if ((size_t)hover_dsm_row < n_count)
		{
			const dd_string rn = rt_explore_text(model, nodes[hover_dsm_row].label);
			(void)snprintf(out, cap, "%.*s \xC2\xB7 Ca %" PRIu32 " / Ce %" PRIu32 " \xC2\xB7 Health %.1f/10",
			               (int)rn.len, (const char*)rn.p, nodes[hover_dsm_row].in_degree,
			               nodes[hover_dsm_row].out_degree, (double)nodes[hover_dsm_row].health_score);
			return;
		}
	}
	if (es->lens == RT_LENS_HOTSPOTS && hover_hotspot >= 0)
	{
		size_t h_count = 0;
		const rt_explore_hotspot* pts = rt_explore_hotspots(model, &h_count);
		if ((size_t)hover_hotspot < h_count && pts[hover_hotspot].file_id < f_count)
		{
			const rt_explore_file* f = &files[pts[hover_hotspot].file_id];
			const dd_string rel = rt_explore_text(model, f->rel_path);
			(void)snprintf(out, cap,
			               "Hotspot: %.*s \xC2\xB7 cx %" PRIu32 " \xC2\xB7 Health %.1f/10 \xC2\xB7 %" PRIu32 " commits",
			               (int)rel.len, (const char*)rel.p, (uint32_t)f->max_complexity, (double)f->health_score,
			               f->commits);
			return;
		}
	}
	const dd_string root = zoom_node < t_count && tree[zoom_node].rel_path.len != 0
	                           ? rt_explore_text(model, tree[zoom_node].rel_path)
	                           : rt_explore_text(model, h->root_name);
	(void)snprintf(out, cap,
	               "%.*s \xC2\xB7 %zu files \xC2\xB7 Health: hotspots %.1f, by size %.1f \xC2\xB7 %" PRIu32 " cycles",
	               (int)root.len, (const char*)root.p, f_count, (double)h->hotspot_health,
	               (double)h->line_weighted_health, h->cycle_count);
}

static void bind_timeline(const dd_block* model)
{
	rt_explore_view_block* v = &explore_view;
	if (!ui_view_shown(&v->view)) return;
	size_t day_count = 0;
	const rt_explore_day* days = model != NULL ? rt_explore_days(model, &day_count) : NULL;
	const rt_explore_head* h = rt_explore_head_of(model);
	const bool has_uncommitted = h != NULL && (h->uncommitted_files != 0 || h->changes.total_changed_files != 0);
	size_t total = 0;
	if (!dd_add_size(day_count, has_uncommitted ? 1u : 0u, &total) || total > UINT32_MAX ||
	    (day_count != 0 && days == NULL))
	{
		rt_flow_message(dd_string_cstr("Could not show the Explore timeline."));
		return;
	}
	dd_arena next;
	dd_arena_init_growable(&next, rt_alloc(), 16 * 1024);
	dd_arena* arena = &next;
	rt_explore_tl_record* records = total == 0
	                                    ? NULL
	                                    : dd_arena_array(arena, total, sizeof *records, _Alignof(rt_explore_tl_record));
	if (total != 0 && records == NULL)
	{
		rt_flow_message(dd_string_cstr("Could not show the Explore timeline."));
		dd_arena_free(&next);
		return;
	}
	uint32_t n = 0;
	if (has_uncommitted)
	{
		rt_explore_tl_record* r = &records[n++];
		r->key = EXPLORE_TIMELINE_UNCOMMITTED_KEY;
		r->title = dd_string_cstr("Working tree");
		const dd_slice_u8 bbuf = dd_arena_bytes(arena, 48);
		if (bbuf.p != NULL)
		{
			const int len = snprintf((char*)bbuf.p, bbuf.len, "%" PRIu32 " files", h->changes.total_changed_files);
			r->badge = len > 0 ? dd_string_make(bbuf.p, (size_t)len) : dd_string_make(NULL, 0);
		}
		r->state = rt_sidebar_item_state(hover_tl_key == r->key, hover_tl_key == r->key, false);
	}
	for (size_t i = 0; i < day_count; ++i)
	{
		const rt_explore_day* d = &days[i];
		rt_explore_tl_record* r = &records[n++];
		r->key = (uint64_t)d->day + 2;
		(void)rt_code_format_day((int32_t)d->day, arena, &r->title);
		const dd_slice_u8 bbuf = dd_arena_bytes(arena, 48);
		if (bbuf.p != NULL)
		{
			const int len = d->from_git
			                    ? snprintf((char*)bbuf.p, bbuf.len, "%" PRIu32 "c +%" PRId64, d->commits, d->added)
			                    : snprintf((char*)bbuf.p, bbuf.len, "%" PRIu32 "f", d->file_count);
			r->badge = len > 0 ? dd_string_make(bbuf.p, (size_t)len) : dd_string_make(NULL, 0);
		}
		r->state = rt_sidebar_item_state(hover_tl_key == r->key, hover_tl_key == r->key, false);
	}
	// libdesktop can measure the old rows while installing the new ones.
	if (ui_bind(&v->view, RT_EXPLORE_TIMELINE,
	            (ui_binding){.fields = timeline_fields,
	                         .field_count = (uint32_t)(sizeof timeline_fields / sizeof timeline_fields[0]),
	                         .records = records,
	                         .count = n,
	                         .stride = (uint32_t)sizeof(rt_explore_tl_record)}) == DD_OK)
	{
		dd_arena_free(&tl_arena);
		tl_arena = next;
	}
	else
	{
		dd_arena_free(&next);
		rt_flow_message(dd_string_cstr("Could not show the Explore timeline."));
	}
}

// ---- Public API -------------------------------------------------------------------------------------------------------

void rt_explore_view_init(void)
{
	rt_explore_view_block* v = &explore_view;
	memset(v, 0, sizeof *v);
	v->view.def = explore_def;
	v->view.count = (uint32_t)(sizeof explore_def / sizeof explore_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("explore");
	v->canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_KEYS | UI_CANVAS_SNAPSHOT;
	v->canvas.cursor = UI_CURSOR_ARROW;
}

ui_view* rt_explore_view_view(void)
{
	return &explore_view.view;
}

static uint32_t lens_tab_id(const rt_explore_lens lens)
{
	switch (lens)
	{
	case RT_LENS_CHANGES: return RT_EXPLORE_TAB_CHANGES;
	case RT_LENS_DEPENDENCIES: return RT_EXPLORE_TAB_DEPS;
	case RT_LENS_HOTSPOTS: return RT_EXPLORE_TAB_HOTSPOTS;
	case RT_LENS_TRENDS: return RT_EXPLORE_TAB_TRENDS;
	case RT_LENS_MAP:
	case RT_LENS_COUNT: return RT_EXPLORE_TAB_MAP;
	}
	return RT_EXPLORE_TAB_MAP;
}

static uint32_t color_tab_id(const rt_explore_color color)
{
	switch (color)
	{
	case RT_COLOR_HEAT: return RT_EXPLORE_COL_HEAT;
	case RT_COLOR_HEALTH: return RT_EXPLORE_COL_HEALTH;
	case RT_COLOR_GIT: return RT_EXPLORE_COL_GIT;
	case RT_COLOR_FINDINGS: return RT_EXPLORE_COL_FINDINGS;
	case RT_COLOR_LANGUAGE:
	case RT_COLOR_COUNT: return RT_EXPLORE_COL_LANG;
	}
	return RT_EXPLORE_COL_LANG;
}

static uint32_t scope_tab_id(const rt_explore_dep_scope scope)
{
	switch (scope)
	{
	case RT_DEP_ACTIVE_FILE: return RT_EXPLORE_DEP_FILE;
	case RT_DEP_REPOS: return RT_EXPLORE_DEP_REPOS;
	case RT_DEP_TARGETS: return RT_EXPLORE_DEP_TARGETS;
	case RT_DEP_DSM: return RT_EXPLORE_DEP_DSM;
	case RT_DEP_INCLUDES:
	case RT_DEP_SCOPE_COUNT: return RT_EXPLORE_DEP_INC;
	}
	return RT_EXPLORE_DEP_INC;
}

// Both sizes read the same choices: the labels immediately following each tabs row.
static void bind_picker(ui_view* view, uint32_t picker, uint32_t tabs, rt_explore_choice* choices, size_t capacity)
{
	static const ui_field fields[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U32, .at = offsetof(rt_explore_choice, key)},
		{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(rt_explore_choice, title)},
	};
	const ui_def* row = ui_def_find(view, tabs);
	ui_dropdown_state* state = ui_state(view, picker);
	const ui_tabs_state* selection = ui_state(view, tabs);
	if (row->children > capacity) return;
	if (state->binding.records == NULL || choices[0].key != row[1].id)
	{
		for (uint32_t i = 0; i < row->children; ++i) choices[i] = (rt_explore_choice){row[i + 1].id, row[i + 1].text};
		const ui_binding binding = {.fields = fields,
		                            .field_count = 2,
		                            .records = choices,
		                            .count = row->children,
		                            .stride = sizeof *choices};
		if (ui_bind(view, picker, binding) != DD_OK)
		{
			rt_flow_message(dd_string_cstr("Could not show the Explore choices."));
			return;
		}
	}
	state->key = selection->selected;
}

static const uint32_t option_tabs[] = {RT_EXPLORE_COLORS, RT_EXPLORE_CHANGES_MODE, RT_EXPLORE_DEP_SCOPES, 0};

static void fit_explore(rt_explore_view_block* v)
{
	const rt_explore_state* es = &rt_state()->explore;
	const bool up = showing_treemap(es) && zoom_node != 0;
	const bool timeline = es->lens == RT_LENS_MAP || es->lens == RT_LENS_HOTSPOTS;
	const int options = v->options.shown == 1 ? 260 : 392;
	const rt_bar_part parts[] = {
		{RT_EXPLORE_OPTIONS, RT_EXPLORE_OPTION_PICKER, options, 144, option_tabs[v->options.shown] != 0},
		{RT_EXPLORE_LENSES, RT_EXPLORE_LENS_PICKER, 440, 148, true},
		{RT_EXPLORE_TIMELINE_BTN, RT_EXPLORE_TIMELINE_ICON, 100, 38, timeline},
	};
	ui_show(&v->view, RT_EXPLORE_UP, up);
	rt_bar_fit(&v->view, 16 + 12 + (up ? 56.0f : 0.0f), parts, sizeof parts / sizeof parts[0]);
	ui_show(&v->view, RT_EXPLORE_SPACE,
	        (v->lens_picker.control.flags & UI_HIDDEN) != 0 && (v->option_picker.control.flags & UI_HIDDEN) != 0);
	const rt_bar_part footer[] = {{RT_EXPLORE_LEGEND, 0, 192, 0, true}};
	rt_bar_fit(&v->view, 20 + 12 + 280, footer, 1);
}

void rt_explore_view_sync(const uint32_t bits)
{
	if ((bits & RT_INVALID_EXPLORE) == 0) return;
	rt_explore_view_block* v = &explore_view;
	const rt_explore_state* es = &rt_state()->explore;
	const dd_block* model = rt_explore_model();

	v->lenses.selected = lens_tab_id(es->lens);
	v->colors.selected = color_tab_id(es->color);
	v->changes_mode.selected = changes_as_map ? RT_EXPLORE_CHG_MAP : RT_EXPLORE_CHG_GRAPH;
	v->dep_scopes.selected = scope_tab_id(es->dep_scope);
	v->options.shown = es->lens == RT_LENS_MAP            ? 0u
	                   : es->lens == RT_LENS_CHANGES      ? 1u
	                   : es->lens == RT_LENS_DEPENDENCIES ? 2u
	                                                      : 3u;
	v->timeline_btn.checked = timeline_shown ? 1u : 0u;
	v->timeline_icon.checked = v->timeline_btn.checked;

	const rt_explore_head* h = rt_explore_head_of(model);
	if (h != NULL && es->lens == RT_LENS_CHANGES)
	{
		const rt_explore_briefing* cb = &h->changes;
		size_t blast = 0;
		(void)rt_explore_blast_files(model, &blast);
		(void)snprintf(v->briefing_text, sizeof v->briefing_text,
		               "%" PRIu32 " changed (+%" PRId64 " \xE2\x88\x92%" PRId64 ") \xC2\xB7 %zu blast \xC2\xB7 %" PRIu32
		               " in cycles \xC2\xB7 %" PRIu32 " missing tests \xC2\xB7 Hotspot health %.1f",
		               cb->total_changed_files, cb->total_added, cb->total_removed, blast, cb->changed_in_cycles,
		               cb->missing_test_count, (double)h->hotspot_health);
	}
	else
	{
		v->briefing_text[0] = '\0';
	}
	format_footer(model, es, v->footer_text, sizeof v->footer_text);
	put_text(v->legend_text, sizeof v->legend_text, dd_string_cstr("Esc: code  Backspace: up"));

	if (!ui_view_shown(&v->view)) return;
	bind_picker(&v->view, RT_EXPLORE_LENS_PICKER, RT_EXPLORE_LENSES, v->lens_choices,
	            sizeof v->lens_choices / sizeof v->lens_choices[0]);
	const uint32_t tabs = option_tabs[v->options.shown];
	if (tabs != 0)
		bind_picker(&v->view, RT_EXPLORE_OPTION_PICKER, tabs, v->option_choices,
		            sizeof v->option_choices / sizeof v->option_choices[0]);
	fit_explore(v);
	ui_show(&v->view, RT_EXPLORE_BRIEFING, es->lens == RT_LENS_CHANGES);
	ui_show(&v->view, RT_EXPLORE_TIMELINE, timeline_visible(es));
	bind_timeline(model);
	ui_update_view(&v->view);
}

static void on_canvas_click(const ld_pointf at)
{
	const dd_block* model = rt_explore_model();
	const rt_explore_state* es = &rt_state()->explore;
	if (model == NULL) return;
	size_t f_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &f_count);

	if (showing_treemap(es))
	{
		const int32_t idx = hit_tile(at);
		if (idx < 0 || (size_t)idx >= cached_tile_count) return;
		const rt_explore_tile t = cached_tiles[idx];
		if (t.file_id >= 0 && (size_t)t.file_id < f_count)
		{
			const dd_string path = rt_explore_text(model, files[t.file_id].path);
			if (es->lens == RT_LENS_CHANGES)
			{
				rt_flow_record();
				if (rt_changes_show(path, false) == DD_OK) rt_explore_show(false);
			}
			else if (rt_flow_open_path(path, 0, 0) == DD_OK) rt_explore_show(false);
		}
		else
		{
			rt_flow_record();
			rt_explore_view_zoom_to(t.node);
		}
		return;
	}
	if (showing_graph(es))
	{
		const int32_t idx = hit_graph(at);
		if (idx < 0 || (size_t)idx >= cached_graph_count) return;
		size_t n_count = 0;
		const rt_explore_dep_node* nodes = rt_explore_graph_nodes(model, current_graph_id(es), &n_count);
		const uint32_t ni = cached_graph[idx].node_index;
		if (ni < n_count && nodes[ni].file_id >= 0 && (size_t)nodes[ni].file_id < f_count)
		{
			const dd_string path = rt_explore_text(model, files[nodes[ni].file_id].path);
			rt_flow_record();
			(void)rt_explore_set_focus(path);
			rt_explore_set_lens(RT_LENS_DEPENDENCIES);
			rt_explore_set_dep_scope(RT_DEP_ACTIVE_FILE);
			(void)rt_explore_build();
		}
		return;
	}
	if (es->lens == RT_LENS_HOTSPOTS)
	{
		const int32_t idx = hit_hotspot(model,
		                                explore_view.canvas.control.bounds.width > 0.0f
		                                    ? (ld_sizef){explore_view.canvas.control.bounds.width,
		                                                 explore_view.canvas.control.bounds.height}
		                                    : (ld_sizef){0, 0},
		                                at);
		size_t h_count = 0;
		const rt_explore_hotspot* pts = rt_explore_hotspots(model, &h_count);
		if (idx >= 0 && (size_t)idx < h_count && pts[idx].file_id < f_count)
		{
			const dd_string path = rt_explore_text(model, files[pts[idx].file_id].path);
			if (rt_flow_open_path(path, 0, 0) == DD_OK) rt_explore_show(false);
		}
	}
}

static uint32_t answer_snapshot(ui_reply* reply)
{
	const dd_block* model = rt_explore_model();
	const rt_explore_state* es = &rt_state()->explore;
	if (model == NULL) return UI_ANSWERED;
	if (showing_treemap(es))
	{
		size_t t_count = 0;
		const rt_explore_node* tree = rt_explore_tree(model, &t_count);
		for (size_t i = 0; i < cached_tile_count; ++i)
		{
			const rt_explore_tile t = cached_tiles[i];
			if (t.node >= t_count) continue;
			const ui_access_node node = {
				.key = (uint64_t)t.node + 1,
				.state = UI_STATE_FOCUSABLE,
				.name = rt_explore_text(model, tree[t.node].name),
				.bounds = {(float)t.rect.left, (float)t.rect.top, (float)(t.rect.right - t.rect.left),
			               (float)(t.rect.bottom - t.rect.top)},
				.role = (uint32_t)(t.file_id >= 0 ? UI_ROLE_BUTTON : UI_ROLE_GROUP),
				.parent = UINT32_MAX,
			};
			if (ui_reply_node(reply, &node) != DD_OK) break;
		}
	}
	else if (showing_graph(es))
	{
		size_t n_count = 0;
		const rt_explore_dep_node* nodes = rt_explore_graph_nodes(model, current_graph_id(es), &n_count);
		for (size_t i = 0; i < cached_graph_count; ++i)
		{
			const uint32_t ni = cached_graph[i].node_index;
			if (ni >= n_count) continue;
			const ui_access_node node = {
				.key = (uint64_t)ni + 1,
				.state = UI_STATE_FOCUSABLE,
				.name = rt_explore_text(model, nodes[ni].label),
				.bounds = cached_graph[i].rect,
				.role = (uint32_t)UI_ROLE_BUTTON,
				.parent = UINT32_MAX,
			};
			if (ui_reply_node(reply, &node) != DD_OK) break;
		}
	}
	return UI_ANSWERED;
}

uint32_t rt_explore_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	rt_explore_view_block* v = &explore_view;
	const rt_explore_state* es = &rt_state()->explore;
	if (e->type == UI_EV_OPENED)
	{
		rt_explore_view_sync(RT_INVALID_ALL);
		return UI_DONE;
	}
	if (e->type == UI_EV_RESIZED)
	{
		fit_explore(v);
		return UI_DONE;
	}
	if (e->type == UI_EV_SELECT)
	{
		const bool lens = e->id == RT_EXPLORE_LENS_PICKER;
		const bool option = e->id == RT_EXPLORE_OPTION_PICKER;
		const uint32_t tabs = lens ? RT_EXPLORE_LENSES : option ? option_tabs[v->options.shown] : e->id;
		const int64_t selected = lens || option ? (int64_t)e->item : e->in.value;
		if (tabs == RT_EXPLORE_LENSES)
		{
			switch (selected)
			{
			case RT_EXPLORE_TAB_MAP: rt_explore_set_lens(RT_LENS_MAP); break;
			case RT_EXPLORE_TAB_CHANGES: rt_explore_set_lens(RT_LENS_CHANGES); break;
			case RT_EXPLORE_TAB_DEPS: rt_explore_set_lens(RT_LENS_DEPENDENCIES); break;
			case RT_EXPLORE_TAB_HOTSPOTS: rt_explore_set_lens(RT_LENS_HOTSPOTS); break;
			case RT_EXPLORE_TAB_TRENDS: rt_explore_set_lens(RT_LENS_TRENDS); break;
			default: break;
			}
			clear_hover();
			return UI_DONE;
		}
		if (tabs == RT_EXPLORE_COLORS)
		{
			switch (selected)
			{
			case RT_EXPLORE_COL_LANG: rt_explore_set_color(RT_COLOR_LANGUAGE); break;
			case RT_EXPLORE_COL_HEAT: rt_explore_set_color(RT_COLOR_HEAT); break;
			case RT_EXPLORE_COL_HEALTH: rt_explore_set_color(RT_COLOR_HEALTH); break;
			case RT_EXPLORE_COL_GIT: rt_explore_set_color(RT_COLOR_GIT); break;
			case RT_EXPLORE_COL_FINDINGS: rt_explore_set_color(RT_COLOR_FINDINGS); break;
			default: break;
			}
			return UI_DONE;
		}
		if (tabs == RT_EXPLORE_CHANGES_MODE)
		{
			rt_explore_view_set_changes_as_map(selected == RT_EXPLORE_CHG_MAP);
			return UI_DONE;
		}
		if (tabs == RT_EXPLORE_DEP_SCOPES)
		{
			switch (selected)
			{
			case RT_EXPLORE_DEP_INC: rt_explore_set_dep_scope(RT_DEP_INCLUDES); break;
			case RT_EXPLORE_DEP_FILE: rt_explore_set_dep_scope(RT_DEP_ACTIVE_FILE); break;
			case RT_EXPLORE_DEP_REPOS: rt_explore_set_dep_scope(RT_DEP_REPOS); break;
			case RT_EXPLORE_DEP_TARGETS: rt_explore_set_dep_scope(RT_DEP_TARGETS); break;
			case RT_EXPLORE_DEP_DSM: rt_explore_set_dep_scope(RT_DEP_DSM); break;
			default: break;
			}
			clear_hover();
			return UI_DONE;
		}
		if (e->id == RT_EXPLORE_TIMELINE)
		{
			hover_tl_key = e->in.selection.focus;
			return UI_DONE;
		}
	}
	if (e->type == UI_EV_OPEN && e->id == RT_EXPLORE_TIMELINE)
	{
		if (e->item == EXPLORE_TIMELINE_UNCOMMITTED_KEY)
		{
			rt_flow_record();
			rt_explore_show(false);
			rt_sidebar_select(RT_TAB_REVIEW);
		}
		else if (e->item >= 2)
		{
			rt_flow_record();
			rt_explore_show(false);
			rt_explore_wire_set_day((int32_t)(e->item - 2));
			rt_sidebar_select(RT_TAB_FILES);
		}
		return UI_DONE;
	}
	if (e->type == UI_EV_PRESS || e->type == UI_EV_TOGGLE)
	{
		if (e->id == RT_EXPLORE_UP)
		{
			rt_explore_view_zoom_out();
			return UI_DONE;
		}
		if (e->id == RT_EXPLORE_TIMELINE_BTN || e->id == RT_EXPLORE_TIMELINE_ICON)
		{
			rt_explore_view_set_timeline_shown(!timeline_shown);
			return UI_DONE;
		}
	}
	if (e->id == RT_EXPLORE_CANVAS)
	{
		if (e->type == UI_EV_PAINT)
		{
			draw_recorder* rec = e->in.paint.rec;
			const ld_rect px = e->in.paint.pixels;
			const float scale = e->in.paint.scale > 0.0f ? e->in.paint.scale : 1.0f;
			const ld_sizef size = {(float)(px.right - px.left) / scale, (float)(px.bottom - px.top) / scale};
			draw_list_clear(rec, px, ui_color_draw(rt_palette_current()->canvas));
			const dd_block* model = rt_explore_model();
			if (model != NULL)
			{
				const paint_ctx pc = {
					.rec = rec,
					.text = e->in.paint.text,
					.scratch = e->in.paint.scratch,
					.font = make_canvas_font(e->in.paint.text, scale, 12.0f, 400),
					.small_font = make_canvas_font(e->in.paint.text, scale, 10.5f, 400),
					.origin = px,
					.scale = scale,
				};
				if (showing_treemap(es)) paint_treemap(&pc, size, model, es);
				else if (showing_graph(es)) paint_graph(&pc, size, model, es);
				else if (showing_dsm(es)) paint_dsm(&pc, size, model);
				else if (es->lens == RT_LENS_HOTSPOTS) paint_hotspots(&pc, size, model);
				else if (es->lens == RT_LENS_TRENDS) paint_trends(&pc, size);
			}
			return UI_DONE;
		}
		if (e->type == UI_EV_POINTER)
		{
			if (e->id == 0)
			{
				return UI_DEFAULT;
			}
			const ui_input* in = &e->in.input;
			const ld_sizef size = {v->canvas.control.bounds.width, v->canvas.control.bounds.height};
			const dd_block* model = rt_explore_model();
			if (in->kind == UI_IN_POINTER_LEAVE)
			{
				clear_hover();
				format_footer(model, es, v->footer_text, sizeof v->footer_text);
				ui_update(&v->view, RT_EXPLORE_FOOTER);
				ui_update(&v->view, RT_EXPLORE_CANVAS);
				return UI_DONE;
			}
			if (in->kind == UI_IN_POINTER_MOVE)
			{
				clear_hover();
				if (model != NULL)
				{
					if (showing_treemap(es)) hover_tile = hit_tile(in->at);
					else if (showing_graph(es)) hover_graph = hit_graph(in->at);
					else if (showing_dsm(es)) hit_dsm(model, size, in->at, &hover_dsm_row, &hover_dsm_col);
					else if (es->lens == RT_LENS_HOTSPOTS) hover_hotspot = hit_hotspot(model, size, in->at);
					else if (es->lens == RT_LENS_TRENDS) hover_week = hit_week(size, in->at);
				}
				format_footer(model, es, v->footer_text, sizeof v->footer_text);
				ui_update(&v->view, RT_EXPLORE_FOOTER);
				ui_update(&v->view, RT_EXPLORE_CANVAS);
				return UI_DONE;
			}
			if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
			{
				on_canvas_click(in->at);
				return UI_DONE;
			}
			if (in->kind == UI_IN_WHEEL && (es->lens == RT_LENS_MAP || es->lens == RT_LENS_HOTSPOTS))
			{
				return UI_DEFAULT;
			}
		}
		if (e->type == UI_EV_KEY && e->in.input.kind == UI_IN_KEY_DOWN)
		{
			if (e->in.input.key == UI_KEY_ESCAPE)
			{
				if (showing_treemap(es) && zoom_node != 0) rt_explore_view_zoom_out();
				else
				{
					rt_flow_record();
					rt_explore_show(false);
				}
				return UI_DONE;
			}
			if (e->in.input.key == UI_KEY_BACKSPACE && showing_treemap(es))
			{
				rt_explore_view_zoom_out();
				return UI_DONE;
			}
		}
		if (e->type == UI_Q_SNAPSHOT) return answer_snapshot(reply);
	}
	return rt_ui_common(view, e, reply);
}

void rt_explore_view_set_changes_as_map(const bool as_map)
{
	if (changes_as_map == as_map) return;
	changes_as_map = as_map;
	cached_tiles_model = NULL;
	cached_graph_model = NULL;
	clear_hover();
	rt_flow_invalidate(RT_INVALID_EXPLORE);
}

bool rt_explore_view_changes_as_map(void)
{
	return changes_as_map;
}

void rt_explore_view_zoom_to(const uint32_t node)
{
	const dd_block* model = rt_explore_model();
	size_t t_count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &t_count);
	if (model == NULL || node >= t_count || tree[node].file_id >= 0) return;
	rt_explore_view_zoom_to_folder(node == 0 ? (dd_string){0} : rt_explore_text(model, tree[node].rel_path));
}

void rt_explore_view_zoom_out(void)
{
	const dd_block* model = rt_explore_model();
	size_t t_count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &t_count);
	if (model == NULL || zoom_node == 0 || zoom_node >= t_count) return;
	rt_flow_record();
	rt_explore_view_zoom_to(tree[zoom_node].parent >= 0 ? (uint32_t)tree[zoom_node].parent : 0u);
}

dd_string rt_explore_view_zoom_folder(void)
{
	return dd_string_make(zoom_folder, zoom_folder_len);
}

void rt_explore_view_zoom_to_folder(const dd_string folder)
{
	if (folder.len > sizeof zoom_folder)
	{
		rt_flow_message(dd_string_cstr("The Explore folder path is too long."));
		return;
	}
	if (folder.len != 0) memmove(zoom_folder, folder.p, folder.len);
	zoom_folder_len = folder.len;
	rt_explore_view_model_changed();
	rt_flow_invalidate(RT_INVALID_EXPLORE | RT_INVALID_TITLE | RT_INVALID_STATUS);
}

void rt_explore_view_model_changed(void)
{
	zoom_node = 0;
	cached_tile_count = 0;
	cached_graph_count = 0;
	cached_tiles_model = NULL;
	cached_graph_model = NULL;
	clear_hover();
	const dd_string folder = rt_explore_view_zoom_folder();
	if (folder.len == 0) return;

	const dd_block* model = rt_explore_model();
	size_t t_count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &t_count);
	for (size_t i = 1; i < t_count; ++i)
	{
		if (tree[i].file_id < 0 && rt_path_compare(rt_explore_text(model, tree[i].rel_path), folder) == 0)
		{
			zoom_node = (uint32_t)i;
			return;
		}
	}
}

void rt_explore_view_set_timeline_shown(const bool shown)
{
	if (timeline_shown == shown) return;
	timeline_shown = shown;
	cached_tiles_model = NULL;
	cached_graph_model = NULL;
	clear_hover();
	rt_flow_invalidate(RT_INVALID_EXPLORE);
}

bool rt_explore_view_timeline_shown(void)
{
	return timeline_shown;
}

dd_string rt_explore_view_status_text(void)
{
	return dd_string_cstr(explore_view.footer_text);
}

void rt_explore_view_free(void)
{
	if (view_arena_ready)
	{
		dd_arena_free(&view_arena);
		view_arena_ready = false;
	}
	dd_arena_free(&tl_arena);
	cached_tile_count = 0;
	cached_graph_count = 0;
	cached_tiles_model = NULL;
	cached_graph_model = NULL;
}
