// palette.h — Rethinkify's colours: one neutral grey for every bar, panel and field, so the code, the maps and what the
// review found are what carry colour; and one blue for what has the keyboard, what is chosen and what a click follows.
#pragma once

#include "libdesktop/core.h"

namespace palette
{
	struct scheme
	{
		// The title bar, the status bar, the sidebar's tabs and the panels' headers
		core::color32 frame;
		// The sidebar's lists and the minimap's track
		core::color32 panel;
		// The editor, a file's changes and Explore
		core::color32 canvas;
		// The address box, edit boxes and what drops down from them
		core::color32 field;
		core::color32 menu;
		// The lines between regions
		core::color32 hairline;
		// A row or button under the pointer; a row chosen in a list, without and with the keyboard
		core::color32 hover;
		core::color32 selected;
		core::color32 selected_focus;
		core::color32 current_line;
		core::color32 thumb;
		core::color32 text;
		core::color32 text_dim;
		// Line numbers, and what is there to be found rather than read
		core::color32 text_faint;
		// What has the keyboard, and what a click follows
		core::color32 accent;
		core::color32 text_selection;
	};

	// Lighter bars round a darker page, as a document sits in its window, and a field set into the bar
	inline constexpr scheme graphite{
		.frame = core::rgba(43, 43, 43),
		.panel = core::rgba(37, 37, 37),
		.canvas = core::rgba(30, 30, 30),
		.field = core::rgba(22, 22, 22),
		.menu = core::rgba(48, 48, 48),
		.hairline = core::rgba(60, 60, 60),
		.hover = core::rgba(52, 52, 52),
		.selected = core::rgba(62, 62, 62),
		.selected_focus = core::rgba(36, 74, 118),
		.current_line = core::rgba(40, 40, 40),
		.thumb = core::rgba(84, 84, 84),
		.text = core::rgba(222, 222, 222),
		.text_dim = core::rgba(156, 156, 156),
		.text_faint = core::rgba(104, 104, 104),
		.accent = core::rgba(84, 150, 238),
		.text_selection = core::rgba(38, 79, 120),
	};

	// The scheme the window is drawn in
	inline const scheme& current()
	{
		return graphite;
	}

	// What the review found, by how much it matters: review::level's info, caution and warning
	inline constexpr core::color32 finding_info = core::rgba(110, 166, 222);
	inline constexpr core::color32 finding_caution = core::rgba(236, 172, 72);
	inline constexpr core::color32 finding_warning = core::rgba(232, 92, 84);
	constexpr core::color32 finding(const int level)
	{
		return level >= 2 ? finding_warning : level == 1 ? finding_caution : finding_info;
	}
	// A finding's message, on the row over its line: tinted by how much it matters, its words a light shade of the same
	inline core::color32 finding_background(const scheme& s, const int level)
	{
		return core::lerp(s.canvas, finding(level), 0.13f);
	}
	inline core::color32 finding_text(const scheme& s, const int level)
	{
		return core::lerp(finding(level), s.text, 0.55f);
	}
	// A line changed since the checkpoint
	inline constexpr core::color32 changed_line = core::rgba(72, 185, 115);
}
