// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The sidebar (sidebar_nav.h): its tabs - Review, Files and Search - over the page the tab chose, as one view.
// The pages' collections are the modules' (rt_tree.c, rt_searchview.c, rt_queue.c); this file holds the
// definition, the dispatch of the view's events to them, the Sidebar Overview charts canvas, and the sync.
#include "rt_sidebar.h"

#include "rt_app.h"
#include "rt_changes.h"
#include "rt_code.h"
#include "rt_explore.h"
#include "rt_explore_model.h"
#include "rt_explore_view.h"
#include "rt_flow.h"
#include "rt_palette.h"
#include "rt_queue.h"
#include "rt_searchview.h"
#include "rt_tree.h"
#include "rt_ui.h"

#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/sys/log.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

// clang-format off
static const ui_def sidebar_def[] = {
	{.kind = UI_COLUMN, .children = 2, .id = RT_SIDE_COLUMN, .state = offsetof(rt_sidebar_view, column)},
	{.kind = UI_TABS, .children = 3, .id = RT_SIDE_TABS, .state = offsetof(rt_sidebar_view, tabs), .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = RT_SIDE_TAB_REVIEW, .text = DD_STR("Review")},
	{.kind = UI_LABEL, .id = RT_SIDE_TAB_FILES, .text = DD_STR("Files")},
	{.kind = UI_LABEL, .id = RT_SIDE_TAB_SEARCH, .text = DD_STR("Search")},
	{.kind = UI_SWITCH, .children = 3, .id = RT_SIDE_PAGES, .grow = 1, .state = offsetof(rt_sidebar_view, pages)},
	// RT_TAB_FILES: the Sidebar Overview charts, optional filter chip and workspace tree
	{.kind = UI_SCROLL, .children = 1, .id = RT_SIDE_FILES_SCROLL, .grow = 1,
	 .state = offsetof(rt_sidebar_view, files_scroll), .text = DD_STR("Files panel"), .flags = UI_SCROLL_SPLIT_RAIL},
	{.kind = UI_COLUMN, .children = 3},
	{.kind = UI_CANVAS, .id = RT_SIDE_OVERVIEW, .height = 220, .state = offsetof(rt_sidebar_view, overview),
	 .text = DD_STR("Sidebar overview")},
	{.kind = UI_ROW, .children = 2, .id = RT_SIDE_FILTER, .height = 24, .pad_x = 8, .gap = 4, .align = UI_ALIGN_CENTRE,
	 .state = offsetof(rt_sidebar_view, filter_row), .flags = UI_PANEL | UI_HIDDEN},
	{.kind = UI_LABEL, .id = RT_SIDE_FILTER_LABEL, .grow = 1, .state = offsetof(rt_sidebar_view, filter_label),
	 .buffer = offsetof(rt_sidebar_view, filter_text), .capacity = sizeof(((rt_sidebar_view*)0)->filter_text),
	 .style = UI_TEXT_SMALL},
	{.kind = UI_BUTTON, .id = RT_SIDE_FILTER_CLEAR, .width = 20, .height = 20,
	 .state = offsetof(rt_sidebar_view, filter_clear), .icon = RT_ICON_CLOSE, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS},
	{.kind = UI_TREE, .id = RT_SIDE_FILES, .state = offsetof(rt_sidebar_view, files),
	 .buffer = offsetof(rt_sidebar_view, rename_text), .capacity = sizeof(((rt_sidebar_view*)0)->rename_text),
	 .text = DD_STR("Files"), .flags = UI_DRAG | UI_DROP | UI_SCROLL_CONTENT},
	// RT_TAB_SEARCH: the query, the count and the results
	{.kind = UI_COLUMN, .children = 2, .grow = 1},
	{.kind = UI_COLUMN, .children = 2, .pad = 4, .gap = 4},
	{.kind = UI_EDIT, .id = RT_SIDE_QUERY, .state = offsetof(rt_sidebar_view, query),
	 .buffer = offsetof(rt_sidebar_view, query_text), .capacity = sizeof(((rt_sidebar_view*)0)->query_text),
	 .extra = offsetof(rt_sidebar_view, query_undo), .extra_capacity = sizeof(((rt_sidebar_view*)0)->query_undo),
	 .text = DD_STR("Search in files")},
	{.kind = UI_LABEL, .id = RT_SIDE_SEARCH_COUNT, .state = offsetof(rt_sidebar_view, search_count),
	 .buffer = offsetof(rt_sidebar_view, search_count_text), .capacity = sizeof(((rt_sidebar_view*)0)->search_count_text)},
	{.kind = UI_SCROLL, .children = 1, .id = RT_SIDE_RESULTS_SCROLL, .grow = 1,
	 .state = offsetof(rt_sidebar_view, results_scroll), .flags = UI_SCROLL_SPLIT_RAIL},
	{.kind = UI_TREE, .id = RT_SIDE_RESULTS, .state = offsetof(rt_sidebar_view, results),
	 .text = DD_STR("Search results"), .flags = UI_SCROLL_CONTENT},
	// RT_TAB_REVIEW: the summary, then the queue
	{.kind = UI_COLUMN, .children = 2, .grow = 1},
	{.kind = UI_LABEL, .id = RT_SIDE_REVIEW_SUMMARY, .pad = 4, .state = offsetof(rt_sidebar_view, review_summary),
	 .buffer = offsetof(rt_sidebar_view, review_summary_text), .capacity = sizeof(((rt_sidebar_view*)0)->review_summary_text)},
	{.kind = UI_SCROLL, .children = 1, .id = RT_SIDE_REVIEW_SCROLL, .grow = 1,
	 .state = offsetof(rt_sidebar_view, review_scroll), .flags = UI_SCROLL_SPLIT_RAIL},
	{.kind = UI_TREE, .id = RT_SIDE_REVIEW, .state = offsetof(rt_sidebar_view, review),
	 .text = DD_STR("Review"), .flags = UI_SCROLL_CONTENT},
};

