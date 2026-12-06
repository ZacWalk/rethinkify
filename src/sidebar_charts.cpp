// sidebar_charts.cpp — The Files panel's flat overview: health treemap with the change lit, health bands, activity
// sparkline and the projects list, laid out, drawn and hit-tested in the list's prelude.

#include "pch.h"
#include "sidebar_charts.h"
#include "icons.h"
#include "palette.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/text/table_layout.h"

namespace
{
	core::color32 severity_color(const uint8_t worst)
	{
		return palette::finding(worst);
	}

	std::string fit(render::draw_context& dc, const std::string_view text, const int width,
	                const render::font_face font)
	{
		return ui::table_layout::fit_text(dc, text, width, font);
	}

	// The first of several ways to say it, longest first, that fits the width; the last, cut short, where none does
	std::string longest_fitting(render::draw_context& dc, const std::initializer_list<std::string> variants,
	                            const int width, const render::font_face font)
	{
		for (const auto& v : variants)
			if (dc.measure_text(v, font, render::text_style::single_line, 10000, 0).cx <= width) return v;
		return variants.size() ? *(variants.end() - 1) : std::string{};
	}
}

int sidebar_overview::health_band(const float score) noexcept
{
	if (score >= 9.0f) return 0;
	if (score >= 7.0f) return 1;
	if (score >= 4.0f) return 2;
	return 3;
}

core::color32 sidebar_overview::band_color(const int band) noexcept
{
	switch (band)
	{
	case 0: return core::rgba(58, 174, 118);
	case 1: return core::rgba(196, 174, 72);
	case 2: return core::rgba(222, 134, 62);
	default: return core::rgba(218, 68, 72);
	}
}

void sidebar_overview::set_visible(const bool visible)
{
	if (_visible == visible) return;
	_visible = visible;
	_last_width = 0;
	notify_invalidate();
}

void sidebar_overview::set_data(sidebar_overview_data data)
{
	_data = std::move(data);
	_tiles_model = nullptr;
	_last_width = 0;
	_hover_tile = -1;
	_hover_day = -1;
	_hover_project = -1;
	notify_invalidate();
}

void sidebar_overview::set_filter(const code::sidebar_filter& filter, const int matched_files)
{
	_active_day = filter.day;
	_filter_label = filter.active() ? filter.describe() : std::string{};
	_matched_files = matched_files;
	_last_width = 0;
	notify_invalidate();
}

void sidebar_overview::notify_invalidate() const
{
	if (on_invalidate) on_invalidate();
}

sidebar_overview::layout_rects sidebar_overview::compute_layout(const int width, const double scale,
                                                                const int line_height) const
{
	layout_rects l;
	const auto px = [scale](const int v)
	{
		return std::max(1, core::round(v * scale));
	};
	const int pad = px(8);
	const int lh = std::max(12, line_height);
	l.line_h = lh;
	l.row_h = std::max(px(22), lh + px(6));
	const int right = std::max(pad + 20, width - pad);
	int y = pad;

	if (_visible)
	{
		const int map_h = std::clamp(core::round(width * 0.52), px(64), px(150));
		l.map = {pad, y, right, y + map_h};
		y += map_h + px(3);
		l.map_caption = {pad, y, right, y + lh};
		y += lh + px(8);

		const int band_h = px(8);
		l.bands = {pad, y, right, y + band_h};
		y += band_h + px(3);
		l.bands_caption = {pad, y, right, y + lh};
		y += lh + px(8);

		const int spark_h = px(24);
		l.spark = {pad, y, right, y + spark_h};
		y += spark_h + px(3);
		l.spark_caption = {pad, y, right, y + lh};
		y += lh + px(8);
	}

	if (!_filter_label.empty())
	{
		l.filter = {pad, y, right, y + lh + px(8)};
		y += lh + px(14);
	}

	if (!_data.projects.empty())
	{
		l.projects_header = {0, y, width, y + l.row_h};
		y += l.row_h;
		for (size_t i = 0; i < _data.projects.size(); ++i)
		{
			const auto& p = _data.projects[i];
			// Folded, the list keeps the project of the document on screen in reach
			if (!_data.projects_expanded && !p.current) continue;
			project_hit hit;
			hit.row = {0, y, width, y + l.row_h};
			const int b = l.row_h;
			hit.menu = {width - pad - b, y, width - pad, y + b};
			hit.console = {hit.menu.left - b, y, hit.menu.left, y + b};
			hit.run = {hit.console.left - b, y, hit.console.left, y + b};
			l.projects.push_back(hit);
			y += l.row_h;
		}
		y += px(6);
	}
	else y += px(2);

	// Hidden, with nothing else to show, the prelude takes no room at all
	l.total_height = !_visible && _data.projects.empty() && _filter_label.empty() ? 0 : y;
	return l;
}

