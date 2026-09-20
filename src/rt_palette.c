// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_palette.h"

// palette.h's graphite scheme: lighter bars round a darker page, as a document sits in its window.
static const rt_scheme graphite = {
	.frame = UINT32_C(0xFF2B2B2B),
	.panel = UINT32_C(0xFF252525),
	.canvas = UINT32_C(0xFF1E1E1E),
	.field = UINT32_C(0xFF161616),
	.menu = UINT32_C(0xFF303030),
	.hairline = UINT32_C(0xFF3C3C3C),
	.hover = UINT32_C(0xFF343434),
	.selected = UINT32_C(0xFF3E3E3E),
	.selected_focus = UINT32_C(0xFF764A24),
	.current_line = UINT32_C(0xFF282828),
	.thumb = UINT32_C(0xFF545454),
	.text = UINT32_C(0xFFDEDEDE),
	.text_dim = UINT32_C(0xFF9C9C9C),
	.text_faint = UINT32_C(0xFF686868),
	.accent = UINT32_C(0xFFEE9654),
	.text_selection = UINT32_C(0xFF784F26),
};

static const ui_color finding_info = UINT32_C(0xFFDEA66E);
static const ui_color finding_caution = UINT32_C(0xFF48ACEC);
static const ui_color finding_warning = UINT32_C(0xFF545CE8);
static const ui_color changed_line = UINT32_C(0xFF73B948);

const rt_scheme* rt_palette_current(void)
{
	return &graphite;
}

ui_color rt_finding_colour(const int32_t level)
{
	return level >= 2 ? finding_warning : level == 1 ? finding_caution : finding_info;
}

ui_color rt_finding_background(const rt_scheme* scheme, const int32_t level)
{
	return rt_colour_lerp(scheme->canvas, rt_finding_colour(level), 0.13f);
}

ui_color rt_finding_text(const rt_scheme* scheme, const int32_t level)
{
	return rt_colour_lerp(rt_finding_colour(level), scheme->text, 0.55f);
}

ui_color rt_changed_line_colour(void)
{
	return changed_line;
}

// core::round on a float: to the nearest whole number, halves away from zero. The fraction of a float is exact, so the
// test is too.
static int32_t round_half_away(const float x)
{
	int32_t r = (int32_t)x;
	const float fraction = x - (float)r;
	if (fraction >= 0.5f) ++r;
	else if (fraction <= -0.5f) --r;
	return r;
}

// core::ilerp: one channel mixed by t of 255, with the sum shifted by 8 bits as the C++ shifts it.
static uint32_t lerp_channel(const uint32_t a, const uint32_t b, const int32_t t)
{
	if (t < 0) return a;
	if (t > 255) return b;
	const uint32_t tu = (uint32_t)t;
	return (a * (255u - tu) + b * tu) >> 8;
}

ui_color rt_colour_lerp(const ui_color a, const ui_color b, const float t)
{
	const int32_t t255 = round_half_away(t * 255.0f);
	uint32_t out = 0;
	for (uint32_t shift = 0; shift < 32; shift += 8)
	{
		const uint32_t channel = lerp_channel((a >> shift) & 0xFFu, (b >> shift) & 0xFFu, t255);
		out |= (channel & 0xFFu) << shift;
	}
	return out;
}