static const ui_field tree_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(rt_side_record, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, title)},
	{.use = UI_USE_BADGE, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, badge)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(rt_side_record, icon)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(rt_side_record, state)},
	{.use = UI_USE_DEPTH, .type = UI_TYPE_U32, .at = offsetof(rt_side_record, depth)},
	{.use = UI_USE_HAS_CHILDREN, .type = UI_TYPE_BOOL, .at = offsetof(rt_side_record, has_children)},
};

static const ui_field rename_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(rt_side_record, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, title), .flags = UI_FIELD_EDIT},
	{.use = UI_USE_BADGE, .type = UI_TYPE_STRING, .at = offsetof(rt_side_record, badge)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(rt_side_record, icon)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(rt_side_record, state)},
	{.use = UI_USE_DEPTH, .type = UI_TYPE_U32, .at = offsetof(rt_side_record, depth)},
	{.use = UI_USE_HAS_CHILDREN, .type = UI_TYPE_BOOL, .at = offsetof(rt_side_record, has_children)},
};
// clang-format on

// ---- Sidebar Overview charts (sidebar_charts.cpp) ---------------------------------------------------------------------

enum
{
	OVERVIEW_TILES_MAX = 256,
	OVERVIEW_SPARK_DAYS = 56,
};

typedef struct overview_geo
{
	ld_rectf map;
	ld_rectf map_caption;
	ld_rectf bands;
	ld_rectf bands_caption;
	ld_rectf spark;
	ld_rectf spark_caption;
} overview_geo;

static uint8_t overview_arena_buf[32 * 1024];
static rt_explore_tile overview_tiles[OVERVIEW_TILES_MAX];
static size_t overview_tile_count;
static const dd_block* overview_tiles_model;
static ld_sizef overview_tiles_size;

static int32_t overview_hover_tile = -1;
static bool overview_hover_bands;
static int32_t overview_hover_day = -1;

static rt_sidebar_view* view_block(void)
{
	return &rt_state()->sidebar.view;
}

static bool rectf_contains(const ld_rectf r, const ld_pointf pt)
{
	return pt.x >= r.x && pt.x < r.x + r.width && pt.y >= r.y && pt.y < r.y + r.height;
}

static ld_rect overview_px_rect(const ld_rect origin, const float scale, const float x, const float y, const float w,
                                const float h)
{
	const int32_t x0 = origin.left + (int32_t)(x * scale);
	const int32_t y0 = origin.top + (int32_t)(y * scale);
	const int32_t x1 = origin.left + (int32_t)((x + w) * scale);
	const int32_t y1 = origin.top + (int32_t)((y + h) * scale);
	return (ld_rect){x0, y0, x1 > x0 ? x1 : x0 + 1, y1 > y0 ? y1 : y0 + 1};
}

static void overview_compute_geo(const ld_sizef size, overview_geo* g)
{
	const float pad = 8.0f;
	const float w = size.width > pad * 2.0f + 16.0f ? size.width - pad * 2.0f : 16.0f;
	const float lh = 16.0f;
	float map_h = size.width * 0.48f;
	if (map_h < 64.0f) map_h = 64.0f;
	if (map_h > 106.0f) map_h = 106.0f;

	float y = pad;
	g->map = (ld_rectf){pad, y, w, map_h};
	y += map_h + 3.0f;
	g->map_caption = (ld_rectf){pad, y, w, lh};
	y += lh + 8.0f;
	g->bands = (ld_rectf){pad, y, w, 8.0f};
	y += 8.0f + 3.0f;
	g->bands_caption = (ld_rectf){pad, y, w, lh};
	y += lh + 8.0f;
	g->spark = (ld_rectf){pad, y, w, 24.0f};
	y += 24.0f + 3.0f;
	g->spark_caption = (ld_rectf){pad, y, w, lh};
}