int sidebar_overview::calc_height(const int width, const double scale, const int line_height) const
{
	if (width <= 0) return 0;
	if (width != _last_width || scale != _last_scale || line_height != _last_line_h ||
	    _last_rows != _data.projects.size() + (_data.projects_expanded ? 1u : 0u))
	{
		_last_layout = compute_layout(width, scale, line_height);
		_last_width = width;
		_last_scale = scale;
		_last_line_h = line_height;
		_last_rows = _data.projects.size() + (_data.projects_expanded ? 1u : 0u);
	}
	return _last_layout.total_height;
}

void sidebar_overview::ensure_tiles(const core::recti& map) const
{
	if (!_data.model)
	{
		_tiles.clear();
		_tiles_model = nullptr;
		return;
	}
	if (_tiles_model == _data.model.get() && _tiles_rect == map) return;
	_tiles = explore::layout_treemap(*_data.model, 0, map, 0, 3);
	_tiles_model = _data.model.get();
	_tiles_rect = map;
}

int sidebar_overview::tile_at(const core::pointi pt) const
{
	for (int i = static_cast<int>(_tiles.size()) - 1; i >= 0; --i)
		if (_tiles[static_cast<size_t>(i)].rect.contains(pt)) return i;
	return -1;
}

int sidebar_overview::day_at(const core::pointi pt) const
{
	const auto& s = _last_layout.spark;
	if (_data.days.empty() || !s.contains(pt)) return -1;
	const auto n = static_cast<int>(_data.days.size());
	const int i = (pt.x - s.left) * n / std::max(1, s.width());
	return std::clamp(i, 0, n - 1);
}

struct sidebar_overview::paint_context
{
	render::draw_context& dc;
	const ui::view_theme& theme;
	render::font_face font;
	core::recti prelude;
	core::color text;
	core::color dim;
	core::color muted_bg;

	[[nodiscard]] core::recti at(const core::recti r) const { return r.offset(prelude.left, prelude.top); }
};

namespace
{
	struct tile_look
	{
		core::color32 fill;
		bool lit = false; // changed since the checkpoint, and not yet reviewed
	};

	// Code muted by its health band, so what changed since the checkpoint stands out lit
	tile_look look_of(const explore::model& m, const explore::treemap_tile& tile, const ui::view_theme& theme)
	{
		if (tile.file_id < 0)
		{
			const auto& node = m.tree[tile.node_index];
			return {core::lerp(sidebar_overview::band_color(sidebar_overview::health_band(node.avg_health)),
			                   theme.tool_background, 0.55f),
			        node.dirty_files > 0};
		}
		const auto& f = m.files[static_cast<size_t>(tile.file_id)];
		if (f.in_review && !f.is_reviewed)
			return {f.findings > 0 ? severity_color(f.worst_finding) : core::rgba(236, 196, 104), true};
		if (f.in_review) return {core::rgba(96, 140, 104)};
		if (code::is_code_category(f.cat))
			return {core::lerp(sidebar_overview::band_color(sidebar_overview::health_band(f.health_score)),
			                   theme.tool_background, 0.55f)};
		return {core::lerp(core::rgba(78, 78, 78), theme.tool_background, 0.4f)};
	}
}