static void ensure_overview_treemap(const dd_block* model, const ld_sizef size, const ld_rectf map_box)
{
	if (model == NULL || map_box.width < 12.0f || map_box.height < 12.0f)
	{
		overview_tile_count = 0;
		return;
	}
	if (overview_tiles_model == model && overview_tiles_size.width == size.width &&
	    overview_tiles_size.height == size.height)
	{
		return;
	}
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_of(overview_arena_buf, sizeof overview_arena_buf));
	const rt_explore_rect bounds = {(int32_t)map_box.x, (int32_t)map_box.y, (int32_t)(map_box.x + map_box.width),
	                                (int32_t)(map_box.y + map_box.height)};
	rt_explore_tiles tiles = {0};
	if (rt_explore_layout_treemap(model, 0, bounds, 0, 3, &arena, &tiles) == DD_OK && tiles.p != NULL)
	{
		const size_t n = tiles.len < OVERVIEW_TILES_MAX ? tiles.len : OVERVIEW_TILES_MAX;
		memcpy(overview_tiles, tiles.p, n * sizeof(rt_explore_tile));
		overview_tile_count = n;
	}
	else
	{
		overview_tile_count = 0;
	}
	overview_tiles_model = model;
	overview_tiles_size = size;
}

static draw_font overview_make_font(draw_text_cache* tc, const float scale, const float dips)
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
	desc.weight = 400;
	draw_font font = 0;
	if (draw_font_make(tc, &desc, &font) != DD_OK) return 0;
	return font;
}

static void overview_draw_text(draw_recorder* rec, draw_text_cache* tc, dd_arena* scratch, const ld_rect origin,
                               const float scale, const draw_font font, const dd_string text, const ld_rectf box_dips,
                               const draw_text_style style, const ui_color color)
{
	if (tc == NULL || scratch == NULL || font == 0 || text.len == 0) return;
	const ld_rect r = overview_px_rect(origin, scale, box_dips.x, box_dips.y, box_dips.width, box_dips.height);
	const int32_t w = r.right - r.left;
	const int32_t h = r.bottom - r.top;
	if (w <= 2 || h <= 2) return;
	const draw_text_layout* layout = NULL;
	if (draw_text_layout_build(tc, scratch, font, style, text, w, h, &layout) != DD_OK || layout == NULL) return;
	const int32_t y = r.top + (h - layout->extent.height) / 2;
	draw_list_clip_push(rec, r);
	draw_list_text(rec, layout, (ld_point){r.left, y}, ui_color_draw(color), (draw_highlight_view){NULL, 0});
	draw_list_clip_pop(rec);
}

static ui_color overview_tile_colour(const rt_scheme* scheme, const rt_explore_file* files, const size_t file_count,
                                     const rt_explore_node* tree, const size_t tree_count, const rt_explore_tile* tile)
{
	if (tile->file_id < 0 || (size_t)tile->file_id >= file_count)
	{
		if (tile->node < tree_count)
		{
			const ui_color band = rt_sidebar_band_colour(rt_sidebar_health_band(tree[tile->node].avg_health));
			return rt_colour_lerp(band, scheme->panel, 0.55f);
		}
		return scheme->panel;
	}
	const rt_explore_file* f = &files[tile->file_id];
	if (f->in_review)
	{
		if (f->is_reviewed) return rt_rgb(96, 140, 104);
		if (f->findings > 0) return rt_finding_colour((int32_t)f->worst_finding);
		return rt_rgb(236, 196, 104);
	}
	if (rt_code_is_code_category((rt_code_category)f->cat))
	{
		const ui_color band = rt_sidebar_band_colour(rt_sidebar_health_band(f->health_score));
		return rt_colour_lerp(band, scheme->panel, 0.55f);
	}
	return rt_colour_lerp(rt_rgb(78, 78, 78), scheme->panel, 0.4f);
}

static int32_t overview_hit_tile(const ld_pointf at)
{
	for (size_t i = overview_tile_count; i > 0; --i)
	{
		const rt_explore_rect r = overview_tiles[i - 1].rect;
		if (at.x >= (float)r.left && at.x < (float)r.right && at.y >= (float)r.top && at.y < (float)r.bottom)
			return (int32_t)(i - 1);
	}
	return -1;
}