void sidebar_overview::draw(render::draw_context& dc, const core::recti& prelude_rect,
                            const ui::view_theme& theme) const
{
	const auto font = render::make_font(theme.list_font);
	const int lh = std::max(12, dc.measure_text("Ag", font, render::text_style::single_line, 1000, 0).cy);
	if (prelude_rect.width() != _last_width || dc.scale_factor != _last_scale || lh != _last_line_h)
		(void)calc_height(prelude_rect.width(), dc.scale_factor, lh);
	const paint_context p{dc,
	                      theme,
	                      font,
	                      prelude_rect,
	                      core::color(theme.text),
	                      core::color(theme.dim_text),
	                      core::color(core::darken(theme.tool_background, 0.10f))};
	if (_visible)
	{
		draw_map(p);
		draw_bands(p);
		draw_activity(p);
	}
	if (!_last_layout.filter.is_empty()) draw_filter(p);
	if (!_last_layout.projects_header.is_empty()) draw_projects(p);
}

void sidebar_overview::draw_map(const paint_context& p) const
{
	const auto& l = _last_layout;
	const auto map = p.at(l.map);
	p.dc.draw_rect(map, p.muted_bg);
	ensure_tiles(l.map);
	if (_tiles.empty())
		p.dc.draw_text(_data.model ? "No files" : "Reading the folder...", map, p.font,
		               render::text_style::single_line_center, p.dim, {});
	for (int i = 0; i < static_cast<int>(_tiles.size()); ++i)
	{
		const auto& tile = _tiles[static_cast<size_t>(i)];
		const auto r = p.at(tile.rect);
		if (r.width() < 2 || r.height() < 2) continue;
		const auto look = look_of(*_data.model, tile, p.theme);
		const core::recti inner{r.left, r.top, r.right - 1, r.bottom - 1};
		p.dc.draw_rect(inner, core::color(look.fill));
		// A folder with changes in it shows a dot, coloured by its worst finding
		if (tile.file_id < 0 && look.lit && inner.width() >= 4 && inner.height() >= 4)
		{
			const auto& node = _data.model->tree[tile.node_index];
			const auto c = inner.center();
			p.dc.draw_rounded_rect({c.x - 2, c.y - 2, c.x + 3, c.y + 3},
			                       core::color(node.findings > 0 ? severity_color(node.worst_finding)
			                                                     : core::rgba(236, 196, 104)),
			                       2);
		}
		if (i == _hover_tile)
			p.dc.draw_border(inner, inner.inflate(1), core::color(core::rgba(240, 240, 240)),
			                 core::color(core::rgba(240, 240, 240)));
	}
	p.dc.draw_text(fit(p.dc, map_caption(p), l.map_caption.width(), p.font), p.at(l.map_caption), p.font,
	               render::text_style::single_line, _hover_tile >= 0 || _data.to_review > 0 ? p.text : p.dim, {});
}

std::string sidebar_overview::map_caption(const paint_context& p) const
{
	const auto width = _last_layout.map_caption.width();
	const auto& m = _data.model;
	if (_hover_tile >= 0 && m && _hover_tile < static_cast<int>(_tiles.size()))
	{
		const auto& tile = _tiles[static_cast<size_t>(_hover_tile)];
		if (tile.file_id < 0)
		{
			const auto& n = m->tree[tile.node_index];
			return std::format("{} \xC2\xB7 {} files \xC2\xB7 {} changed", n.name, n.file_count, n.dirty_files);
		}
		const auto& f = m->files[static_cast<size_t>(tile.file_id)];
		return f.in_review ? std::format("{} \xC2\xB7 +{} \xE2\x88\x92{} \xC2\xB7 {} findings", f.name, f.review_added,
		                                 f.review_removed, f.findings)
		                   : std::format("{} \xC2\xB7 Health {:.1f}", f.name, f.health_score);
	}
	if (_data.to_review > 0)
		return longest_fitting(p.dc,
		                       {std::format("{} to review{} \xC2\xB7 {} findings", _data.to_review,
		                                    _data.since_checkpoint ? " since the checkpoint" : "", _data.findings),
		                        std::format("{} to review \xC2\xB7 {} findings", _data.to_review, _data.findings),
		                        std::format("{} to review \xC2\xB7 {}\xE2\x9A\x91", _data.to_review, _data.findings)},
		                       width, p.font);
	return longest_fitting(p.dc,
	                       {_data.since_checkpoint ? "Nothing changed since the checkpoint" : "Nothing to review",
	                        "Nothing to review"},
	                       width, p.font);
}

// How the code's size divides across health bands
void sidebar_overview::draw_bands(const paint_context& p) const
{
	const auto& l = _last_layout;
	const auto bands = p.at(l.bands);
	uint64_t total = 0;
	for (const auto b : _data.band_bytes) total += b;
	p.dc.draw_rect(bands, p.muted_bg);
	if (total > 0)
	{
		int x = bands.left;
		for (int b = 0; b < 4; ++b)
		{
			const auto bytes = _data.band_bytes[static_cast<size_t>(b)];
			if (bytes == 0) continue;
			const int w = b == 3 ? bands.right - x
			                     : static_cast<int>(static_cast<double>(bytes) / static_cast<double>(total) *
			                                        bands.width());
			p.dc.draw_rect({x, bands.top, std::min(bands.right, x + std::max(1, w)), bands.bottom},
			               core::color(band_color(b)));
			x += w;
		}
	}
	p.dc.draw_text(fit(p.dc, health_caption(p, total), l.bands_caption.width(), p.font), p.at(l.bands_caption), p.font,
	               render::text_style::single_line, _hover_bands ? p.text : p.dim, {});
}

std::string sidebar_overview::health_caption(const paint_context& p, const uint64_t total) const
{
	if (!_data.has_health) return "Health: reading...";
	if (_hover_bands)
	{
		const auto share = [&](const size_t band)
		{
			return total ? _data.band_bytes[band] * 100 / total : 0;
		};
		return std::format("Healthy {}% \xC2\xB7 moderate {}% \xC2\xB7 complex {}% \xC2\xB7 at risk {}%", share(0),
		                   share(1), share(2), share(3));
	}
	const auto worst = _data.worst_name.empty()
	                       ? std::string{}
	                       : std::format(" \xC2\xB7 worst {} {:.1f}", _data.worst_name, _data.worst_health);
	return longest_fitting(p.dc,
	                       {std::format("Health {:.1f} where it changes \xC2\xB7 {:.1f} by size{}",
	                                    _data.hotspot_health, _data.line_health, worst),
	                        std::format("Health {:.1f} where it changes \xC2\xB7 {:.1f} by size", _data.hotspot_health,
	                                    _data.line_health),
	                        std::format("Health {:.1f} \xC2\xB7 {:.1f} by size", _data.hotspot_health,
	                                    _data.line_health),
	                        std::format("Health {:.1f}", _data.hotspot_health)},
	                       _last_layout.bands_caption.width(), p.font);
}