static int32_t overview_hit_day(const dd_block* model, const ld_rectf spark_box, const ld_pointf at)
{
	if (model == NULL || !rectf_contains(spark_box, at)) return -1;
	size_t day_count = 0;
	const rt_explore_day* days = rt_explore_days(model, &day_count);
	if (days == NULL || day_count == 0) return -1;
	const size_t shown = day_count < OVERVIEW_SPARK_DAYS ? day_count : OVERVIEW_SPARK_DAYS;
	const float cell_w = spark_box.width / (float)shown;
	if (cell_w <= 0.0f) return -1;
	const size_t pos = (size_t)((at.x - spark_box.x) / cell_w);
	if (pos >= shown) return -1;
	return (int32_t)(shown - 1 - pos);
}

static void overview_paint(const ui_event* e)
{
	draw_recorder* rec = e->in.paint.rec;
	const ld_rect px = e->in.paint.pixels;
	const float scale = e->in.paint.scale > 0.0f ? e->in.paint.scale : 1.0f;
	const ld_sizef size = {(float)(px.right - px.left) / scale, (float)(px.bottom - px.top) / scale};
	const rt_scheme* scheme = rt_palette_current();
	draw_list_clear(rec, px, ui_color_draw(scheme->panel));

	const dd_block* model = rt_explore_model();
	const draw_font font = overview_make_font(e->in.paint.text, scale, 11.0f);
	if (model == NULL)
	{
		const dd_string msg = dd_string_cstr(rt_state()->explore.running ? "Indexing..." : "Open a folder");
		overview_draw_text(rec, e->in.paint.text, e->in.paint.scratch, px, scale, font, msg,
		                   (ld_rectf){8.0f, 8.0f, size.width - 16.0f, size.height - 16.0f},
		                   DRAW_TEXT_SINGLE_LINE_CENTRE, scheme->text_dim);
		return;
	}

	overview_geo g;
	overview_compute_geo(size, &g);
	ensure_overview_treemap(model, size, g.map);

	const rt_explore_head* h = rt_explore_head_of(model);
	size_t file_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &file_count);
	size_t tree_count = 0;
	const rt_explore_node* tree = rt_explore_tree(model, &tree_count);

	// 1. Health treemap
	draw_list_fill_rect(rec, overview_px_rect(px, scale, g.map.x, g.map.y, g.map.width, g.map.height),
	                    ui_color_draw(rt_colour_lerp(scheme->panel, scheme->canvas, 0.35f)));
	for (size_t i = 0; i < overview_tile_count; ++i)
	{
		const rt_explore_tile* tile = &overview_tiles[i];
		const float tw = (float)(tile->rect.right - tile->rect.left);
		const float th = (float)(tile->rect.bottom - tile->rect.top);
		if (tw < 1.0f || th < 1.0f) continue;
		const float pad = tw > 3.0f && th > 3.0f ? 1.0f : 0.0f;
		const ld_rect tr = overview_px_rect(px, scale, (float)tile->rect.left, (float)tile->rect.top,
		                                    tw > pad ? tw - pad : tw, th > pad ? th - pad : th);
		const ui_color c = overview_tile_colour(scheme, files, file_count, tree, tree_count, tile);
		draw_list_fill_rect(rec, tr, ui_color_draw(c));
		if (tile->file_id < 0 && tile->node < tree_count && tree[tile->node].dirty_files > 0 && tw >= 6.0f &&
		    th >= 6.0f)
		{
			const ld_rect dot = overview_px_rect(px, scale, (float)tile->rect.right - 5.0f,
			                                     (float)tile->rect.top + 2.0f, 3.0f, 3.0f);
			draw_list_fill_rect(rec, dot, ui_color_draw(rt_rgb(236, 196, 104)));
		}
		if ((int32_t)i == overview_hover_tile)
		{
			draw_list_stroke_rect(rec, tr, 1, ui_color_draw(rt_rgb(240, 240, 240)));
		}
	}

	uint32_t to_review = 0;
	uint32_t findings = 0;
	for (size_t i = 0; i < file_count; ++i)
	{
		if (files[i].in_review && !files[i].is_reviewed) ++to_review;
		findings += files[i].findings;
	}
	char cap_buf[160];
	dd_string map_cap = dd_string_make(NULL, 0);
	if (overview_hover_tile >= 0 && (size_t)overview_hover_tile < overview_tile_count)
	{
		const rt_explore_tile* tile = &overview_tiles[overview_hover_tile];
		if (tile->file_id >= 0 && (size_t)tile->file_id < file_count)
		{
			const rt_explore_file* f = &files[tile->file_id];
			const dd_string name = rt_explore_text(model, f->name);
			int n = 0;
			if (rt_code_is_code_category((rt_code_category)f->cat))
			{
				n = snprintf(cap_buf, sizeof cap_buf, "%.*s \xC2\xB7 %.1f", (int)name.len, (const char*)name.p,
				             (double)f->health_score);
			}
			else
			{
				n = snprintf(cap_buf, sizeof cap_buf, "%.*s", (int)name.len, (const char*)name.p);
			}
			if (n > 0)
				map_cap = dd_string_make((const uint8_t*)cap_buf,
				                         (size_t)n < sizeof cap_buf ? (size_t)n : sizeof cap_buf - 1);
		}
		else if (tile->node < tree_count)
		{
			const rt_explore_node* tn = &tree[tile->node];
			const dd_string name = rt_explore_text(model, tn->name);
			const int n = snprintf(cap_buf, sizeof cap_buf, "%.*s \xC2\xB7 %" PRIu32 " files \xC2\xB7 %.1f",
			                       (int)name.len, (const char*)name.p, tn->file_count, (double)tn->avg_health);
			if (n > 0)
				map_cap = dd_string_make((const uint8_t*)cap_buf,
				                         (size_t)n < sizeof cap_buf ? (size_t)n : sizeof cap_buf - 1);
		}
	}
	if (map_cap.len == 0)
	{
		int n = 0;
		if (to_review > 0)
		{
			n = findings > 0 ? snprintf(cap_buf, sizeof cap_buf, "%" PRIu32 " to review \xC2\xB7 %" PRIu32 " findings",
			                            to_review, findings)
			                 : snprintf(cap_buf, sizeof cap_buf, "%" PRIu32 " to review", to_review);
		}
		else
		{
			n = snprintf(cap_buf, sizeof cap_buf, "Nothing to review");
		}
		if (n > 0)
			map_cap = dd_string_make((const uint8_t*)cap_buf,
			                         (size_t)n < sizeof cap_buf ? (size_t)n : sizeof cap_buf - 1);
	}
	overview_draw_text(rec, e->in.paint.text, e->in.paint.scratch, px, scale, font, map_cap, g.map_caption,
	                   DRAW_TEXT_SINGLE_LINE,
	                   to_review > 0 && overview_hover_tile < 0 ? scheme->accent : scheme->text_dim);

	// 2. Health bands
	uint64_t band_bytes[4] = {0, 0, 0, 0};
	uint64_t total_code_bytes = 0;
	for (size_t i = 0; i < file_count; ++i)
	{
		if (!rt_code_is_code_category((rt_code_category)files[i].cat)) continue;
		const uint64_t w = files[i].bytes > 0 ? files[i].bytes : 1;
		const int b = rt_sidebar_health_band(files[i].health_score);
		band_bytes[b] += w;
		total_code_bytes += w;
	}
	if (total_code_bytes > 0)
	{
		float bx = g.bands.x;
		for (int b = 0; b < 4; ++b)
		{
			if (band_bytes[b] == 0) continue;
			float seg_w = g.bands.width * ((float)band_bytes[b] / (float)total_code_bytes);
			if (b == 3) seg_w = g.bands.x + g.bands.width - bx;
			if (seg_w >= 1.0f)
			{
				draw_list_fill_rect(rec, overview_px_rect(px, scale, bx, g.bands.y, seg_w, g.bands.height),
				                    ui_color_draw(rt_sidebar_band_colour(b)));
			}
			bx += seg_w;
		}
		dd_string bands_cap = dd_string_make(NULL, 0);
		int n = 0;
		if (overview_hover_bands)
		{
			n = snprintf(cap_buf, sizeof cap_buf, "Healthy %llu%% \xC2\xB7 mod %llu%% \xC2\xB7 risk %llu%%",
			             (unsigned long long)((band_bytes[0] * 100) / total_code_bytes),
			             (unsigned long long)((band_bytes[1] * 100) / total_code_bytes),
			             (unsigned long long)(((band_bytes[2] + band_bytes[3]) * 100) / total_code_bytes));
		}
		else if (h != NULL)
		{
			n = snprintf(cap_buf, sizeof cap_buf, "Health %.1f hotspots \xC2\xB7 %.1f by size",
			             (double)h->hotspot_health, (double)h->line_weighted_health);
		}
		if (n > 0)
			bands_cap = dd_string_make((const uint8_t*)cap_buf,
			                           (size_t)n < sizeof cap_buf ? (size_t)n : sizeof cap_buf - 1);
		overview_draw_text(rec, e->in.paint.text, e->in.paint.scratch, px, scale, font, bands_cap, g.bands_caption,
		                   DRAW_TEXT_SINGLE_LINE, overview_hover_bands ? scheme->text : scheme->text_dim);
	}
	else
	{
		draw_list_fill_rect(rec, overview_px_rect(px, scale, g.bands.x, g.bands.y, g.bands.width, g.bands.height),
		                    ui_color_draw(scheme->hairline));
	}

	// 3. Activity sparkline
	size_t day_count = 0;
	const rt_explore_day* days = rt_explore_days(model, &day_count);
	if (days != NULL && day_count > 0)
	{
		const size_t shown = day_count < OVERVIEW_SPARK_DAYS ? day_count : OVERVIEW_SPARK_DAYS;
		uint64_t max_score = 1;
		uint64_t total_commits = 0;
		for (size_t i = 0; i < shown; ++i)
		{
			const uint64_t s = days[i].commits > 0
			                       ? (uint64_t)(days[i].added + days[i].removed) + (uint64_t)days[i].commits * 15u
			                       : (uint64_t)days[i].file_count;
			if (s > max_score) max_score = s;
			total_commits += days[i].commits;
		}
		const float cell_w = g.spark.width / (float)shown;
		const float bar_w = cell_w > 2.0f ? cell_w - 1.0f : cell_w;
		const int32_t filter_day = rt_state()->sidebar.filter_day;
		const uint32_t today = h != NULL ? h->today : 0;
		for (size_t pos = 0; pos < shown; ++pos)
		{
			const size_t idx = shown - 1 - pos;
			const rt_explore_day* d = &days[idx];
			const uint64_t s = d->commits > 0 ? (uint64_t)(d->added + d->removed) + (uint64_t)d->commits * 15u
			                                  : (uint64_t)d->file_count;
			float bh = 2.0f;
			if (s > 0 && max_score > 0)
			{
				const float frac = (float)(log1p((double)s) / log1p((double)max_score));
				bh = 3.0f + frac * (g.spark.height - 3.0f);
			}
			const float bx = g.spark.x + (float)pos * cell_w;
			const float by = g.spark.y + g.spark.height - bh;
			ui_color c = d->commits > 0 ? rt_rgb(82, 178, 132) : rt_rgb(96, 150, 206);
			if (today != 0 && d->day == today) c = rt_rgb(236, 196, 104);
			if (s == 0) c = scheme->hairline;
			if ((int32_t)idx == overview_hover_day || (filter_day != 0 && (int32_t)d->day == filter_day))
				c = rt_rgb(240, 240, 240);
			draw_list_fill_rect(rec, overview_px_rect(px, scale, bx, by, bar_w, bh), ui_color_draw(c));
		}

		dd_string spark_cap = dd_string_make(NULL, 0);
		int n = 0;
		if (overview_hover_day >= 0 && (size_t)overview_hover_day < day_count)
		{
			const rt_explore_day* d = &days[overview_hover_day];
			dd_string day_str = dd_string_make(NULL, 0);
			if (e->in.paint.scratch != NULL)
				(void)rt_code_format_short_day((int32_t)d->day, e->in.paint.scratch, &day_str);
			if (d->commits > 0)
			{
				n = snprintf(cap_buf, sizeof cap_buf,
				             "%.*s \xC2\xB7 %" PRIu32 " commits \xC2\xB7 +%" PRId64 " -%" PRId64, (int)day_str.len,
				             (const char*)day_str.p, d->commits, d->added, d->removed);
			}
			else
			{
				n = snprintf(cap_buf, sizeof cap_buf, "%.*s \xC2\xB7 %" PRIu32 " files", (int)day_str.len,
				             (const char*)day_str.p, d->file_count);
			}
		}
		else
		{
			const size_t weeks = (shown + 6) / 7;
			n = total_commits > 0 ? snprintf(cap_buf, sizeof cap_buf, "Last %zu weeks \xC2\xB7 %llu commits", weeks,
			                                 (unsigned long long)total_commits)
			                      : snprintf(cap_buf, sizeof cap_buf, "Last %zu weeks", weeks);
		}
		if (n > 0)
			spark_cap = dd_string_make((const uint8_t*)cap_buf,
			                           (size_t)n < sizeof cap_buf ? (size_t)n : sizeof cap_buf - 1);
		overview_draw_text(rec, e->in.paint.text, e->in.paint.scratch, px, scale, font, spark_cap, g.spark_caption,
		                   DRAW_TEXT_SINGLE_LINE, overview_hover_day >= 0 ? scheme->text : scheme->text_dim);
	}
}