// Recent activity, a bar a day, today at the right
void sidebar_overview::draw_activity(const paint_context& p) const
{
	const auto& l = _last_layout;
	const auto spark = p.at(l.spark);
	p.dc.draw_rect(spark, p.muted_bg);
	const auto score_of = [](const sidebar_day_point& d) -> int64_t
	{
		return d.commits ? d.added + d.removed + d.commits * 15 : d.files;
	};
	if (!_data.days.empty())
	{
		int64_t max_score = 1;
		for (const auto& d : _data.days) max_score = std::max<int64_t>(max_score, score_of(d));
		const auto n = static_cast<int>(_data.days.size());
		for (int i = 0; i < n; ++i)
		{
			const auto& d = _data.days[static_cast<size_t>(i)];
			const int x0 = spark.left + i * spark.width() / n;
			const int x1 = std::max(x0 + 1, spark.left + (i + 1) * spark.width() / n - 1);
			const int64_t score = score_of(d);
			if (score <= 0 && d.day != _data.today) continue;
			const double frac = score <= 0 ? 0.0
			                               : std::log1p(static_cast<double>(score)) /
			                                     std::log1p(static_cast<double>(max_score));
			const int h = std::max(score > 0 ? 2 : 1, core::round(frac * (spark.height() - 2)));
			auto clr = d.commits ? core::rgba(82, 178, 132) : core::rgba(96, 150, 206);
			if (d.day == _data.today) clr = core::rgba(236, 196, 104);
			if (i == _hover_day || (_active_day != 0 && d.day == _active_day)) clr = core::rgba(240, 240, 240);
			p.dc.draw_rect({x0, spark.bottom - 1 - h, x1, spark.bottom - 1}, core::color(clr));
		}
	}
	p.dc.draw_text(fit(p.dc, activity_caption(p), l.spark_caption.width(), p.font), p.at(l.spark_caption), p.font,
	               render::text_style::single_line, _hover_day >= 0 ? p.text : p.dim, {});
}

std::string sidebar_overview::activity_caption(const paint_context& p) const
{
	if (_hover_day >= 0 && _hover_day < static_cast<int>(_data.days.size()))
	{
		const auto& d = _data.days[static_cast<size_t>(_hover_day)];
		return d.commits ? std::format("{} \xC2\xB7 {} commits \xC2\xB7 +{} \xE2\x88\x92{}",
		                               code::format_short_day(d.day), d.commits, d.added, d.removed)
		                 : std::format("{} \xC2\xB7 {} files changed", code::format_short_day(d.day), d.files);
	}
	uint32_t commits = 0;
	for (const auto& d : _data.days) commits += d.commits;
	const auto weeks = (_data.days.size() + 6) / 7;
	return longest_fitting(p.dc,
	                       {std::format("Last {} weeks \xC2\xB7 {} commits", weeks, commits),
	                        std::format("{} weeks \xC2\xB7 {} commits", weeks, commits),
	                        std::format("{} commits", commits)},
	                       _last_layout.spark_caption.width(), p.font);
}

void sidebar_overview::draw_filter(const paint_context& p) const
{
	const auto chip = p.at(_last_layout.filter);
	p.dc.draw_rounded_rect(chip, core::color(core::lerp(p.theme.tool_background, p.theme.focus_handle, 110)), 4);
	const auto label = std::format("Filter: {} ({})", _filter_label, _matched_files);
	const core::recti close{chip.right - chip.height(), chip.top, chip.right, chip.bottom};
	p.dc.draw_text(fit(p.dc, label, chip.width() - close.width() - 8, p.font), chip.inflate(-6, 0), p.font,
	               render::text_style::single_line, p.text, {});
	ui::draw_icon(p.dc, icon_index::close, close, core::color(_hover_filter_clear ? p.theme.text : p.theme.dim_text),
	              {}, render::font_face::small_icons);
}

void sidebar_overview::draw_projects(const paint_context& p) const
{
	const auto& l = _last_layout;
	const auto header = p.at(l.projects_header);
	if (_hover_header) p.dc.draw_rect(header, core::color(p.theme.handle_hover));
	const int chevron_w = header.height();
	ui::draw_icon(p.dc, _data.projects_expanded ? icon_index::next : icon_index::chevron_right,
	              {header.left + 4, header.top, header.left + 4 + chevron_w, header.bottom}, p.dim, {},
	              render::font_face::small_icons);
	p.dc.draw_text(std::format("Projects  {}", _data.projects.size()),
	               {header.left + 4 + chevron_w, header.top, header.right - 6, header.bottom}, p.font,
	               render::text_style::single_line, core::color(p.theme.group_text), {});

	size_t row = 0;
	for (size_t i = 0; i < _data.projects.size() && row < l.projects.size(); ++i)
	{
		const auto& project = _data.projects[i];
		if (!_data.projects_expanded && !project.current) continue;
		draw_project_row(p, project, static_cast<int>(i) == _hover_project, l.projects[row++]);
	}
}

void sidebar_overview::draw_project_row(const paint_context& p, const sidebar_project_row& project, const bool hover,
                                        const project_hit& hit) const
{
	const auto r = p.at(hit.row);
	if (hover) p.dc.draw_rect(r, core::color(p.theme.handle_hover));
	if (project.current)
		p.dc.draw_rect({r.left, r.top + 3, r.left + std::max(2, core::round(3 * p.dc.scale_factor)), r.bottom - 3},
		               core::color(p.theme.focus_handle));

	const int indent = 10 + std::min(project.depth, 3) * 10;
	const auto run = p.at(hit.run);
	// The kind's badge gives way to the name in a narrow sidebar
	const int kind_w = p.dc.measure_text(project.kind, p.font, render::text_style::single_line, 200, 0).cx + 10;
	auto name_left = r.left + indent;
	if (run.left - name_left - kind_w > 90)
	{
		const core::recti kind_r{name_left, r.top + 4, name_left + kind_w, r.bottom - 4};
		p.dc.draw_rounded_rect(kind_r, core::color(core::lighten(p.theme.tool_background, 0.06f)), 3);
		p.dc.draw_text(project.kind, kind_r, p.font, render::text_style::single_line_center, p.dim, {});
		name_left = kind_r.right + 6;
	}

	auto name = project.name;
	if (!project.branch.empty()) name += std::format("  {}", project.branch);
	if (project.changes > 0) name += std::format("  {}", project.changes);
	p.dc.draw_text(fit(p.dc, name, run.left - name_left - 4, p.font), {name_left, r.top, run.left - 4, r.bottom},
	               p.font, render::text_style::single_line,
	               project.current || hover ? p.text : core::color(p.theme.text).aa(0.85f), {});

	// The buttons are always there, brighter under the pointer, so the row reads the same at rest
	const auto button = [&](const core::recti b, const icon_index icon, const int which, const bool enabled)
	{
		const bool hot = hover && _hover_button == which && enabled;
		if (hot) p.dc.draw_rounded_rect(b.inflate(-2), core::color(p.theme.handle), 4);
		const auto clr = !enabled ? core::color(p.theme.dim_text).aa(0.35f)
		                 : hot    ? core::color(p.theme.text)
		                          : core::color(p.theme.dim_text);
		ui::draw_icon(p.dc, icon, b, clr, {}, render::font_face::small_icons);
	};
	button(run, icon_index::run, 0, project.can_run);
	button(p.at(hit.console), icon_index::console, 1, true);
	button(p.at(hit.menu), icon_index::more, 2, true);
}

bool sidebar_overview::on_pointer_down(const core::pointi pt, const ui::pointer_down_event& e)
{
	if (e.button != platform::pointer_button::left) return false;
	const auto& l = _last_layout;
	if (!l.filter.is_empty() && l.filter.contains(pt))
	{
		if (on_clear_filter) on_clear_filter();
		return true;
	}
	if (!l.projects_header.is_empty() && l.projects_header.contains(pt))
	{
		if (on_toggle_projects) on_toggle_projects();
		return true;
	}
	size_t row = 0;
	for (size_t i = 0; i < _data.projects.size() && row < l.projects.size(); ++i)
	{
		if (!_data.projects_expanded && !_data.projects[i].current) continue;
		const auto& hit = l.projects[row++];
		if (!hit.row.contains(pt)) continue;
		if (!on_project) return true;
		if (hit.run.contains(pt) && _data.projects[i].can_run) on_project(i, project_button::run, hit.run);
		else if (hit.console.contains(pt)) on_project(i, project_button::console, hit.console);
		else if (hit.menu.contains(pt)) on_project(i, project_button::menu, hit.menu);
		else on_project(i, project_button::menu, hit.row);
		return true;
	}
	if (!_visible) return false;
	if (l.map.contains(pt))
	{
		if (const int ti = tile_at(pt); ti >= 0 && _data.model)
		{
			const auto& tile = _tiles[static_cast<size_t>(ti)];
			if (tile.file_id >= 0)
			{
				const auto& f = _data.model->files[static_cast<size_t>(tile.file_id)];
				if (on_open_file) on_open_file(f.path, f.in_review || f.git_code != 0);
				return true;
			}
		}
		if (on_open_map) on_open_map(_data.to_review > 0 ? explore::color_mode::findings : explore::color_mode::health);
		return true;
	}
	if (l.map_caption.contains(pt) && _data.to_review > 0)
	{
		if (on_open_review) on_open_review();
		return true;
	}
	if (l.bands.contains(pt) || l.bands_caption.contains(pt))
	{
		if (on_open_map) on_open_map(explore::color_mode::health);
		return true;
	}
	if (const int di = day_at(pt); di >= 0)
	{
		const auto day = _data.days[static_cast<size_t>(di)].day;
		if (on_filter_day) on_filter_day(_active_day == day ? 0 : day);
		return true;
	}
	return false;
}