static uint32_t overview_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
	rt_sidebar_view* v = view_block();
	if (e->type == UI_EV_PAINT)
	{
		overview_paint(e);
		return UI_DONE;
	}
	if (e->type == UI_Q_SNAPSHOT)
	{
		const ui_access_node node = {
			.key = 1,
			.state = UI_STATE_FOCUSABLE,
			.name = dd_string_cstr("Sidebar overview"),
			.bounds = {0.0f, 0.0f, v->overview.control.bounds.width, v->overview.control.bounds.height},
			.role = (uint32_t)UI_ROLE_GROUP,
			.parent = UINT32_MAX,
		};
		(void)ui_reply_node(reply, &node);
		return UI_ANSWERED;
	}
	if (e->type != UI_EV_POINTER) return UI_DEFAULT;

	const ui_input* in = &e->in.input;
	const ld_sizef size = {v->overview.control.bounds.width, v->overview.control.bounds.height};
	overview_geo g;
	overview_compute_geo(size, &g);
	const dd_block* model = rt_explore_model();

	if (in->kind == UI_IN_POINTER_LEAVE)
	{
		if (overview_hover_tile != -1 || overview_hover_bands || overview_hover_day != -1)
		{
			overview_hover_tile = -1;
			overview_hover_bands = false;
			overview_hover_day = -1;
			ui_update(view, RT_SIDE_OVERVIEW);
		}
		return UI_DONE;
	}
	if (in->kind == UI_IN_POINTER_MOVE)
	{
		const int32_t nt = rectf_contains(g.map, in->at) ? overview_hit_tile(in->at) : -1;
		const bool nb = rectf_contains(g.bands, in->at) || rectf_contains(g.bands_caption, in->at);
		const int32_t nd = overview_hit_day(model, g.spark, in->at);
		if (nt != overview_hover_tile || nb != overview_hover_bands || nd != overview_hover_day)
		{
			overview_hover_tile = nt;
			overview_hover_bands = nb;
			overview_hover_day = nd;
			ui_update(view, RT_SIDE_OVERVIEW);
		}
		return UI_DONE;
	}
	if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT && model != NULL)
	{
		if (rectf_contains(g.map, in->at))
		{
			const int32_t hit = overview_hit_tile(in->at);
			size_t file_count = 0;
			const rt_explore_file* files = rt_explore_files(model, &file_count);
			if (hit >= 0 && (size_t)hit < overview_tile_count)
			{
				const rt_explore_tile* tile = &overview_tiles[hit];
				if (tile->file_id >= 0 && (size_t)tile->file_id < file_count)
				{
					const rt_explore_file* f = &files[tile->file_id];
					const dd_string path = rt_explore_text(model, f->path);
					rt_flow_record();
					if (f->in_review || f->git_code != 0) (void)rt_changes_show(path, false);
					else (void)rt_flow_open_path(path, 0, 0);
					return UI_DONE;
				}
			}
			rt_explore_set_lens(RT_LENS_MAP);
			rt_explore_show(true);
			return UI_DONE;
		}
		if (rectf_contains(g.map_caption, in->at))
		{
			rt_sidebar_select(RT_TAB_REVIEW);
			return UI_DONE;
		}
		if (rectf_contains(g.bands, in->at) || rectf_contains(g.bands_caption, in->at))
		{
			rt_explore_set_lens(RT_LENS_MAP);
			rt_explore_set_color(RT_COLOR_HEALTH);
			rt_explore_show(true);
			return UI_DONE;
		}
		const int32_t day_idx = overview_hit_day(model, g.spark, in->at);
		if (day_idx >= 0)
		{
			size_t day_count = 0;
			const rt_explore_day* days = rt_explore_days(model, &day_count);
			if (days != NULL && (size_t)day_idx < day_count)
			{
				const int32_t clicked_day = (int32_t)days[day_idx].day;
				rt_sidebar_state* ss = &rt_state()->sidebar;
				ss->filter_day = ss->filter_day == clicked_day ? 0 : clicked_day;
				rt_flow_invalidate(RT_INVALID_LISTS);
			}
			return UI_DONE;
		}
	}
	return UI_DEFAULT;
}