bool sidebar_overview::on_pointer_move(const core::pointi pt, const ui::pointer_move_event&)
{
	const auto& l = _last_layout;
	const int tile = _visible && l.map.contains(pt) ? tile_at(pt) : -1;
	const int day = _visible ? day_at(pt) : -1;
	const bool bands = _visible && (l.bands.contains(pt) || l.bands_caption.contains(pt));
	const bool header = !l.projects_header.is_empty() && l.projects_header.contains(pt);
	const bool filter_clear = !l.filter.is_empty() && l.filter.contains(pt);
	int project = -1;
	int button = -1;
	size_t row = 0;
	for (size_t i = 0; i < _data.projects.size() && row < l.projects.size(); ++i)
	{
		if (!_data.projects_expanded && !_data.projects[i].current) continue;
		const auto& hit = l.projects[row++];
		if (!hit.row.contains(pt)) continue;
		project = static_cast<int>(i);
		button = hit.run.contains(pt) ? 0 : hit.console.contains(pt) ? 1 : hit.menu.contains(pt) ? 2 : -1;
		break;
	}
	if (tile != _hover_tile || day != _hover_day || bands != _hover_bands || header != _hover_header ||
	    project != _hover_project || button != _hover_button || filter_clear != _hover_filter_clear)
	{
		_hover_tile = tile;
		_hover_day = day;
		_hover_bands = bands;
		_hover_header = header;
		_hover_project = project;
		_hover_button = button;
		_hover_filter_clear = filter_clear;
		notify_invalidate();
	}
	return true;
}

bool sidebar_overview::on_pointer_up(const core::pointi, const ui::pointer_up_event&)
{
	return true;
}

void sidebar_overview::on_pointer_leave()
{
	if (_hover_tile < 0 && _hover_day < 0 && !_hover_bands && !_hover_header && _hover_project < 0 &&
	    !_hover_filter_clear)
		return;
	_hover_tile = -1;
	_hover_day = -1;
	_hover_bands = false;
	_hover_header = false;
	_hover_project = -1;
	_hover_button = -1;
	_hover_filter_clear = false;
	notify_invalidate();
}

bool sidebar_overview::on_wheel(const core::pointi, const ui::wheel_event&)
{
	return false;
}

void sidebar_overview::free_graphics_resources() const
{
	_tiles_model = nullptr;
}

std::string sidebar_overview::caption_text() const
{
	if (_hover_project >= 0 && _hover_project < static_cast<int>(_data.projects.size()))
	{
		const auto& p = _data.projects[static_cast<size_t>(_hover_project)];
		switch (_hover_button)
		{
		case 0:
			return p.can_run ? std::format("Run {}: {}", p.name, p.detail)
			                 : std::format("{} has no run command", p.name);
		case 1: return std::format("Open a console in {}", p.name);
		case 2: return std::format("Build, test and more for {}", p.name);
		default: return std::format("{} \xC2\xB7 {}", p.name, p.detail);
		}
	}
	return {};
}