void rt_sidebar_init(void)
{
	rt_sidebar_view* v = view_block();
	v->view.def = sidebar_def;
	v->view.count = (uint32_t)(sizeof sidebar_def / sizeof sidebar_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("sidebar");
	v->overview.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_SNAPSHOT;
}

static dd_arena bound_rows[3];

void rt_sidebar_free(void)
{
	for (size_t i = 0; i < sizeof bound_rows / sizeof bound_rows[0]; ++i) dd_arena_free(&bound_rows[i]);
}

dd_status rt_sidebar_bind(uint32_t id, const rt_side_record* records, uint32_t count, rt_side_fields fields,
                          rt_side_record** bound)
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
	ui_binding binding;
	memset(&binding, 0, sizeof binding);
	switch (fields)
	{
	case RT_SIDE_FIELDS_TREE:
		binding.fields = tree_fields;
		binding.field_count = (uint32_t)(sizeof tree_fields / sizeof tree_fields[0]);
		break;
	case RT_SIDE_FIELDS_RENAME:
		binding.fields = rename_fields;
		binding.field_count = (uint32_t)(sizeof rename_fields / sizeof rename_fields[0]);
		break;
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
		if (rows[i].title.len != records[i].title.len || rows[i].badge.len != records[i].badge.len)
			status = DD_NO_MEMORY;
	}
	binding.records = rows;
	binding.count = count;
	binding.stride = (uint32_t)sizeof(rt_side_record);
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
	case RT_TAB_REVIEW: return RT_SIDE_TAB_REVIEW;
	}
	return RT_SIDE_TAB_FILES;
}

static void sync_filter_label(const rt_sidebar_state* s, rt_sidebar_view* v)
{
	v->filter_text[0] = '\0';
	const bool has_cat = s->filter_category < RT_CODE_COUNT;
	const bool has_day = s->filter_day != 0;
	if (!has_cat && !has_day) return;

	dd_arena arena;
	dd_arena_init(&arena, dd_slice_of(overview_arena_buf, sizeof overview_arena_buf));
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
		ui_show(&v->view, RT_SIDE_OVERVIEW, s->overview);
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
		case RT_SIDE_TAB_REVIEW:
			rt_flow_set_search(false);
			rt_sidebar_select(RT_TAB_REVIEW);
			break;
		case RT_SIDE_TAB_FILES:
			rt_flow_set_search(false);
			rt_sidebar_select(RT_TAB_FILES);
			break;
		case RT_SIDE_TAB_SEARCH: rt_flow_set_search(true); break;
		default: break;
		}
		return UI_DONE;
	}
	if (e->type == UI_EV_FOCUS && e->in.value == 1 &&
	    (e->id == RT_SIDE_FILES || e->id == RT_SIDE_RESULTS || e->id == RT_SIDE_REVIEW))
	{
		rt_state()->flow.focus = RT_FOCUS_LIST;
		rt_state()->flow.zoom = RT_ZOOM_LIST;
	}
	uint32_t heard = UI_DEFAULT;
	// A command's id is the command's, and in.value the control it came from: Copy in the tree copies its rows' paths
	const uint32_t control = e->type == UI_EV_COMMAND ? (e->id == UI_CMD_COPY ? (uint32_t)e->in.value : 0) : e->id;
	switch (control)
	{
	case RT_SIDE_OVERVIEW: heard = overview_event(view, e, reply); break;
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
	s->overview = false;
	s->filter_category = RT_CODE_COUNT; // no category: zero is C++ source
	s->filter_day = 0;
	s->projects_expanded = true;
	overview_tiles_model = NULL;
	overview_tile_count = 0;
	overview_hover_tile = -1;
	overview_hover_bands = false;
	overview_hover_day = -1;
	rt_flow_invalidate(RT_INVALID_LISTS);
}

void rt_sidebar_select(rt_sidebar_tab tab)
{
	rt_state()->sidebar.tab = tab;
	rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_REVIEW);
}

void rt_sidebar_set_overview(bool on)
{
	rt_state()->sidebar.overview = on;
	rt_flow_invalidate(RT_INVALID_LISTS);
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
	case RT_SIDE_TAB_REVIEW:
	case RT_SIDE_TAB_FILES:
	case RT_SIDE_TAB_SEARCH:
	case RT_SIDE_PAGES:
	case RT_SIDE_FILES_SCROLL:
	case RT_SIDE_RESULTS_SCROLL:
	case RT_SIDE_REVIEW_SCROLL:
	case RT_SIDE_OVERVIEW:
	case RT_SIDE_FILTER:
	case RT_SIDE_FILTER_LABEL:
	case RT_SIDE_FILTER_CLEAR:
	case RT_SIDE_QUERY:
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
	case RT_SIDE_TAB_REVIEW:
	case RT_SIDE_TAB_FILES:
	case RT_SIDE_TAB_SEARCH:
	case RT_SIDE_PAGES:
	case RT_SIDE_FILES_SCROLL:
	case RT_SIDE_RESULTS_SCROLL:
	case RT_SIDE_REVIEW_SCROLL:
	case RT_SIDE_OVERVIEW:
	case RT_SIDE_FILTER:
	case RT_SIDE_FILTER_LABEL:
	case RT_SIDE_FILTER_CLEAR:
	case RT_SIDE_QUERY:
	case RT_SIDE_SEARCH_COUNT:
	case RT_SIDE_REVIEW_SUMMARY: break;
	}
	return (dd_string){0};
}

int rt_sidebar_health_band(float score)
{
	if (score >= 9.0f) return 0;
	if (score >= 7.0f) return 1;
	if (score >= 4.0f) return 2;
	return 3;
}

ui_color rt_sidebar_band_colour(int band)
{
	switch (band)
	{
	case 0: return UINT32_C(0xFF76AE3A);
	case 1: return UINT32_C(0xFF48AEC4);
	case 2: return UINT32_C(0xFF3E86DE);
	default: return UINT32_C(0xFF4844DA);
	}
}
