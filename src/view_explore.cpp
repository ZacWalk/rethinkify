// view_explore.cpp — Rendering, hit testing, linked brushing and interaction for Code Explore mode (F4).

#include "pch.h"
#include "view_explore.h"
#include "libdesktop/ui/charts.h"

namespace
{
	const char* month_full_name(const int m)
	{
		static constexpr const char* names[12] = {"January",   "February", "March",    "April",
		                                          "May",       "June",     "July",     "August",
		                                          "September", "October",  "November", "December"};
		return names[std::clamp(m, 1, 12) - 1];
	}

	core::color32 heat_color(const double t)
	{
		// Cool deep slate -> teal -> warm amber -> hot coral
		const double u = std::clamp(t, 0.0, 1.0);
		if (u < 0.35)
			return core::lerp(core::rgba(46, 56, 72), core::rgba(56, 146, 152), static_cast<int>(u / 0.35 * 255.0));
		if (u < 0.7)
			return core::lerp(core::rgba(56, 146, 152), core::rgba(224, 158, 66),
			                  static_cast<int>((u - 0.35) / 0.35 * 255.0));
		return core::lerp(core::rgba(224, 158, 66), core::rgba(226, 82, 74), static_cast<int>((u - 0.7) / 0.3 * 255.0));
	}

	core::color32 health_color(const float score)
	{
		// CodeScene-style Code Health [1..10]: coral (<5) -> amber (5..7.5) -> olive/gold (7.5..9) -> emerald (9..10)
		const float s = std::clamp(score, 1.0f, 10.0f);
		if (s >= 9.0f) return core::rgba(58, 174, 118);
		if (s >= 7.5f)
			return core::lerp(core::rgba(196, 174, 72), core::rgba(58, 174, 118),
			                  static_cast<int>((s - 7.5f) / 1.5f * 255.0f));
		if (s >= 5.0f)
			return core::lerp(core::rgba(222, 134, 62), core::rgba(196, 174, 72),
			                  static_cast<int>((s - 5.0f) / 2.5f * 255.0f));
		return core::lerp(core::rgba(218, 68, 72), core::rgba(222, 134, 62),
		                  static_cast<int>((s - 1.0f) / 4.0f * 255.0f));
	}
}

explore_view::explore_view(app_events& events) : ui::view_base(events.styles()), _events(events)
{
}

void explore_view::set_model(explore::model_ptr model)
{
	// Preserve the user's current zoom folder across background model refreshes (e.g. when git history arrives)
	std::string prev_zoom_rel;
	core::file_path prev_root;
	if (_model && _zoom_node != 0 && _zoom_node < _model->tree.size())
	{
		prev_zoom_rel = _model->tree[_zoom_node].rel_path;
		prev_root = _model->root_path;
	}

	_model = std::move(model);
	_zoom_node = 0;
	// A folder asked for before the model had it, else the one zoomed into before
	if (!_pending_zoom.empty())
	{
		prev_zoom_rel = std::exchange(_pending_zoom, {});
		prev_root = _model ? _model->root_path : core::file_path{};
	}
	if (_model && !prev_zoom_rel.empty() && _model->root_path == prev_root)
	{
		for (uint32_t i = 1; i < static_cast<uint32_t>(_model->tree.size()); ++i)
		{
			if (_model->tree[i].file_id < 0 && core::icmp(_model->tree[i].rel_path, prev_zoom_rel) == 0)
			{
				_zoom_node = i;
				break;
			}
		}
	}

	_tiles_model = nullptr;
	_graph_model = nullptr;
	_tl_model = nullptr;
	_tl_map_model = nullptr;
	if (!prev_root.is_empty() && _model && _model->root_path != prev_root) _tl_scroll_y = 0;
	clear_hover();
	invalidate();
	if (on_state_changed) on_state_changed();
}

void explore_view::set_lens(const explore::lens l)
{
	if (_lens == l) return;
	_lens = l;
	clear_hover();
	invalidate();
	if (_lens == explore::lens::trends && on_trends_needed) on_trends_needed();
	if (on_state_changed) on_state_changed();
}

void explore_view::set_timeline_shown(const bool shown)
{
	if (_timeline_on == shown) return;
	_timeline_on = shown;
	_tiles_model = nullptr;
	_graph_model = nullptr;
	clear_hover();
	invalidate();
	if (on_state_changed) on_state_changed();
}

void explore_view::set_trends(std::shared_ptr<const trends::model> model, const bool building)
{
	_trends = std::move(model);
	_trends_building = building;
	_hover_week = -1;
	invalidate();
}

void explore_view::set_color_mode(const explore::color_mode c)
{
	if (_color == c) return;
	_color = c;
	invalidate();
	if (on_state_changed) on_state_changed();
}

void explore_view::set_dep_scope(const explore::dep_scope s)
{
	if (_dep_scope == s) return;
	_dep_scope = s;
	_graph_model = nullptr;
	clear_hover();
	invalidate();
	if (on_state_changed) on_state_changed();
}

void explore_view::set_changes_as_map(const bool as_map)
{
	if (_changes_as_map == as_map) return;
	_changes_as_map = as_map;
	_graph_model = nullptr;
	_tiles_model = nullptr;
	clear_hover();
	invalidate();
	if (on_state_changed) on_state_changed();
}

const explore::dep_graph& explore_view::current_graph() const noexcept
{
	static const explore::dep_graph empty_graph;
	if (!_model) return empty_graph;
	if (_lens == explore::lens::changes) return _model->changes.impact_graph;
	return _model->graph_for(_dep_scope);
}

void explore_view::zoom_to_node(const uint32_t node_index)
{
	if (!_model || node_index >= _model->tree.size()) return;
	if (_model->tree[node_index].file_id >= 0) return; // leaves open files rather than zooming
	_pending_zoom.clear();
	_zoom_node = node_index;
	_tiles_model = nullptr;
	clear_hover();

	// On-demand git history & status when zooming into a repository in mega-workspaces (e.g. C:\code)
	const int16_t ri = _model->tree[node_index].repo_index;
	if (on_zoom_repo && ri >= 0 && static_cast<size_t>(ri) < _model->repo_paths.size())
		on_zoom_repo(_model->repo_paths[static_cast<size_t>(ri)]);

	invalidate();
	if (on_state_changed) on_state_changed();
}

void explore_view::zoom_out()
{
	_pending_zoom.clear();
	if (!_model || _zoom_node == 0 || _zoom_node >= _model->tree.size()) return;
	const auto parent = _model->tree[_zoom_node].parent;
	_zoom_node = parent >= 0 ? static_cast<uint32_t>(parent) : 0u;
	_tiles_model = nullptr;
	clear_hover();
	invalidate();
	if (on_state_changed) on_state_changed();
}

std::string explore_view::zoom_path() const
{
	if (!_model || _zoom_node >= _model->tree.size()) return {};
	const auto& n = _model->tree[_zoom_node];
	return n.rel_path.empty() ? n.name : n.rel_path;
}

std::string explore_view::zoom_folder() const
{
	if (!_model || _zoom_node == 0 || _zoom_node >= _model->tree.size()) return _pending_zoom;
	return _model->tree[_zoom_node].rel_path;
}

void explore_view::zoom_to_folder(const std::string_view folder)
{
	_pending_zoom.clear();
	if (folder.empty())
	{
		if (_zoom_node != 0 && _model)
		{
			_zoom_node = 0;
			_tiles_model = nullptr;
			clear_hover();
			invalidate();
			if (on_state_changed) on_state_changed();
		}
		return;
	}
	if (_model)
		for (uint32_t i = 1; i < static_cast<uint32_t>(_model->tree.size()); ++i)
			if (_model->tree[i].file_id < 0 && core::icmp(_model->tree[i].rel_path, folder) == 0)
			{
				zoom_to_node(i);
				return;
			}
	_pending_zoom = std::string(folder);
}

std::vector<std::pair<std::string, uint32_t>> explore_view::zoom_crumbs() const
{
	std::vector<std::pair<std::string, uint32_t>> out;
	if (!_model || _zoom_node == 0 || _zoom_node >= _model->tree.size()) return out;
	int32_t cur = static_cast<int32_t>(_zoom_node);
	while (cur > 0 && cur < static_cast<int32_t>(_model->tree.size()))
	{
		const auto& n = _model->tree[static_cast<size_t>(cur)];
		out.emplace_back(n.name, static_cast<uint32_t>(cur));
		cur = n.parent;
	}
	std::ranges::reverse(out);
	return out;
}

void explore_view::clear_hover()
{
	_hover_pill = -1;
	_hover_tile = -1;
	_hover_graph_node = -1;
	_hover_hotspot = -1;
	_hover_tl_row = -1;
	_hover_dsm_row = -1;
	_hover_dsm_col = -1;
	_hover_week = -1;
	_brushing_from_left = false;
	_brushing_from_right = false;
	_brushed_files.clear();
	_brushed_days.clear();
}

void explore_view::ensure_layout(render::draw_context& dc) const
{
	const auto scale = dc.scale_factor;
	const auto font = render::make_font(_theme.list_font);
	const int lh = std::max(14, dc.measure_text("X", font, render::text_style::single_line, 1000, 0).cy);
	const int w = _view_extent.cx;
	const int h = _view_extent.cy;
	const int head_h = std::max(30, lh + core::round(14 * scale));
	const int brief_h = _lens == explore::lens::changes ? std::max(26, lh + core::round(10 * scale)) : 0;
	const int body_top = std::min(h, head_h + brief_h);
	const int body_bot = std::max(body_top, h);
	const int legend_h = _lens == explore::lens::trends ? 0 : std::max(22, lh + core::round(6 * scale));
	const int left_bot = std::max(body_top, body_bot - legend_h);
	const bool timeline = timeline_visible();
	const int split_x = timeline ? std::clamp(core::round(w * 0.64), 180, std::max(180, w - 180)) : w + 1;
	const int map_w = std::max(34, core::round(44 * scale));

	_topbar_rect = {0, 0, w, std::min(h, head_h)};
	_briefing_rect = brief_h > 0 ? core::recti{0, head_h, w, body_top} : core::recti{};
	_left_rect = {0, body_top, split_x - 1, left_bot};
	_legend_rect = legend_h > 0 ? core::recti{0, left_bot, split_x - 1, body_bot} : core::recti{};
	if (timeline)
	{
		_right_rect = {split_x + 1, body_top, w, body_bot};
		_minimap_rect = {std::max(_right_rect.left, _right_rect.right - map_w), body_top, _right_rect.right, body_bot};
		_timeline_rect = {_right_rect.left, body_top, _minimap_rect.left, body_bot};
	}
	else
	{
		_right_rect = {};
		_minimap_rect = {};
		_timeline_rect = {};
	}
	_footer_rect = {};
	build_pills(dc, font, 0, head_h);

	if (timeline) ensure_timeline_layout(std::max(22, lh + 6), std::max(24, lh + 8));
	if (showing_treemap()) ensure_treemap_layout();
	else if (showing_graph()) ensure_graph_layout();
	if (timeline) ensure_timeline_minimap();
}

void explore_view::build_pills(render::draw_context& dc, const render::font_face font, const int top,
                               const int height) const
{
	_pills.clear();
	const int pad = std::max(8, core::round(10 * dc.scale_factor));
	const int gap = std::max(4, core::round(4 * dc.scale_factor));
	const int y0 = top + std::max(3, height / 6);
	const int y1 = top + height - std::max(3, height / 6);
	const auto width_of = [&](const std::string_view text)
	{
		return dc.measure_text(text, font, render::text_style::single_line, 1000, 0).cx + pad * 2;
	};

	// The lenses, as tabs from the left
	int x = pad;
	const std::pair<explore::lens, const char*> lenses[] = {{explore::lens::map, "Map"},
	                                                        {explore::lens::changes, "Changes"},
	                                                        {explore::lens::dependencies, "Dependencies"},
	                                                        {explore::lens::hotspots, "Hotspots"},
	                                                        {explore::lens::trends, "Trends"}};
	for (const auto& [lens, label] : lenses)
	{
		const int pw = width_of(label);
		_pills.push_back({{x, y0, x + pw, y1}, label, _lens == lens, 0, static_cast<int>(lens)});
		x += pw + gap;
	}
	const int tabs_end = x;

	// The lens's options, from the right, nearest the content they change
	std::vector<pill_button> options;
	const auto option = [&](std::string label, const bool active, const int group, const int value)
	{
		options.push_back({{}, std::move(label), active, group, value});
	};
	if (_lens == explore::lens::map)
	{
		option("Language", _color == explore::color_mode::language, 1, static_cast<int>(explore::color_mode::language));
		option("Heat", _color == explore::color_mode::heat, 1, static_cast<int>(explore::color_mode::heat));
		option("Health", _color == explore::color_mode::health, 1, static_cast<int>(explore::color_mode::health));
		option("Git", _color == explore::color_mode::git, 1, static_cast<int>(explore::color_mode::git));
		option("Findings", _color == explore::color_mode::findings, 1, static_cast<int>(explore::color_mode::findings));
	}
	else if (_lens == explore::lens::changes)
	{
		option("Impact Graph", !_changes_as_map, 5, 0);
		option("Change Map", _changes_as_map, 5, 1);
	}
	else if (_lens == explore::lens::dependencies)
	{
		option(_model && _model->predominantly_polyglot ? "Imports" : "Includes",
		       _dep_scope == explore::dep_scope::includes, 2, static_cast<int>(explore::dep_scope::includes));
		option("File", _dep_scope == explore::dep_scope::active_file, 2,
		       static_cast<int>(explore::dep_scope::active_file));
		option("Repos", _dep_scope == explore::dep_scope::repos, 2, static_cast<int>(explore::dep_scope::repos));
		option("Targets", _dep_scope == explore::dep_scope::targets, 2, static_cast<int>(explore::dep_scope::targets));
		option("Matrix", _dep_scope == explore::dep_scope::dsm, 2, static_cast<int>(explore::dep_scope::dsm));
	}
	if (showing_treemap() && _zoom_node != 0) option("\xE2\x86\x91 Up", false, 3, 0);
	if (_lens == explore::lens::map || _lens == explore::lens::hotspots) option("Timeline", _timeline_on, 7, 0);
	option("Code (Esc)", false, 4, 0);

	int right = _view_extent.cx - pad;
	for (auto it = options.rbegin(); it != options.rend(); ++it)
	{
		const int pw = width_of(it->label);
		if (right - pw < tabs_end + gap) break;
		it->rect = {right - pw, y0, right, y1};
		right -= pw + gap;
	}
	for (auto& o : options)
		if (!o.rect.is_empty()) _pills.push_back(std::move(o));
}

void explore_view::ensure_treemap_layout() const
{
	if (!_model)
	{
		_tiles.clear();
		return;
	}
	const auto inner = _left_rect.inflate(-6, -6);
	if (_tiles_model == _model.get() && _tiles_zoom == _zoom_node && _tiles_bounds == inner) return;
	_tiles = explore::layout_treemap(*_model, _zoom_node, inner, 18, 4);
	_tiles_model = _model.get();
	_tiles_zoom = _zoom_node;
	_tiles_bounds = inner;
}

void explore_view::ensure_graph_layout() const
{
	if (!_model)
	{
		_graph_nodes.clear();
		return;
	}
	const int top_hdr = _lens == explore::lens::changes ? 24 : 0;
	const core::recti inner{_left_rect.left + 14, _left_rect.top + 14 + top_hdr, _left_rect.right - 14,
	                        _left_rect.bottom - 14};
	if (_graph_model == _model.get() && _graph_scope == _dep_scope && _graph_lens == _lens && _graph_bounds == inner)
		return;
	_graph_nodes.clear();
	_graph_model = _model.get();
	_graph_scope = _dep_scope;
	_graph_lens = _lens;
	_graph_bounds = inner;

	const auto& g = current_graph();
	if (g.nodes.empty() || inner.width() < 60 || inner.height() < 60) return;

	// Group nodes into 3 crisp left-to-right layers (0 = core/deps, 1 = mid, 2 = entries/dependents).
	std::array<std::vector<uint32_t>, 3> cols;
	for (uint32_t i = 0; i < static_cast<uint32_t>(g.nodes.size()); ++i)
		cols[std::min<uint8_t>(g.nodes[i].layer, 2u)].push_back(i);

	int active_cols = 0;
	for (const auto& c : cols)
		if (!c.empty()) ++active_cols;
	if (active_cols == 0) return;

	// A small graph stays compact and centred rather than spread over the whole lens
	const int col_w = std::min(inner.width() / active_cols, 320);
	const int box_w = std::clamp(col_w - 22, 80, 210);
	const int left = inner.left + (inner.width() - col_w * active_cols) / 2;
	int col_slot = 0;

	for (int ci = 0; ci < 3; ++ci)
	{
		const auto& list = cols[ci];
		if (list.empty()) continue;
		const int cx = left + col_slot * col_w + (col_w - box_w) / 2;
		const int n = static_cast<int>(list.size());
		const int slot_h = std::clamp(inner.height() / std::max(1, n), 22, 54);
		const int box_h = std::clamp(slot_h - 6, 18, 30);
		const int total_h = n * slot_h;
		const int start_y = inner.top + std::max(0, (inner.height() - total_h) / 2);

		for (int i = 0; i < n; ++i)
		{
			const int y = start_y + i * slot_h + (slot_h - box_h) / 2;
			_graph_nodes.push_back({list[static_cast<size_t>(i)], {cx, y, cx + box_w, y + box_h}});
		}
		++col_slot;
	}
}

void explore_view::ensure_timeline_layout(const int row_h, const int header_h) const
{
	if (!_model)
	{
		_tl_rows.clear();
		_tl_content_height = 0;
		return;
	}
	if (_tl_model == _model.get() && !_tl_rows.empty()) return;
	_tl_rows.clear();
	_tl_model = _model.get();

	int y = 6;
	if (_model->repos_total > 1 && _model->repos_with_history < _model->repos_total)
	{
		const int notice_h = row_h + 2;
		_tl_rows.push_back(
			{false, false, true, -1,
		     std::format("Git history loaded for {} of {} repos \xE2\x80\x94 zoom a repo or open a file to load more",
		                 _model->repos_with_history, _model->repos_total),
		     y, y + notice_h});
		y += notice_h + 4;
	}
	if (_model->uncommitted_files > 0 || !_model->changes.items.empty())
	{
		const int card_h = row_h + 14;
		_tl_rows.push_back({false, true, false, -1, {}, y, y + card_h});
		y += card_h + 6;
	}

	int cur_year = -1;
	int cur_month = -1;
	for (int di = 0; di < static_cast<int>(_model->days.size()); ++di)
	{
		const auto& d = _model->days[static_cast<size_t>(di)];
		const auto dt = core::date_t::from_days(d.day).date();
		if (dt.year != cur_year || dt.month != cur_month)
		{
			cur_year = dt.year;
			cur_month = dt.month;
			_tl_rows.push_back({true, false, false, -1, std::format("{} {}", month_full_name(dt.month), dt.year), y,
			                    y + header_h});
			y += header_h;
		}
		_tl_rows.push_back({false, false, false, di, {}, y, y + row_h});
		y += row_h;
	}
	_tl_content_height = y + 12;
	const int max_scroll = std::max(0, _tl_content_height - _timeline_rect.height());
	_tl_scroll_y = std::clamp(_tl_scroll_y, 0, max_scroll);
}

void explore_view::ensure_timeline_minimap() const
{
	const auto ext = _minimap_rect.extent();
	if (!_model || ext.cx < 8 || ext.cy < 8 || _tl_content_height <= 0) return;
	if (_tl_map_model == _model.get() && _tl_map_extent == ext) return;

	_tl_minimap.reset(ext);
	_tl_map_model = _model.get();
	_tl_map_extent = ext;

	const core::sizei content{ext.cx, _tl_content_height};
	const int bar_left = 4;
	const int bar_max_w = std::max(4, ext.cx - 8);
	const uint64_t max_churn = static_cast<uint64_t>(std::max<int64_t>(1, _model->max_day_churn));

	for (const auto& r : _tl_rows)
	{
		if (r.is_header || r.is_notice) continue;
		if (r.is_working_tree)
		{
			const auto pr = _tl_minimap.project({bar_left, r.top, ext.cx - 4, r.bottom}, content);
			_tl_minimap.fill(pr, ui::scroll_map::pixel_color(core::rgba(224, 152, 74)));
			continue;
		}
		if (r.day_index < 0 || r.day_index >= static_cast<int>(_model->days.size())) continue;
		const auto& d = _model->days[static_cast<size_t>(r.day_index)];
		const uint64_t score = d.from_git
		                           ? static_cast<uint64_t>(std::max<int64_t>(1, d.added + d.removed) + d.commits * 15)
		                           : static_cast<uint64_t>(d.file_ids.size());
		const double frac = ui::chart_log_height(score, max_churn);
		const int bw = std::max(2, core::round(frac * bar_max_w));
		const auto pr = _tl_minimap.project({bar_left, r.top, bar_left + bw, r.bottom}, content);
		const auto clr = d.from_git ? core::rgba(78, 185, 138) : core::rgba(96, 156, 214);
		_tl_minimap.fill(pr, ui::scroll_map::pixel_color(clr));
	}
}

void explore_view::scroll_timeline_to(const int y)
{
	const int max_scroll = std::max(0, _tl_content_height - _timeline_rect.height());
	const int next = std::clamp(y, 0, max_scroll);
	if (next != _tl_scroll_y)
	{
		_tl_scroll_y = next;
		invalidate();
	}
}

void explore_view::update_brush_from_left()
{
	_brushed_days.clear();
	_brushing_from_left = false;
	_brushing_from_right = false;
	if (!_model) return;

	auto add_file_days = [&](const uint32_t fid)
	{
		if (fid < _model->file_days.size())
			for (const uint32_t d : _model->file_days[fid]) _brushed_days.insert(d);
	};

	if (showing_treemap() && _hover_tile >= 0 && _hover_tile < static_cast<int>(_tiles.size()))
	{
		_brushing_from_left = true;
		const auto& t = _tiles[static_cast<size_t>(_hover_tile)];
		if (t.file_id >= 0) add_file_days(static_cast<uint32_t>(t.file_id));
		else
		{
			std::vector<uint32_t> fids;
			explore::collect_subtree_files(*_model, t.node_index, fids);
			for (const uint32_t fid : fids) add_file_days(fid);
		}
	}
	else if (showing_graph() && _hover_graph_node >= 0 && _hover_graph_node < static_cast<int>(_graph_nodes.size()))
	{
		_brushing_from_left = true;
		const auto& g = current_graph();
		const uint32_t ni = _graph_nodes[static_cast<size_t>(_hover_graph_node)].node_index;
		if (ni < g.nodes.size())
		{
			if (g.nodes[ni].file_id >= 0) add_file_days(static_cast<uint32_t>(g.nodes[ni].file_id));
			else if (g.nodes[ni].repo_index >= 0)
			{
				const auto ri = g.nodes[ni].repo_index;
				for (uint32_t fid = 0; fid < static_cast<uint32_t>(_model->files.size()); ++fid)
					if (_model->files[fid].repo_index == ri) add_file_days(fid);
			}
		}
	}
	else if (showing_dsm() && _hover_dsm_row >= 0 && _hover_dsm_row < static_cast<int>(_model->dsm.nodes.size()))
	{
		_brushing_from_left = true;
		const auto rfid = _model->dsm.nodes[static_cast<size_t>(_hover_dsm_row)].file_id;
		if (rfid >= 0) add_file_days(static_cast<uint32_t>(rfid));
		if (_hover_dsm_col >= 0 && _hover_dsm_col < static_cast<int>(_model->dsm.nodes.size()))
		{
			const auto cfid = _model->dsm.nodes[static_cast<size_t>(_hover_dsm_col)].file_id;
			if (cfid >= 0) add_file_days(static_cast<uint32_t>(cfid));
		}
	}
	else if (_lens == explore::lens::hotspots && _hover_hotspot >= 0 &&
	         _hover_hotspot < static_cast<int>(_model->hotspots.size()))
	{
		_brushing_from_left = true;
		add_file_days(_model->hotspots[static_cast<size_t>(_hover_hotspot)].file_id);
	}
}

void explore_view::update_brush_from_right()
{
	_brushed_files.assign(_model ? _model->files.size() : 0, 0);
	_brushing_from_right = false;
	_brushing_from_left = false;
	if (!_model || _hover_tl_row < 0 || _hover_tl_row >= static_cast<int>(_tl_rows.size())) return;

	const auto& r = _tl_rows[static_cast<size_t>(_hover_tl_row)];
	if (r.is_working_tree)
	{
		_brushing_from_right = true;
		for (const uint32_t fid : _model->uncommitted_file_ids)
			if (fid < _brushed_files.size()) _brushed_files[fid] = 1;
		for (uint32_t fid = 0; fid < static_cast<uint32_t>(_model->files.size()); ++fid)
			if (_model->files[fid].in_review) _brushed_files[fid] = 1;
	}
	else if (!r.is_header && r.day_index >= 0 && r.day_index < static_cast<int>(_model->days.size()))
	{
		_brushing_from_right = true;
		for (const uint32_t fid : _model->days[static_cast<size_t>(r.day_index)].file_ids)
			if (fid < _brushed_files.size()) _brushed_files[fid] = 1;
	}
}

core::color32 explore_view::tile_color(const explore::treemap_tile& tile) const
{
	if (!_model || tile.node_index >= _model->tree.size()) return _theme.handle;
	const auto& node = _model->tree[tile.node_index];
	const auto* f = tile.file_id >= 0 && tile.file_id < static_cast<int>(_model->files.size())
	                    ? &_model->files[static_cast<size_t>(tile.file_id)]
	                    : nullptr;

	const auto eff_color = _lens == explore::lens::changes ? explore::color_mode::git : _color;
	switch (eff_color)
	{
	case explore::color_mode::language: return code::category_color(f ? f->cat : node.dominant_cat);
	case explore::color_mode::heat:
	{
		const int64_t churn = f ? (f->churn_lines + static_cast<int64_t>(f->commits) * 20)
		                        : (node.churn_lines + static_cast<int64_t>(node.commits) * 20);
		const double share = ui::chart_log_height(static_cast<uint64_t>(std::max<int64_t>(0, churn)),
		                                          static_cast<uint64_t>(std::max<int64_t>(1, _model->max_file_churn)));
		return heat_color(share);
	}
	case explore::color_mode::health:
	{
		if (f) return code::is_code_category(f->cat) ? health_color(f->health_score) : core::rgba(56, 60, 70);
		return health_color(node.avg_health);
	}
	case explore::color_mode::git:
	{
		// Change-Lit Map: unchanged files dimmed, changed ones lit by how they changed, the untouched 1-hop blast
		// radius in cyan, and reviewed files muted
		if (f)
		{
			const bool changed = f->in_review || f->git_code != 0;
			if (changed && f->is_reviewed) return core::rgba(92, 118, 96);
			if (f->git_code == 'A' || f->git_code == 'U') return core::rgba(104, 198, 138);
			if (f->git_code == 'D') return core::rgba(224, 108, 117);
			if (changed) return core::rgba(232, 174, 82);
			if (f->is_blast_radius) return core::rgba(58, 148, 194);
			return core::rgba(44, 48, 56);
		}
		if (node.dirty_files > 0) return core::rgba(196, 148, 76);
		if (node.blast_files > 0) return core::rgba(52, 118, 156);
		return core::rgba(42, 46, 54);
	}
	case explore::color_mode::findings:
	{
		// Where the review found something to look at in what changed since the checkpoint
		const auto severity = [](const uint8_t worst)
		{
			return worst >= 2 ? core::rgba(226, 84, 80)
			                  : (worst == 1 ? core::rgba(228, 168, 70) : core::rgba(96, 150, 206));
		};
		if (f)
		{
			if (f->findings > 0) return severity(f->worst_finding);
			if (f->in_review) return core::rgba(82, 150, 108);
			return core::rgba(46, 50, 58);
		}
		if (node.findings > 0) return core::lerp(core::rgba(46, 50, 58), severity(node.worst_finding), 200);
		return node.dirty_files > 0 ? core::rgba(64, 112, 84) : core::rgba(44, 48, 56);
	}
	}
	return _theme.handle;
}

void explore_view::hotspot_rects(core::recti& plot, core::recti& table) const noexcept
{
	const bool show_table = _left_rect.height() >= 360;
	const int table_h = show_table ? std::clamp(_left_rect.height() * 34 / 100, 148, 204) : 0;
	const core::recti upper{_left_rect.left, _left_rect.top, _left_rect.right, _left_rect.bottom - table_h};
	plot = upper.inflate(-36, -28);
	table = show_table ? core::recti{_left_rect.left + 14, _left_rect.bottom - table_h + 6, _left_rect.right - 14,
	                                 _left_rect.bottom - 6}
	                   : core::recti{};
}

core::pointi explore_view::hotspot_pos(const explore::hotspot_point& pt, const core::recti& plot) const
{
	const int x = plot.left + core::round(pt.x_norm * plot.width());
	const int y = plot.bottom - core::round(pt.y_norm * plot.height());
	return {x, y};
}

int explore_view::hit_test_tile(const core::pointi pt) const
{
	for (int i = static_cast<int>(_tiles.size()) - 1; i >= 0; --i)
		if (_tiles[static_cast<size_t>(i)].rect.contains(pt)) return i;
	return -1;
}

int explore_view::hit_test_graph_node(const core::pointi pt) const
{
	for (int i = 0; i < static_cast<int>(_graph_nodes.size()); ++i)
		if (_graph_nodes[static_cast<size_t>(i)].rect.contains(pt)) return i;
	return -1;
}

int explore_view::hit_test_hotspot(const core::pointi pt) const
{
	if (!_model || _model->hotspots.empty()) return -1;
	core::recti plot, table;
	hotspot_rects(plot, table);

	if (!table.is_empty() && table.contains(pt))
	{
		constexpr int header_h = 22;
		constexpr int row_h = 24;
		const int y_rel = pt.y - (table.top + header_h);
		if (y_rel >= 0)
		{
			const int row = y_rel / row_h;
			const int max_rows = std::min<int>(static_cast<int>(_model->hotspots.size()),
			                                   std::max(0, (table.height() - header_h) / row_h));
			if (row >= 0 && row < max_rows) return row;
		}
		return -1;
	}

	if (!plot.inflate(10, 10).contains(pt)) return -1;
	int best = -1;
	int best_d2 = 10 * 10;
	for (int i = 0; i < static_cast<int>(_model->hotspots.size()); ++i)
	{
		const auto p = hotspot_pos(_model->hotspots[static_cast<size_t>(i)], plot);
		const int dx = p.x - pt.x;
		const int dy = p.y - pt.y;
		if (const int d2 = dx * dx + dy * dy; d2 <= best_d2)
		{
			best_d2 = d2;
			best = i;
		}
	}
	return best;
}

int explore_view::hit_test_timeline_row(const core::pointi pt) const
{
	if (!_timeline_rect.contains(pt) || _tl_rows.empty()) return -1;
	const int cy = pt.y - _timeline_rect.top + _tl_scroll_y;
	// O(log N) binary search over monotonically increasing timeline row bounds
	const auto it = std::ranges::lower_bound(_tl_rows, cy, {}, &timeline_row::bottom);
	if (it != _tl_rows.end() && cy >= it->top && cy < it->bottom) return static_cast<int>(it - _tl_rows.begin());
	return -1;
}

std::string explore_view::footer_text() const
{
	if (!_model) return "Building Explore model...";

	if (showing_treemap() && _hover_tile >= 0 && _hover_tile < static_cast<int>(_tiles.size()))
	{
		const auto& t = _tiles[static_cast<size_t>(_hover_tile)];
		const auto& n = _model->tree[t.node_index];
		if (t.file_id >= 0)
		{
			const auto& f = _model->files[static_cast<size_t>(t.file_id)];
			const auto worst = !f.worst_fn_name.empty() && f.max_complexity > 0
			                       ? std::format(" · worst: {} (cx {}, L{})", f.worst_fn_name, f.max_complexity,
			                                     f.worst_fn_line)
			                       : std::string{};
			const auto dups = f.duplicate_blocks > 0 ? std::format(" · {} dups", f.duplicate_blocks) : std::string{};
			return std::format("{} · {} · Health {:.1f}/10{} · nest {}{} · Ca {}/Ce {}{}{}{}", f.rel_path,
			                   code::format_bytes(f.bytes), f.health_score, worst, f.max_nesting, dups, f.in_degree,
			                   f.out_degree, f.in_cycle ? " · CYCLE" : "", f.is_blast_radius ? " · blast radius" : "",
			                   f.is_missing_twin ? " · missing test/twin" : "");
		}
		return std::format("{} · {} files · Health {:.1f}/10 · {} changed · {} blast · click to zoom",
		                   n.rel_path.empty() ? n.name : n.rel_path, n.file_count, n.avg_health, n.dirty_files,
		                   n.blast_files);
	}

	if (showing_graph() && _hover_graph_node >= 0 && _hover_graph_node < static_cast<int>(_graph_nodes.size()))
	{
		const auto& g = current_graph();
		const auto& n = g.nodes[_graph_nodes[static_cast<size_t>(_hover_graph_node)].node_index];
		return std::format("{} · Ca {} / Ce {} · I={:.2f} · Health {:.1f}/10{}",
		                   n.subtitle.empty() ? n.label : n.subtitle, n.in_degree, n.out_degree, n.instability,
		                   n.health_score, n.in_cycle ? " · IN CYCLE" : "");
	}

	if (showing_dsm() && _hover_dsm_row >= 0 && _hover_dsm_row < static_cast<int>(_model->dsm.nodes.size()))
	{
		const auto& rnode = _model->dsm.nodes[static_cast<size_t>(_hover_dsm_row)];
		if (_hover_dsm_col >= 0 && _hover_dsm_col < static_cast<int>(_model->dsm.nodes.size()) &&
		    _hover_dsm_col != _hover_dsm_row)
		{
			const auto& cnode = _model->dsm.nodes[static_cast<size_t>(_hover_dsm_col)];
			const size_t n = _model->dsm.nodes.size();
			const uint8_t cell = _model->dsm.cells[static_cast<size_t>(_hover_dsm_row) * n +
			                                       static_cast<size_t>(_hover_dsm_col)];
			if (cell == 2)
				return std::format("VIOLATION / CYCLE: {} depends on {} (higher/cyclic layer)", rnode.label,
				                   cnode.label);
			if (cell == 1) return std::format("{} depends on {} (clean layered dependency)", rnode.label, cnode.label);
		}
		return std::format("{} · Ca {} / Ce {} · Instability {:.2f} · Health {:.1f}/10", rnode.subtitle,
		                   rnode.in_degree, rnode.out_degree, rnode.instability, rnode.health_score);
	}

	if (_lens == explore::lens::hotspots && _hover_hotspot >= 0 &&
	    _hover_hotspot < static_cast<int>(_model->hotspots.size()))
	{
		const auto& f = _model->files[_model->hotspots[static_cast<size_t>(_hover_hotspot)].file_id];
		const auto worst = !f.worst_fn_name.empty() && f.max_complexity > 0
		                       ? std::format(" · worst: {} (L{})", f.worst_fn_name, f.worst_fn_line)
		                       : std::string{};
		const auto dups = f.duplicate_blocks > 0 ? std::format(" · {} dups", f.duplicate_blocks) : std::string{};
		return std::format("Hotspot: {} · cx {} (total {}, nest {}){} · Health {:.1f}/10{} · {} commits · {} churn",
		                   f.rel_path, f.max_complexity, f.total_complexity, f.max_nesting, worst, f.health_score, dups,
		                   f.commits, f.churn_lines);
	}

	if (_hover_tl_row >= 0 && _hover_tl_row < static_cast<int>(_tl_rows.size()))
	{
		const auto& r = _tl_rows[static_cast<size_t>(_hover_tl_row)];
		if (r.is_working_tree)
			return std::format(
				"To review: {} files changed (+{} \xE2\x88\x92{}) \xE2\x80\x94 click to open the Review queue",
				_model->changes.total_changed_files, _model->changes.total_added, _model->changes.total_removed);
		if (!r.is_header && r.day_index >= 0)
		{
			const auto& d = _model->days[static_cast<size_t>(r.day_index)];
			if (d.from_git)
				return std::format("{} · {} commits · {} files · +{} \xE2\x88\x92{} — click or drag range to filter",
				                   code::format_day(d.day), d.commits, d.file_ids.size(), d.added, d.removed);
			return std::format("{} · {} files modified on disk — click to filter", code::format_day(d.day),
			                   d.file_ids.size());
		}
	}

	if (_lens == explore::lens::trends && _trends && _hover_week >= 0 &&
	    _hover_week < static_cast<int>(_trends->weeks.size()))
	{
		const auto& wk = _trends->weeks[static_cast<size_t>(_hover_week)];
		return std::format(
			"Week of {} \xC2\xB7 {} commits \xC2\xB7 +{} \xE2\x88\x92{} \xC2\xB7 complexity +{} \xE2\x88\x92{} "
			"\xC2\xB7 {} complex, {} long functions \xC2\xB7 {} duplicate blocks \xC2\xB7 assertions +{} "
			"\xE2\x88\x92{} \xC2\xB7 early churn {} lines \xE2\x80\x94 click to filter the files",
			code::format_day(wk.first_day), wk.commits, wk.added, wk.removed, wk.complexity_added,
			wk.complexity_removed, wk.complex_functions, wk.long_functions, wk.duplicate_blocks, wk.assertions_added,
			wk.assertions_removed, wk.early_churn);
	}

	const auto worst = _model->worst_file >= 0 && static_cast<size_t>(_model->worst_file) < _model->files.size()
	                       ? std::format(" \xC2\xB7 worst {} {:.1f}",
	                                     _model->files[static_cast<size_t>(_model->worst_file)].name,
	                                     _model->files[static_cast<size_t>(_model->worst_file)].health_score)
	                       : std::string{};
	return std::format("{} \xC2\xB7 {} files \xC2\xB7 Health: hotspots {:.1f}, by size {:.1f}, mean {:.1f}{} \xC2\xB7 "
	                   "NCCD {:.2f} \xC2\xB7 {} cycles",
	                   zoom_path(), _model->files.size(), _model->hotspot_health, _model->line_weighted_health,
	                   _model->avg_health, worst, _model->nccd, _model->cycle_count);
}

void explore_view::draw_topbar(render::draw_context& dc, const render::font_face font) const
{
	dc.draw_rect(_topbar_rect, core::color(_theme.header_background));
	dc.draw_rect({_topbar_rect.left, _topbar_rect.bottom - 1, _topbar_rect.right, _topbar_rect.bottom},
	             core::color(_theme.line));

	// Lenses are tabs, underlined when chosen; options are quieter pills, filled when on
	const int bar_h = std::max(2, core::round(2 * dc.scale_factor));
	for (int i = 0; i < static_cast<int>(_pills.size()); ++i)
	{
		const auto& p = _pills[static_cast<size_t>(i)];
		const bool hover = i == _hover_pill;
		if (p.kind == 0)
		{
			if (hover && !p.active) dc.draw_rounded_rect(p.rect, core::color(_theme.handle_hover), 4);
			if (p.active)
				dc.draw_rect({p.rect.left + 4, p.rect.bottom - bar_h, p.rect.right - 4, p.rect.bottom},
				             core::color(_theme.focus_handle));
			dc.draw_text(p.label, p.rect, font, render::text_style::single_line_center,
			             core::color(p.active || hover ? _theme.text : _theme.dim_text), {});
			continue;
		}
		const auto bg = p.active ? core::lerp(_theme.tool_background, _theme.focus_handle, 150)
		                         : (hover ? _theme.handle_hover : core::lighten(_theme.header_background, 0.04f));
		dc.draw_rounded_rect(p.rect, core::color(bg), 4);
		dc.draw_text(p.label, p.rect, font, render::text_style::single_line_center,
		             core::color(p.active || hover ? _theme.text : _theme.dim_text), {});
	}
}

void explore_view::draw_briefing(render::draw_context& dc, const render::font_face font) const
{
	if (_briefing_rect.is_empty() || !_model) return;
	const render::scoped_clip clip(dc, _briefing_rect);
	dc.draw_rect(_briefing_rect, core::color(core::darken(_theme.header_background, 0.08f)));
	dc.draw_rect({_briefing_rect.left, _briefing_rect.bottom - 1, _briefing_rect.right, _briefing_rect.bottom},
	             core::color(_theme.line));

	const auto& cb = _model->changes;
	int x = _briefing_rect.left + 10;
	const int y0 = _briefing_rect.top + 3;
	const int y1 = _briefing_rect.bottom - 3;
	const int right_lim = _briefing_rect.right - 10;

	auto add_badge = [&](const std::string_view text, const core::color32 accent)
	{
		const int tw = dc.measure_text(text, font, render::text_style::single_line, 600, 0).cx;
		const int bw = tw + 14;
		if (x + bw > right_lim) return;
		const core::recti r{x, y0, x + bw, y1};
		dc.draw_rounded_rect(r, core::color(core::lerp(_theme.tool_background, accent, 58)), 3);
		dc.draw_border(r.inflate(-1), r, core::color(accent).aa(0.55f), core::color(accent).aa(0.55f));
		dc.draw_text(text, r, font, render::text_style::single_line_center, core::color(_theme.text), {});
		x += bw + 6;
	};

	if (cb.total_changed_files == 0)
	{
		dc.draw_text("Nothing changed since the checkpoint \xE2\x80\x94 nothing to review.",
		             _briefing_rect.inflate(-10, 0), font, render::text_style::single_line,
		             core::color(_theme.dim_text), {});
		return;
	}

	add_badge(std::format("{} changed (+{} \xE2\x88\x92{})", cb.total_changed_files, cb.total_added, cb.total_removed),
	          core::rgba(228, 168, 76));
	uint32_t findings = 0;
	uint8_t worst = 0;
	for (const auto& it : cb.items)
	{
		findings += it.findings;
		worst = std::max(worst, it.worst_finding);
	}
	if (findings > 0)
		add_badge(std::format("{} findings", findings),
		          worst >= 2 ? core::rgba(226, 84, 80) : core::rgba(228, 168, 70));
	if (cb.net_complexity_delta != 0)
		add_badge(std::format("complexity {:+}", cb.net_complexity_delta),
		          cb.net_complexity_delta > 0 ? core::rgba(224, 146, 68) : core::rgba(74, 184, 124));
	if (cb.reviewed_files > 0)
		add_badge(std::format("{}/{} reviewed", cb.reviewed_files, cb.total_changed_files), core::rgba(82, 194, 128));
	add_badge(std::format("{} blast-radius files", cb.blast_radius_files.size()), core::rgba(68, 164, 212));
	if (cb.changed_in_cycles > 0) add_badge(std::format("{} in cycle", cb.changed_in_cycles), core::rgba(228, 78, 78));
	else add_badge("0 cycles", core::rgba(74, 184, 124));
	if (cb.total_duplicate_blocks > 0)
		add_badge(std::format("{} dup blocks", cb.total_duplicate_blocks), core::rgba(224, 146, 68));
	if (cb.missing_test_count > 0)
		add_badge(std::format("{} missing tests", cb.missing_test_count), core::rgba(226, 94, 88));
	else add_badge("tests paired", core::rgba(74, 184, 124));
	add_badge(std::format("Hotspot health {:.1f}", _model->hotspot_health), health_color(_model->hotspot_health));
}

void explore_view::draw_treemap(render::draw_context& dc, const render::font_face font) const
{
	if (!_model || _tiles.empty())
	{
		dc.draw_text("No files indexed in this folder.", _left_rect, font, render::text_style::single_line_center,
		             core::color(_theme.dim_text), {});
		return;
	}

	const render::scoped_clip clip(dc, _left_rect);
	for (int i = 0; i < static_cast<int>(_tiles.size()); ++i)
	{
		const auto& t = _tiles[static_cast<size_t>(i)];
		const auto& n = _model->tree[t.node_index];
		const bool is_hov = i == _hover_tile;

		if (t.is_group_header)
		{
			const auto bg = is_hov ? _theme.handle_hover : core::darken(_theme.tool_background, 0.14f);
			dc.draw_rect(t.rect, core::color(bg));
			dc.draw_text(n.name, t.rect.inflate(-4, 0), font, render::text_style::single_line,
			             core::color(_theme.text), {});
			continue;
		}

		bool highlighted = false;
		if (_brushing_from_right)
		{
			if (t.file_id >= 0 && t.file_id < static_cast<int>(_brushed_files.size()))
				highlighted = _brushed_files[static_cast<size_t>(t.file_id)] != 0;
		}

		auto clr = tile_color(t);
		if (_brushing_from_right && !highlighted) clr = core::lerp(_theme.tool_background, clr, 64);
		else if (is_hov || highlighted) clr = core::lighten(clr, 0.22f);

		const auto box = t.rect.inflate(-1, -1);
		if (box.is_empty()) continue;
		dc.draw_rect(box, core::color(clr));

		const bool is_change_overlay = _lens == explore::lens::changes || _color == explore::color_mode::git;
		const bool missing_twin_border =
			is_change_overlay &&
			((t.file_id >= 0 && _model->files[static_cast<size_t>(t.file_id)].is_missing_twin) ||
		     (t.file_id < 0 && n.missing_twin_files > 0 && n.dirty_files == 0));

		if (is_hov || highlighted || missing_twin_border)
		{
			const auto border =
				core::color(is_hov ? _theme.text : (highlighted ? _theme.focus_handle : core::rgba(226, 94, 88)));
			dc.draw_border(box.inflate(-1), box, border, border);
		}

		if (box.width() >= 44 && box.height() >= 16)
		{
			const core::color cc(clr);
			const bool light_tile = cc.r * 0.299f + cc.g * 0.587f + cc.b * 0.114f > 0.46f;
			dc.draw_text(n.name, box.inflate(-3, -1), font, render::text_style::single_line,
			             core::color(light_tile ? core::rgba(18, 20, 24) : core::rgba(218, 224, 232)), {});
		}
	}
}

void explore_view::draw_dep_graph(render::draw_context& dc, const render::font_face font) const
{
	if (!_model) return;
	const auto& g = current_graph();
	if (g.nodes.empty())
	{
		const auto msg =
			_lens == explore::lens::changes
				? std::string("Nothing changed since the checkpoint.")
				: (_dep_scope == explore::dep_scope::targets
		               ? "No build targets discovered yet (CMake, Cargo.toml, or .csproj)."
		               : (_dep_scope == explore::dep_scope::repos
		                      ? "Single repository workspace (open a multi-repo folder to view repo graph)."
		                      : (_dep_scope == explore::dep_scope::active_file
		                             ? "Open a source file (or right-click a node) to view its 1-hop neighborhood."
		                             : "No #include or import edges indexed yet.")));
		dc.draw_text(msg, _left_rect.inflate(-16, -16), font, render::text_style::multiline_center,
		             core::color(_theme.dim_text), {});
		return;
	}

	const render::scoped_clip clip(dc, _left_rect);

	// Column headers in Change Impact Graph make the causal flow unmistakable in 1 second!
	if (_lens == explore::lens::changes)
	{
		std::array<bool, 3> col_used{};
		for (const auto& n : g.nodes) col_used[std::min<uint8_t>(n.layer, 2u)] = true;
		int active_cols = 0;
		for (const bool u : col_used)
			if (u) ++active_cols;
		if (active_cols > 0)
		{
			static constexpr const char* col_titles[3] = {"1. Changed Core", "2. Changed Logic",
			                                              "3. Blast Radius & Tests"};
			const int col_w = (_left_rect.width() - 28) / active_cols;
			int slot = 0;
			for (int ci = 0; ci < 3; ++ci)
			{
				if (!col_used[ci]) continue;
				const int cx = _left_rect.left + 14 + slot * col_w;
				dc.draw_text(col_titles[ci], {cx, _left_rect.top + 6, cx + col_w, _left_rect.top + 26}, font,
				             render::text_style::single_line_center, core::color(_theme.group_text), {});
				++slot;
			}
		}
	}

	const int32_t focus_node = (_hover_graph_node >= 0 && _hover_graph_node < static_cast<int>(_graph_nodes.size()))
	                               ? static_cast<int32_t>(
										 _graph_nodes[static_cast<size_t>(_hover_graph_node)].node_index)
	                               : -1;

	// Build node_index -> rect lookup
	std::vector<core::recti> rects(g.nodes.size());
	for (const auto& gn : _graph_nodes)
		if (gn.node_index < rects.size()) rects[gn.node_index] = gn.rect;

	// Classify nodes connected to focus_node (1 = incoming dependent, 2 = outgoing dependency)
	std::vector<uint8_t> rel(g.nodes.size(), 0);
	if (focus_node >= 0)
	{
		for (const auto& e : g.edges)
		{
			if (static_cast<int32_t>(e.to) == focus_node) rel[e.from] = 1; // dependent ("who breaks")
			if (static_cast<int32_t>(e.from) == focus_node) rel[e.to] = 2; // dependency ("what it pulls in")
		}
	}

	// Draw edges first (highlighting Tarjan cycles in coral red!)
	for (const auto& e : g.edges)
	{
		if (e.from >= rects.size() || e.to >= rects.size()) continue;
		const auto& a = rects[e.from];
		const auto& b = rects[e.to];
		if (a.is_empty() || b.is_empty()) continue;

		const bool is_in = focus_node >= 0 && static_cast<int32_t>(e.to) == focus_node;
		const bool is_out = focus_node >= 0 && static_cast<int32_t>(e.from) == focus_node;
		core::color line_clr = e.in_cycle ? core::color(core::rgba(228, 76, 76)).aa(focus_node >= 0 ? 0.45f : 0.85f)
		                                  : core::color(_theme.line).aa(focus_node >= 0 ? 0.18f : 0.45f);
		if (is_in) line_clr = core::color(core::rgba(232, 152, 72));  // amber = blast radius
		if (is_out) line_clr = core::color(core::rgba(86, 168, 232)); // blue = pulls in

		const core::pointd p1{static_cast<double>(a.left < b.left ? a.right : a.left),
		                      static_cast<double>(a.center().y)};
		const core::pointd p2{static_cast<double>(a.left < b.left ? b.left : b.right),
		                      static_cast<double>(b.center().y)};
		const core::pointd mid{(p1.X + p2.X) * 0.5, (p1.Y + p2.Y) * 0.5};
		const std::array<core::pointd, 3> pts{p1, {mid.X, p1.Y}, p2};
		dc.draw_polyline(pts, line_clr);
	}

	// Draw nodes
	for (int i = 0; i < static_cast<int>(_graph_nodes.size()); ++i)
	{
		const auto& gn = _graph_nodes[static_cast<size_t>(i)];
		const auto& n = g.nodes[gn.node_index];
		const bool is_hov = i == _hover_graph_node;
		const bool brushed = _brushing_from_right && n.file_id >= 0 &&
		                     n.file_id < static_cast<int>(_brushed_files.size()) &&
		                     _brushed_files[static_cast<size_t>(n.file_id)] != 0;

		core::color32 base_clr = code::category_color(n.cat);
		if (_lens == explore::lens::changes && n.change_role != 0)
		{
			if (n.change_role == 1) base_clr = core::rgba(228, 158, 66);      // Changed Core (warm gold)
			else if (n.change_role == 2) base_clr = core::rgba(196, 156, 86); // Changed Logic (amber)
			else if (n.change_role == 3) base_clr = core::rgba(62, 158, 206); // Blast Radius (cyan)
			else if (n.change_role == 4) base_clr = core::rgba(218, 86, 86);  // Missing Twin/Test (coral)
			else if (n.change_role == 5) base_clr = core::rgba(76, 188, 126); // Updated Test (emerald)
		}

		auto fill = core::lerp(_theme.tool_background, base_clr, 125);
		if (focus_node >= 0 && !is_hov && rel[gn.node_index] == 0) fill = core::lerp(_theme.tool_background, fill, 60);
		else if (is_hov || brushed) fill = core::lighten(fill, 0.25f);

		dc.draw_rounded_rect(gn.rect, core::color(fill), 4);
		if (is_hov || brushed || rel[gn.node_index] != 0 || n.in_cycle || n.change_role == 4)
		{
			const auto bclr = is_hov || brushed      ? _theme.text
			                  : n.in_cycle           ? core::rgba(232, 76, 76)
			                  : n.change_role == 4   ? core::rgba(226, 94, 88)
			                  : rel[gn.node_index] == 1 ? core::rgba(232, 152, 72)
			                                            : core::rgba(86, 168, 232);
			dc.draw_border(gn.rect.inflate(-1), gn.rect, core::color(bclr), core::color(bclr));
		}

		const auto text_rect = gn.rect.inflate(-6, 0);
		const size_t max_chars = static_cast<size_t>(std::max(8, text_rect.width() / 7));
		std::string display_label;
		std::string_view shown = n.label;
		if (n.label.size() > max_chars)
		{
			// Preserve distinctive suffix for long dotted names (e.g. Microsoft.M365.Storage.Client.Tests ->
			// …Storage.Client.Tests) and middle-ellipsis for non-dotted names.
			const size_t tail_budget = max_chars > 3 ? max_chars - 2 : max_chars;
			if (const auto dot_pos = n.label.find('.', n.label.size() - std::min(n.label.size(), tail_budget));
			    dot_pos != std::string::npos && dot_pos + 2 < n.label.size() &&
			    n.label.size() - dot_pos - 1 >= tail_budget / 2)
			{
				display_label = "\xE2\x80\xA6";
				display_label.append(n.label.substr(dot_pos + 1));
			}
			else if (n.label.find('.') != std::string::npos)
			{
				display_label = "\xE2\x80\xA6";
				display_label.append(n.label.substr(n.label.size() - tail_budget));
			}
			else
			{
				const size_t head = (max_chars - 1) / 2;
				const size_t tail = max_chars - 1 - head;
				display_label.assign(n.label.substr(0, head));
				display_label.append("\xE2\x80\xA6");
				display_label.append(n.label.substr(n.label.size() - tail));
			}
			shown = display_label;
		}
		dc.draw_text(shown, text_rect, font, render::text_style::single_line_center, core::color(_theme.text), {});
	}
}

void explore_view::draw_dsm(render::draw_context& dc, const render::font_face font) const
{
	if (!_model || _model->dsm.nodes.empty())
	{
		dc.draw_text("No dependency matrix available yet.", _left_rect.inflate(-16, -16), font,
		             render::text_style::multiline_center, core::color(_theme.dim_text), {});
		return;
	}

	const render::scoped_clip clip(dc, _left_rect);
	const auto& dsm = _model->dsm;
	const int n = static_cast<int>(dsm.nodes.size());
	const auto inner = _left_rect.inflate(-12, -12);
	const int label_w = std::clamp(inner.width() / 3, 110, 190);
	const int avail_w = std::max(40, inner.width() - label_w - 8);
	const int avail_h = std::max(40, inner.height() - 22);
	const int cell_px = std::clamp(std::min(avail_w, avail_h) / std::max(1, n), 10, 22);
	const int grid_sz = cell_px * n;
	const int gx = inner.left + label_w + 6 + std::max(0, (avail_w - grid_sz) / 2);
	const int gy = inner.top + 18 + std::max(0, (avail_h - grid_sz) / 2);
	_dsm_grid_rect = {gx, gy, gx + grid_sz, gy + grid_sz};
	_dsm_cell_px = cell_px;
	_dsm_label_w = label_w;

	// Header caption explaining row -> col reading direction
	dc.draw_text(std::format("Row depends on Column   ·   NCCD {:.2f}   ·   {} cycles", _model->nccd,
	                         _model->cycle_count),
	             {inner.left, inner.top, inner.right, inner.top + 16}, font, render::text_style::single_line,
	             core::color(_theme.dim_text), {});

	// Subtle row/column hover crosshairs
	if (_hover_dsm_row >= 0 && _hover_dsm_row < n)
	{
		const int ry = gy + _hover_dsm_row * cell_px;
		dc.draw_rect({inner.left, ry, gx + grid_sz, ry + cell_px}, core::color(_theme.handle_hover).aa(0.45f));
	}
	if (_hover_dsm_col >= 0 && _hover_dsm_col < n)
	{
		const int cx = gx + _hover_dsm_col * cell_px;
		dc.draw_rect({cx, gy, cx + cell_px, gy + grid_sz}, core::color(_theme.handle_hover).aa(0.35f));
	}

	// Row labels (sorted stable foundations at top -> volatile consumers at bottom)
	for (int r = 0; r < n; ++r)
	{
		const int ry = gy + r * cell_px;
		const auto& nd = dsm.nodes[static_cast<size_t>(r)];
		const bool is_hov = r == _hover_dsm_row || r == _hover_dsm_col;
		const auto txt_clr = nd.in_cycle ? core::rgba(232, 112, 112) : (is_hov ? _theme.text : _theme.dim_text);
		dc.draw_text(std::format("{:2} {}", r + 1, nd.label), {inner.left, ry, gx - 6, ry + cell_px}, font,
		             render::text_style::single_line_far, core::color(txt_clr), {});
	}

	// Matrix cells
	for (int r = 0; r < n; ++r)
	{
		for (int c = 0; c < n; ++c)
		{
			const core::recti cr{gx + c * cell_px, gy + r * cell_px, gx + (c + 1) * cell_px, gy + (r + 1) * cell_px};
			const auto cell_box = cr.inflate(-1, -1);
			if (r == c)
			{
				const auto dclr = core::lerp(_theme.tool_background, code::category_color(dsm.nodes[r].cat), 100);
				dc.draw_rect(cell_box, core::color(dclr));
				continue;
			}
			const uint8_t v = dsm.cells[static_cast<size_t>(r) * static_cast<size_t>(n) + static_cast<size_t>(c)];
			if (v == 0)
			{
				const auto empty_clr = r > c ? core::darken(_theme.tool_background, 0.06f)
				                             : core::darken(_theme.tool_background, 0.14f);
				dc.draw_rect(cell_box, core::color(empty_clr));
			}
			else if (v == 1)
			{
				dc.draw_rect(cell_box, core::color(core::rgba(72, 152, 214)));
			}
			else
			{
				dc.draw_rect(cell_box, core::color(core::rgba(228, 76, 76)));
			}
		}
	}
	dc.draw_border(_dsm_grid_rect.inflate(-1), _dsm_grid_rect, core::color(_theme.line), core::color(_theme.line));
}

void explore_view::draw_hotspots(render::draw_context& dc, const render::font_face font) const
{
	if (!_model || _model->hotspots.empty())
	{
		dc.draw_text("No hotspot data available yet.", _left_rect, font, render::text_style::single_line_center,
		             core::color(_theme.dim_text), {});
		return;
	}

	const render::scoped_clip clip(dc, _left_rect);
	core::recti plot, table;
	hotspot_rects(plot, table);
	if (plot.width() < 40 || plot.height() < 40) return;

	// Subtle danger-zone quadrant tint (upper-right = High Complexity + High Churn)
	const core::recti danger{plot.left + plot.width() / 2, plot.top, plot.right, plot.top + plot.height() / 2};
	dc.draw_rect(danger, core::color(core::rgba(220, 75, 70)).aa(0.08f));

	// Axes & gridlines
	const auto grid_clr = core::color(_theme.line).aa(0.5f);
	dc.draw_rect({plot.left, plot.top, plot.left + 1, plot.bottom}, core::color(_theme.line));
	dc.draw_rect({plot.left, plot.bottom - 1, plot.right, plot.bottom}, core::color(_theme.line));
	dc.draw_rect({plot.left + plot.width() / 2, plot.top, plot.left + plot.width() / 2 + 1, plot.bottom}, grid_clr);
	dc.draw_rect({plot.left, plot.top + plot.height() / 2, plot.right, plot.top + plot.height() / 2 + 1}, grid_clr);

	const auto x_axis_lbl = _model->total_commits > 0 ? "Cognitive Complexity (log) \xE2\x86\x92"
	                                                  : "Size (log bytes) \xE2\x86\x92";
	const auto y_axis_lbl = _model->total_commits > 0 ? "\xE2\x86\x91 Churn / Edits"
	                                                  : "\xE2\x86\x91 Cognitive Complexity";
	dc.draw_text(x_axis_lbl, {plot.left, plot.bottom + 4, plot.right, plot.bottom + 24}, font,
	             render::text_style::single_line_center, core::color(_theme.dim_text), {});
	dc.draw_text(y_axis_lbl, {plot.left + 4, _left_rect.top + 4, plot.left + 210, plot.top}, font,
	             render::text_style::single_line, core::color(_theme.dim_text), {});
	dc.draw_text("High complexity \xC3\x97 churn", {danger.left + 8, danger.top + 4, danger.right - 8, danger.top + 22},
	             font, render::text_style::single_line, core::color(core::rgba(226, 128, 118)).aa(0.85f), {});

	// Draw dots back to front colored by Code Health (top hotspots last so they stay clickable & visible)
	for (int i = static_cast<int>(_model->hotspots.size()) - 1; i >= 0; --i)
	{
		const auto& pt = _model->hotspots[static_cast<size_t>(i)];
		const auto& f = _model->files[pt.file_id];
		const bool is_hov = i == _hover_hotspot;
		const bool brushed = _brushing_from_right && pt.file_id < _brushed_files.size() &&
		                     _brushed_files[pt.file_id] != 0;
		const auto c = hotspot_pos(pt, plot);
		const int r = is_hov || brushed ? 7 : (i < 12 ? 5 : 3);

		auto clr = health_color(f.health_score);
		if (_brushing_from_right && !brushed) clr = core::lerp(_theme.tool_background, clr, 70);
		dc.draw_rounded_rect({c.x - r, c.y - r, c.x + r, c.y + r}, core::color(clr), r);
		if (is_hov)
			dc.draw_border({c.x - r - 2, c.y - r - 2, c.x + r + 2, c.y + r + 2},
			               {c.x - r - 1, c.y - r - 1, c.x + r + 1, c.y + r + 1}, core::color(_theme.text),
			               core::color(_theme.text));

		if (is_hov)
		{
			const auto lbl = !f.worst_fn_name.empty()
			                     ? std::format("{} \xC2\xB7 {} (cx {})", f.name, f.worst_fn_name, f.max_complexity)
			                     : f.name;
			const bool flip_left = c.x > plot.right - 220;
			const core::recti lr = flip_left
			                           ? core::recti{std::max(plot.left + 4, c.x - 240), c.y - 9, c.x - r - 6, c.y + 10}
			                           : core::recti{c.x + r + 6, c.y - 9, std::min(plot.right - 4, c.x + 240),
			                                         c.y + 10};
			dc.draw_text(lbl, lr, font,
			             flip_left ? render::text_style::single_line_far : render::text_style::single_line,
			             core::color(_theme.text), {});
		}
	}

	// Ranked clickable "Top Refactor Targets" panel directly below the scatter plot
	if (!table.is_empty())
	{
		constexpr int header_h = 22;
		constexpr int row_h = 24;
		dc.draw_rect({table.left, table.top, table.right, table.top + 1}, core::color(_theme.line));
		dc.draw_text("Top Refactor Targets — click to jump to worst function · right-click for 1-hop deps",
		             {table.left + 4, table.top + 3, table.right - 4, table.top + header_h}, font,
		             render::text_style::single_line, core::color(_theme.dim_text), {});

		const int max_rows = std::min<int>(static_cast<int>(_model->hotspots.size()),
		                                   std::max(0, (table.height() - header_h) / row_h));
		for (int i = 0; i < max_rows; ++i)
		{
			const auto& f = _model->files[_model->hotspots[static_cast<size_t>(i)].file_id];
			const core::recti row{table.left, table.top + header_h + i * row_h, table.right,
			                      table.top + header_h + (i + 1) * row_h - 2};
			const bool is_hov = i == _hover_hotspot;
			if (is_hov) dc.draw_rounded_rect(row, core::color(_theme.handle_hover), 3);

			// Health badge pill
			const core::recti badge{row.left + 4, row.top + 3, row.left + 42, row.bottom - 3};
			const auto hclr = health_color(f.health_score);
			dc.draw_rounded_rect(badge, core::color(hclr).aa(0.85f), 3);
			dc.draw_text(std::format("{:.1f}", f.health_score), badge, font, render::text_style::single_line_center,
			             core::color(core::rgba(16, 18, 22)), {});

			// File path + worst function + metrics
			const int metrics_w = std::min(220, row.width() / 3);
			const auto fn_part = !f.worst_fn_name.empty()
			                         ? std::format("{}  ·  {} (L{})", f.rel_path, f.worst_fn_name, f.worst_fn_line)
			                         : f.rel_path;
			dc.draw_text(fn_part, {badge.right + 10, row.top, row.right - metrics_w - 8, row.bottom}, font,
			             render::text_style::single_line, core::color(is_hov ? _theme.text : _theme.text), {});

			const auto dup_part = f.duplicate_blocks > 0 ? std::format(" · {} dup", f.duplicate_blocks) : std::string{};
			const auto metrics = std::format("cx {} · n {}{} · {}c", f.max_complexity, f.max_nesting, dup_part,
			                                 f.commits);
			dc.draw_text(metrics, {row.right - metrics_w, row.top, row.right - 6, row.bottom}, font,
			             render::text_style::single_line_far, core::color(_theme.dim_text), {});
		}
	}
}

void explore_view::draw_timeline(render::draw_context& dc, const render::font_face font) const
{
	if (!_model) return;
	const render::scoped_clip clip(dc, _right_rect);
	const uint64_t max_churn = static_cast<uint64_t>(std::max<int64_t>(1, _model->max_day_churn));

	const int drag_lo = _tl_dragging ? std::min(_tl_drag_anchor, _tl_drag_current) : -1;
	const int drag_hi = _tl_dragging ? std::max(_tl_drag_anchor, _tl_drag_current) : -1;

	// O(log N) binary search to first visible timeline row for smooth 60 FPS scrolling on 10,000+ day histories.
	const auto first_it = std::ranges::lower_bound(_tl_rows, _tl_scroll_y, {}, &timeline_row::bottom);
	const int start_idx = static_cast<int>(first_it - _tl_rows.begin());
	for (int i = start_idx; i < static_cast<int>(_tl_rows.size()); ++i)
	{
		const auto& r = _tl_rows[static_cast<size_t>(i)];
		const core::recti rb{_timeline_rect.left + 8, _timeline_rect.top + r.top - _tl_scroll_y,
		                     _timeline_rect.right - 8, _timeline_rect.top + r.bottom - _tl_scroll_y};
		if (rb.top >= _timeline_rect.bottom) break;
		if (rb.bottom <= _timeline_rect.top) continue;

		if (r.is_notice)
		{
			dc.draw_rounded_rect(rb, core::color(core::darken(_theme.tool_background, 0.08f)), 3);
			dc.draw_text(r.header_text, rb.inflate(-8, 0), font, render::text_style::single_line,
			             core::color(_theme.dim_text), {});
			continue;
		}

		if (r.is_header)
		{
			dc.draw_text(r.header_text, rb, font, render::text_style::single_line, core::color(_theme.group_text), {});
			dc.draw_rect({rb.left, rb.bottom - 1, rb.right, rb.bottom}, core::color(_theme.line).aa(0.5f));
			continue;
		}

		const bool is_hov = i == _hover_tl_row;
		const bool in_drag = drag_lo >= 0 && i >= drag_lo && i <= drag_hi;

		if (r.is_working_tree)
		{
			const auto bg = is_hov ? _theme.handle_hover
			                       : core::lerp(_theme.tool_background, core::rgba(224, 152, 74), 48);
			dc.draw_rounded_rect(rb, core::color(bg), 4);
			dc.draw_border(rb.inflate(-1), rb, core::color(core::rgba(224, 152, 74)),
			               core::color(core::rgba(224, 152, 74)));
			const auto title = std::format("To review: {} files (+{} \xE2\x88\x92{})  \xC2\xB7  {} uncommitted",
			                               _model->changes.total_changed_files, _model->changes.total_added,
			                               _model->changes.total_removed, _model->uncommitted_files);
			dc.draw_text(title, rb.inflate(-8, 0), font, render::text_style::single_line, core::color(_theme.text), {});
			continue;
		}

		if (r.day_index < 0 || r.day_index >= static_cast<int>(_model->days.size())) continue;
		const auto& d = _model->days[static_cast<size_t>(r.day_index)];
		const bool brushed = _brushing_from_left && _brushed_days.contains(d.day);

		if (in_drag || is_hov || brushed)
		{
			const auto bg = in_drag ? _theme.focus_handle
			                        : (brushed ? core::lerp(_theme.tool_background, _theme.focus_handle, 120)
			                                   : _theme.handle_hover);
			dc.draw_rounded_rect(rb, core::color(bg), 3);
		}

		// Date label on left
		const int date_w = 56;
		dc.draw_text(code::format_short_day(d.day), {rb.left + 4, rb.top + 2, rb.left + date_w, rb.bottom - 2}, font,
		             render::text_style::single_line, core::color(brushed || is_hov ? _theme.text : _theme.dim_text),
		             {});

		// Logarithmic churn bar split into added (green) and removed (red)
		const int bar_left = rb.left + date_w + 4;
		const int bar_max = std::max(24, std::min(140, (rb.width() - date_w) / 2));
		const uint64_t score = d.from_git
		                           ? static_cast<uint64_t>(std::max<int64_t>(1, d.added + d.removed) + d.commits * 15)
		                           : static_cast<uint64_t>(d.file_ids.size());
		const int bar_w = std::max(4, core::round(ui::chart_log_height(score, max_churn) * bar_max));
		const int bar_y = rb.top + std::max(3, (rb.height() - 10) / 2);
		const int bar_h = std::max(6, rb.height() - 10);

		if (d.from_git && d.added + d.removed > 0)
		{
			const int add_w = std::clamp(static_cast<int>(
											 (static_cast<double>(d.added) / static_cast<double>(d.added + d.removed)) *
											 bar_w),
			                             0, bar_w);
			if (add_w > 0)
				dc.draw_rect({bar_left, bar_y, bar_left + add_w, bar_y + bar_h}, core::color(core::rgba(82, 196, 126)));
			if (add_w < bar_w)
				dc.draw_rect({bar_left + add_w, bar_y, bar_left + bar_w, bar_y + bar_h},
				             core::color(core::rgba(224, 102, 110)));
		}
		else
		{
			dc.draw_rect({bar_left, bar_y, bar_left + bar_w, bar_y + bar_h}, core::color(core::rgba(86, 156, 214)));
		}

		// Summary text to the right of the bar (commit subject or file count)
		const int text_left = bar_left + bar_max + 8;
		if (text_left < rb.right - 8)
		{
			std::string summary;
			if (d.from_git && !d.commit_refs.empty())
				summary = std::format("{}c  {}", d.commits, d.commit_refs.front().subject);
			else summary = std::format("{} files", d.file_ids.size());
			dc.draw_text(summary, {text_left, rb.top + 2, rb.right - 4, rb.bottom - 2}, font,
			             render::text_style::single_line, core::color(_theme.text), {});
		}
	}

	// Draw right-edge ui::scroll_map minimap + viewport thumb + left-brushed day ticks
	dc.draw_rect(_minimap_rect, core::color(core::darken(_theme.tool_background, 0.12f)));
	if (_tl_minimap.extent() == _minimap_rect.extent()) _tl_minimap.draw(dc, _minimap_rect.top_left(), 0.9f);

	if (_tl_content_height > 0)
	{
		const core::sizei content{_minimap_rect.width(), _tl_content_height};
		// Viewport frame over the minimap
		const int vtop = _minimap_rect.top +
		                 ui::scroll_map::project(_tl_scroll_y, _tl_content_height, _minimap_rect.height());
		const int vbot = _minimap_rect.top + ui::scroll_map::project(_tl_scroll_y + _timeline_rect.height(),
		                                                             _tl_content_height, _minimap_rect.height());
		const core::recti thumb{_minimap_rect.left, vtop, _minimap_rect.right, std::max(vtop + 8, vbot)};
		dc.draw_rect(thumb, core::color(_theme.handle).aa(0.35f));
		dc.draw_border(thumb.inflate(-1), thumb, core::color(_theme.text).aa(0.55f),
		               core::color(_theme.text).aa(0.55f));

		// Brushed day ticks when hovering a file/folder on the left
		if (_brushing_from_left && !_brushed_days.empty())
		{
			for (const auto& r : _tl_rows)
			{
				if (r.is_header || r.is_working_tree || r.day_index < 0) continue;
				const auto& d = _model->days[static_cast<size_t>(r.day_index)];
				if (!_brushed_days.contains(d.day)) continue;
				const auto pr = _tl_minimap.project({0, r.top, _minimap_rect.width(), r.bottom}, content);
				dc.draw_rect({_minimap_rect.left, _minimap_rect.top + pr.top, _minimap_rect.right,
				              _minimap_rect.top + std::max(pr.top + 2, pr.bottom)},
				             core::color(_theme.focus_handle));
			}
		}
	}
}

void explore_view::draw_legend(render::draw_context& dc, const render::font_face font) const
{
	if (_legend_rect.is_empty()) return;
	const render::scoped_clip clip(dc, _legend_rect);
	dc.draw_rect(_legend_rect, core::color(core::darken(_theme.tool_background, 0.06f)));
	dc.draw_rect({_legend_rect.left, _legend_rect.top, _legend_rect.right, _legend_rect.top + 1},
	             core::color(_theme.line).aa(0.45f));

	int x = _legend_rect.left + 10;
	const int cy = (_legend_rect.top + _legend_rect.bottom) / 2;
	const int right_lim = _legend_rect.right - 8;

	auto add_swatch = [&](const core::color32 clr, const std::string_view label)
	{
		const int tw = dc.measure_text(label, font, render::text_style::single_line, 400, 0).cx;
		if (x + 12 + tw > right_lim) return;
		dc.draw_rounded_rect({x, cy - 4, x + 8, cy + 4}, core::color(clr), 4);
		x += 11;
		dc.draw_text(label, {x, _legend_rect.top, std::min(right_lim, x + tw + 4), _legend_rect.bottom}, font,
		             render::text_style::single_line, core::color(_theme.dim_text), {});
		x += tw + 12;
	};

	auto add_hint = [&](const std::string_view text)
	{
		if (x + 40 >= right_lim) return;
		dc.draw_text(text, {x, _legend_rect.top, right_lim, _legend_rect.bottom}, font,
		             render::text_style::single_line_far, core::color(_theme.dim_text), {});
	};

	if (_lens == explore::lens::changes)
	{
		add_swatch(core::rgba(232, 174, 82), "Changed");
		add_swatch(core::rgba(76, 206, 130), "Test");
		add_swatch(core::rgba(62, 158, 206), "Blast");
		add_swatch(core::rgba(226, 94, 88), "Risk/Cycle");
		add_hint(_changes_as_map ? "click changed: diff" : "click: diff/open  \xC2\xB7  right-click: 1-hop");
	}
	else if (_lens == explore::lens::map)
	{
		if (_color == explore::color_mode::language && _model)
		{
			for (size_t c = 0; c < code::category_count; ++c)
			{
				if (_model->category_counts[c] == 0) continue;
				const auto cat = static_cast<code::category>(c);
				add_swatch(code::category_color(cat), code::category_short_name(cat));
			}
		}
		else if (_color == explore::color_mode::heat)
		{
			const int tw = dc.measure_text("Quiet", font, render::text_style::single_line, 200, 0).cx;
			dc.draw_text("Quiet", {x, _legend_rect.top, x + tw + 2, _legend_rect.bottom}, font,
			             render::text_style::single_line, core::color(_theme.dim_text), {});
			x += tw + 6;
			for (int s = 0; s < 5; ++s)
			{
				dc.draw_rect({x, cy - 4, x + 14, cy + 4}, core::color(heat_color(s / 4.0)));
				x += 14;
			}
			x += 6;
			dc.draw_text("High churn", {x, _legend_rect.top, right_lim, _legend_rect.bottom}, font,
			             render::text_style::single_line, core::color(_theme.dim_text), {});
		}
		else if (_color == explore::color_mode::health)
		{
			add_swatch(core::rgba(58, 174, 118), "Healthy 9–10");
			add_swatch(core::rgba(196, 174, 72), "Moderate 7–9");
			add_swatch(core::rgba(222, 134, 62), "Complex 5–7");
			add_swatch(core::rgba(218, 68, 72), "At Risk <5");
		}
		else if (_color == explore::color_mode::git)
		{
			add_swatch(core::rgba(232, 174, 82), "Modified");
			add_swatch(core::rgba(104, 198, 138), "Added");
			add_swatch(core::rgba(58, 148, 194), "Blast radius");
			add_swatch(core::rgba(92, 118, 96), "Reviewed");
			add_hint("click changed: diff");
		}
		else if (_color == explore::color_mode::findings)
		{
			add_swatch(core::rgba(226, 84, 80), "Needs eyes");
			add_swatch(core::rgba(228, 168, 70), "Caution");
			add_swatch(core::rgba(96, 150, 206), "Info");
			add_swatch(core::rgba(82, 150, 108), "Changed, nothing found");
			add_hint("click changed: diff");
		}
	}
	else if (_lens == explore::lens::dependencies)
	{
		if (_dep_scope == explore::dep_scope::dsm)
		{
			add_swatch(core::rgba(72, 152, 214), "Layered dep (below diag)");
			add_swatch(core::rgba(228, 76, 76), "Cycle / violation (above diag)");
			add_hint("click row: open file");
		}
		else
		{
			add_swatch(core::rgba(86, 168, 232), "Outgoing");
			add_swatch(core::rgba(232, 152, 72), "Incoming blast");
			add_swatch(core::rgba(228, 76, 76), "Cycle");
			add_hint(_dep_scope == explore::dep_scope::repos ? "click repo: zoom in Map"
			                                                 : "click: open  \xC2\xB7  right-click: 1-hop");
		}
	}
	else
	{
		add_swatch(health_color(9.5f), "8-10 Healthy");
		add_swatch(health_color(6.5f), "5-8 Watch");
		add_swatch(health_color(2.5f), "1-5 Refactor");
		add_hint("click: worst fn  \xC2\xB7  right-click: 1-hop");
	}
}

void explore_view::draw_footer(render::draw_context& dc, const render::font_face font) const
{
	dc.draw_rect(_footer_rect, core::color(_theme.header_background));
	dc.draw_rect({_footer_rect.left, _footer_rect.top, _footer_rect.right, _footer_rect.top + 1},
	             core::color(_theme.line));
	dc.draw_text(footer_text(), _footer_rect.inflate(-10, 0), font, render::text_style::single_line,
	             core::color(_theme.text), {});
}

void explore_view::paint(render::draw_context& dc, const bool) const
{
	ensure_layout(dc);
	const auto font = render::make_font(_theme.list_font);
	dc.draw_rect({0, 0, _view_extent.cx, _view_extent.cy}, core::color(_theme.tool_background));

	draw_topbar(dc, font);
	draw_briefing(dc, font);
	if (_lens == explore::lens::trends) draw_trends(dc, font);
	else if (showing_treemap()) draw_treemap(dc, font);
	else if (showing_dsm()) draw_dsm(dc, font);
	else if (showing_graph()) draw_dep_graph(dc, font);
	else draw_hotspots(dc, font);
	draw_legend(dc, font);

	if (timeline_visible())
	{
		dc.draw_rect({_left_rect.right, _left_rect.top, _right_rect.left, _right_rect.bottom},
		             core::color(_theme.line));
		draw_timeline(dc, font);
	}
}

int explore_view::hit_test_week(const core::pointi pt) const
{
	if (!_trends || _trends->weeks.empty() || _trends_bar_w <= 0 || !_trends_rect.contains(pt)) return -1;
	const int i = (pt.x - _trends_rect.left) / _trends_bar_w;
	return i >= 0 && i < static_cast<int>(_trends->weeks.size()) ? i : -1;
}

void explore_view::draw_trends(render::draw_context& dc, const render::font_face font) const
{
	const render::scoped_clip clip(dc, _left_rect);
	const int pad = std::max(12, core::round(16 * dc.scale_factor));
	const int lh = std::max(14, dc.measure_text("X", font, render::text_style::single_line, 1000, 0).cy);
	const auto area = _left_rect.inflate(-pad, -pad);
	_trends_rect = {};
	_trends_bar_w = 0;

	if (!_trends || _trends->weeks.empty())
	{
		const auto msg = _trends_building ? std::string("Reading history to work out what each week did to the code...")
		                 : _trends && !_trends->error.empty()
		                     ? _trends->error
		                     : std::string("No history to show: git history loads as repositories are read.");
		dc.draw_text(msg, area, font, render::text_style::single_line_center, core::color(_theme.dim_text), {});
		return;
	}

	const auto& weeks = _trends->weeks;
	const auto title =
		std::format("What each week's commits did to the code \xC2\xB7 {} weeks \xC2\xB7 {} commits read{}{}",
	                weeks.size(), _trends->commits_analysed, _trends->truncated ? " (bounded)" : "",
	                _trends_building ? " \xC2\xB7 updating..." : "");
	dc.draw_text(title, {area.left, area.top, area.right, area.top + lh + 4}, font, render::text_style::single_line,
	             core::color(_theme.text), {});

	// Three bands, one question each: did complexity grow, was code copied or tests weakened, was work redone
	const int top = area.top + lh + 12;
	const int label_h = lh + 6;
	const int avail = std::max(60, area.bottom - top - label_h);
	const int band1 = avail * 46 / 100;
	const int band2 = avail * 27 / 100;
	const int band3 = avail - band1 - band2 - 16;
	const int n = static_cast<int>(weeks.size());
	const int bar_w = std::max(4, area.width() / std::max(1, n));
	const int left = area.left;
	_trends_rect = {left, top, left + bar_w * n, top + avail};
	_trends_bar_w = bar_w;

	int32_t max_cx = 1;
	int64_t max_dup_tests = 1;
	int64_t max_churn = 1;
	for (const auto& wk : weeks)
	{
		max_cx = std::max({max_cx, wk.complexity_added, wk.complexity_removed});
		max_dup_tests = std::max<int64_t>({max_dup_tests, static_cast<int64_t>(wk.duplicate_blocks),
		                                   static_cast<int64_t>(wk.assertions_added),
		                                   static_cast<int64_t>(wk.assertions_removed)});
		max_churn = std::max(max_churn, std::max<int64_t>(wk.early_churn, wk.added + wk.removed));
	}

	const auto band_label = [&](const int y, const std::string_view text)
	{
		dc.draw_text(text, {area.left, y, area.right, y + lh + 2}, font, render::text_style::single_line,
		             core::color(_theme.dim_text), {});
	};

	// Band 1: complexity added above the axis, removed below; complex or long functions added marked over the bar
	const int b1_top = top + lh + 2;
	const int b1_mid = b1_top + (band1 - lh) / 2;
	band_label(top, "Complexity added (amber) and removed (green) \xC2\xB7 dots: complex or long functions added");
	dc.draw_rect({left, b1_mid, left + bar_w * n, b1_mid + 1}, core::color(_theme.line));
	const int half = std::max(8, (band1 - lh) / 2 - 4);
	for (int i = 0; i < n; ++i)
	{
		const auto& wk = weeks[static_cast<size_t>(i)];
		const int x0 = left + i * bar_w + 1;
		const int x1 = x0 + std::max(2, bar_w - 2);
		const bool hover = i == _hover_week;
		if (hover) dc.draw_rect({x0 - 1, top, x1 + 1, top + avail}, core::color(_theme.handle_hover).aa(0.5f));
		const int up = core::round(static_cast<double>(wk.complexity_added) / max_cx * half);
		const int down = core::round(static_cast<double>(wk.complexity_removed) / max_cx * half);
		if (up > 0) dc.draw_rect({x0, b1_mid - up, x1, b1_mid}, core::color(core::rgba(228, 158, 66)));
		if (down > 0) dc.draw_rect({x0, b1_mid + 1, x1, b1_mid + 1 + down}, core::color(core::rgba(74, 184, 124)));
		const auto marks = std::min<uint32_t>(wk.complex_functions + wk.long_functions, 6);
		for (uint32_t k = 0; k < marks; ++k)
		{
			const int cy = b1_mid - up - 6 - static_cast<int>(k) * 6;
			const int cx = (x0 + x1) / 2;
			dc.draw_rounded_rect({cx - 2, cy - 2, cx + 3, cy + 3}, core::color(core::rgba(226, 84, 80)), 2);
		}
	}

	// Band 2: duplicate blocks added, and test assertions added and removed
	const int b2_top = b1_top + band1 - lh + 8;
	band_label(b2_top, "Duplicate blocks added (coral) \xC2\xB7 test assertions added (green) and removed (red)");
	const int b2_base = b2_top + lh + 2 + band2 - lh - 4;
	const int b2_h = std::max(8, band2 - lh - 6);
	for (int i = 0; i < n; ++i)
	{
		const auto& wk = weeks[static_cast<size_t>(i)];
		const int x0 = left + i * bar_w + 1;
		const int w3 = std::max(1, (bar_w - 2) / 3);
		const auto bar = [&](const int slot, const int64_t value, const core::color32 clr)
		{
			const int hgt = core::round(static_cast<double>(value) / static_cast<double>(max_dup_tests) * b2_h);
			if (hgt > 0) dc.draw_rect({x0 + slot * w3, b2_base - hgt, x0 + (slot + 1) * w3, b2_base}, core::color(clr));
		};
		bar(0, wk.duplicate_blocks, core::rgba(226, 112, 92));
		bar(1, wk.assertions_added, core::rgba(82, 196, 126));
		bar(2, wk.assertions_removed, core::rgba(224, 84, 96));
	}
	dc.draw_rect({left, b2_base, left + bar_w * n, b2_base + 1}, core::color(_theme.line));

	// Band 3: lines changed, with the share redone within three weeks of being written
	const int b3_top = b2_base + 8;
	band_label(b3_top, "Lines changed (grey) and early churn: lines rewritten within 21 days (violet)");
	const int b3_base = b3_top + lh + 2 + std::max(8, band3 - lh - 4);
	const int b3_h = std::max(8, band3 - lh - 6);
	for (int i = 0; i < n; ++i)
	{
		const auto& wk = weeks[static_cast<size_t>(i)];
		const int x0 = left + i * bar_w + 1;
		const int x1 = x0 + std::max(2, bar_w - 2);
		const int all = core::round(static_cast<double>(wk.added + wk.removed) / static_cast<double>(max_churn) * b3_h);
		const int early = core::round(static_cast<double>(wk.early_churn) / static_cast<double>(max_churn) * b3_h);
		if (all > 0) dc.draw_rect({x0, b3_base - all, x1, b3_base}, core::color(core::rgba(86, 92, 104)));
		if (early > 0) dc.draw_rect({x0, b3_base - early, x1, b3_base}, core::color(core::rgba(150, 112, 214)));
	}
	dc.draw_rect({left, b3_base, left + bar_w * n, b3_base + 1}, core::color(_theme.line));

	// Week labels under the bars, as many as fit
	const int label_every = std::max(1, (dc.measure_text("Dec 31", font, render::text_style::single_line, 200, 0).cx +
	                                     12) /
	                                        std::max(1, bar_w));
	for (int i = 0; i < n; i += label_every)
	{
		const int x0 = left + i * bar_w;
		dc.draw_text(code::format_short_day(weeks[static_cast<size_t>(i)].first_day),
		             {x0, b3_base + 4, x0 + bar_w * label_every, b3_base + 4 + lh + 2}, font,
		             render::text_style::single_line, core::color(_theme.dim_text), {});
	}
}

bool explore_view::handle_key_event(const ui::key_event& e)
{
	if (e.key == platform::key::escape)
	{
		if (_tl_dragging)
		{
			_tl_dragging = false;
			invalidate();
			return true;
		}
		if (on_close) on_close();
		return true;
	}
	if (e.key == platform::key::backspace && showing_treemap() && _zoom_node != 0)
	{
		if (on_navigate) on_navigate();
		zoom_out();
		return true;
	}
	if (!e.keys.has_command_modifier())
	{
		if (e.key == platform::key::d1)
		{
			set_lens(explore::lens::map);
			return true;
		}
		if (e.key == platform::key::d2)
		{
			set_lens(explore::lens::changes);
			return true;
		}
		if (e.key == platform::key::d3)
		{
			set_lens(explore::lens::dependencies);
			return true;
		}
		if (e.key == platform::key::d4)
		{
			set_lens(explore::lens::hotspots);
			return true;
		}
		if (e.key == platform::key::d5)
		{
			set_lens(explore::lens::trends);
			return true;
		}
		if (e.key == platform::key::t)
		{
			set_timeline_shown(!_timeline_on);
			return true;
		}
		if (e.key == platform::key::down)
		{
			scroll_timeline_to(_tl_scroll_y + 32);
			return true;
		}
		if (e.key == platform::key::up)
		{
			scroll_timeline_to(_tl_scroll_y - 32);
			return true;
		}
		if (e.key == platform::key::page_down)
		{
			scroll_timeline_to(_tl_scroll_y + std::max(64, _timeline_rect.height() - 32));
			return true;
		}
		if (e.key == platform::key::page_up)
		{
			scroll_timeline_to(_tl_scroll_y - std::max(64, _timeline_rect.height() - 32));
			return true;
		}
	}
	return false;
}

void explore_view::handle_pointer_down(const ui::pointer_down_event& e)
{
	const bool is_right = e.button == platform::pointer_button::right;
	const bool is_left = e.button == platform::pointer_button::left;
	if (!is_left && !is_right) return;
	take_focus(false);

	// Right-click in Dependencies, Change Impact Graph, DSM, or Hotspots pivots 1-hop neighborhood onto file.
	if (is_right)
	{
		if (!_model || !_left_rect.contains(e.loc) || !on_focus_dep_file) return;
		if (showing_graph())
		{
			if (const int gi = hit_test_graph_node(e.loc); gi >= 0)
			{
				const auto& g = current_graph();
				const auto& n = g.nodes[_graph_nodes[static_cast<size_t>(gi)].node_index];
				if (n.file_id >= 0) on_focus_dep_file(_model->files[static_cast<size_t>(n.file_id)].path);
			}
		}
		else if (showing_dsm() && _hover_dsm_row >= 0 && _hover_dsm_row < static_cast<int>(_model->dsm.nodes.size()))
		{
			const auto fid = _model->dsm.nodes[static_cast<size_t>(_hover_dsm_row)].file_id;
			if (fid >= 0) on_focus_dep_file(_model->files[static_cast<size_t>(fid)].path);
		}
		else if (_lens == explore::lens::hotspots)
		{
			if (const int hi = hit_test_hotspot(e.loc); hi >= 0)
				on_focus_dep_file(_model->files[_model->hotspots[static_cast<size_t>(hi)].file_id].path);
		}
		return;
	}

	for (const auto& p : _pills)
	{
		if (!p.rect.contains(e.loc)) continue;
		if (p.kind == 0) set_lens(static_cast<explore::lens>(p.value));
		else if (p.kind == 1) set_color_mode(static_cast<explore::color_mode>(p.value));
		else if (p.kind == 2) set_dep_scope(static_cast<explore::dep_scope>(p.value));
		else if (p.kind == 3)
		{
			if (on_navigate) on_navigate();
			zoom_out();
		}
		else if (p.kind == 4 && on_close) on_close();
		else if (p.kind == 5) set_changes_as_map(p.value != 0);
		else if (p.kind == 7) set_timeline_shown(!_timeline_on);
		return;
	}

	if (_lens == explore::lens::trends)
	{
		if (const int wk = hit_test_week(e.loc); wk >= 0 && on_select_day_range)
		{
			const auto first = _trends->weeks[static_cast<size_t>(wk)].first_day;
			on_select_day_range(first, first + 6);
		}
		return;
	}

	if (_minimap_rect.contains(e.loc) && _tl_content_height > 0 && _minimap_rect.height() > 0)
	{
		_minimap_dragging = true;
		if (host()) host()->capture_pointer(true);
		const double frac = static_cast<double>(e.loc.y - _minimap_rect.top) / _minimap_rect.height();
		scroll_timeline_to(core::round(frac * _tl_content_height) - _timeline_rect.height() / 2);
		return;
	}

	if (const int row = hit_test_timeline_row(e.loc); row >= 0)
	{
		const auto& r = _tl_rows[static_cast<size_t>(row)];
		if (r.is_notice) return;
		if (r.is_working_tree)
		{
			if (on_open_changes_panel) on_open_changes_panel();
			return;
		}
		if (!r.is_header && r.day_index >= 0)
		{
			_tl_dragging = true;
			_tl_drag_anchor = row;
			_tl_drag_current = row;
			if (host()) host()->capture_pointer(true);
			invalidate();
		}
		return;
	}

	if (!_model || !_left_rect.contains(e.loc)) return;
	if (showing_treemap())
	{
		if (const int ti = hit_test_tile(e.loc); ti >= 0)
		{
			const auto& t = _tiles[static_cast<size_t>(ti)];
			if (t.file_id >= 0)
			{
				const auto& f = _model->files[static_cast<size_t>(t.file_id)];
				const bool open_diff = (_lens == explore::lens::changes || _color == explore::color_mode::git ||
				                        _color == explore::color_mode::findings) &&
				                       (f.git_code != 0 || f.in_review) && on_open_diff;
				const uint32_t jump_line = (_color == explore::color_mode::health) ? f.worst_fn_line : 0u;
				if (open_diff) on_open_diff(f.path);
				else if (on_open_file) on_open_file(f.path, jump_line);
			}
			else
			{
				if (on_navigate) on_navigate();
				zoom_to_node(t.node_index);
			}
		}
	}
	else if (showing_dsm())
	{
		if (_hover_dsm_row >= 0 && _hover_dsm_row < static_cast<int>(_model->dsm.nodes.size()) && on_open_file)
		{
			const auto fid = _model->dsm.nodes[static_cast<size_t>(_hover_dsm_row)].file_id;
			if (fid >= 0) on_open_file(_model->files[static_cast<size_t>(fid)].path, 0u);
		}
	}
	else if (showing_graph())
	{
		if (const int gi = hit_test_graph_node(e.loc); gi >= 0)
		{
			const auto& g = current_graph();
			const auto& n = g.nodes[_graph_nodes[static_cast<size_t>(gi)].node_index];
			if (n.file_id >= 0)
			{
				const auto& f = _model->files[static_cast<size_t>(n.file_id)];
				if (e.keys.shift && on_focus_dep_file) on_focus_dep_file(f.path);
				else if (_lens == explore::lens::changes && (f.git_code != 0 || f.in_review) && on_open_diff)
					on_open_diff(f.path);
				else if (on_open_file) on_open_file(f.path, 0u);
			}
			else if (n.repo_index >= 0)
			{
				for (uint32_t ti = 1; ti < static_cast<uint32_t>(_model->tree.size()); ++ti)
				{
					if (_model->tree[ti].file_id < 0 && _model->tree[ti].repo_index == n.repo_index)
					{
						if (on_navigate) on_navigate();
						set_lens(explore::lens::map);
						zoom_to_node(ti);
						break;
					}
				}
			}
		}
	}
	else if (_lens == explore::lens::hotspots)
	{
		if (const int hi = hit_test_hotspot(e.loc); hi >= 0)
		{
			const auto& f = _model->files[_model->hotspots[static_cast<size_t>(hi)].file_id];
			if (e.keys.shift && on_focus_dep_file) on_focus_dep_file(f.path);
			else if (on_open_file) on_open_file(f.path, f.worst_fn_line);
		}
	}
}

void explore_view::handle_pointer_move(const ui::pointer_move_event& e)
{
	if (_minimap_dragging && e.captured && _minimap_rect.height() > 0)
	{
		const double frac =
			std::clamp(static_cast<double>(e.loc.y - _minimap_rect.top) / _minimap_rect.height(), 0.0, 1.0);
		scroll_timeline_to(core::round(frac * _tl_content_height) - _timeline_rect.height() / 2);
		return;
	}
	if (_tl_dragging && e.captured)
	{
		if (const int row = hit_test_timeline_row(e.loc); row >= 0 && row != _tl_drag_current)
		{
			_tl_drag_current = row;
			invalidate();
		}
		return;
	}

	int next_pill = -1;
	for (int i = 0; i < static_cast<int>(_pills.size()); ++i)
	{
		if (_pills[static_cast<size_t>(i)].rect.contains(e.loc))
		{
			next_pill = i;
			break;
		}
	}

	int next_tile = -1, next_graph = -1, next_hot = -1, next_tl = -1;
	int next_dsm_r = -1, next_dsm_c = -1;
	if (_lens == explore::lens::trends)
	{
		if (const int wk = hit_test_week(e.loc); wk != _hover_week || next_pill != _hover_pill)
		{
			_hover_week = wk;
			_hover_pill = next_pill;
			invalidate();
			if (on_hover_changed) on_hover_changed();
		}
		return;
	}
	if (_left_rect.contains(e.loc))
	{
		if (showing_treemap()) next_tile = hit_test_tile(e.loc);
		else if (showing_dsm() && _dsm_cell_px > 0 && _model && !_model->dsm.nodes.empty())
		{
			const int n = static_cast<int>(_model->dsm.nodes.size());
			if (e.loc.y >= _dsm_grid_rect.top && e.loc.y < _dsm_grid_rect.bottom)
			{
				const int r = (e.loc.y - _dsm_grid_rect.top) / _dsm_cell_px;
				if (r >= 0 && r < n)
				{
					next_dsm_r = r;
					if (e.loc.x >= _dsm_grid_rect.left && e.loc.x < _dsm_grid_rect.right)
					{
						const int c = (e.loc.x - _dsm_grid_rect.left) / _dsm_cell_px;
						if (c >= 0 && c < n) next_dsm_c = c;
					}
				}
			}
		}
		else if (showing_graph()) next_graph = hit_test_graph_node(e.loc);
		else next_hot = hit_test_hotspot(e.loc);
	}
	else if (_timeline_rect.contains(e.loc))
	{
		next_tl = hit_test_timeline_row(e.loc);
	}

	if (next_pill != _hover_pill || next_tile != _hover_tile || next_graph != _hover_graph_node ||
	    next_hot != _hover_hotspot || next_tl != _hover_tl_row || next_dsm_r != _hover_dsm_row ||
	    next_dsm_c != _hover_dsm_col)
	{
		_hover_pill = next_pill;
		_hover_tile = next_tile;
		_hover_graph_node = next_graph;
		_hover_hotspot = next_hot;
		_hover_tl_row = next_tl;
		_hover_dsm_row = next_dsm_r;
		_hover_dsm_col = next_dsm_c;
		if (next_tl >= 0) update_brush_from_right();
		else if (next_tile >= 0 || next_graph >= 0 || next_hot >= 0 || next_dsm_r >= 0) update_brush_from_left();
		else
		{
			_brushing_from_left = false;
			_brushing_from_right = false;
			_brushed_files.clear();
			_brushed_days.clear();
		}
		invalidate();
		if (on_hover_changed) on_hover_changed();
	}
}

void explore_view::handle_pointer_up()
{
	if (std::exchange(_minimap_dragging, false))
	{
		if (host()) host()->capture_pointer(false);
		return;
	}
	if (std::exchange(_tl_dragging, false))
	{
		if (host()) host()->capture_pointer(false);
		if (_model && on_select_day_range && _tl_drag_anchor >= 0 && _tl_drag_current >= 0)
		{
			const int lo = std::min(_tl_drag_anchor, _tl_drag_current);
			const int hi = std::max(_tl_drag_anchor, _tl_drag_current);
			uint32_t min_day = std::numeric_limits<uint32_t>::max();
			uint32_t max_day = 0;
			for (int i = lo; i <= hi && i < static_cast<int>(_tl_rows.size()); ++i)
			{
				const auto& r = _tl_rows[static_cast<size_t>(i)];
				if (!r.is_header && !r.is_working_tree && r.day_index >= 0)
				{
					const auto d = _model->days[static_cast<size_t>(r.day_index)].day;
					min_day = std::min(min_day, d);
					max_day = std::max(max_day, d);
				}
			}
			if (max_day >= min_day) on_select_day_range(min_day, max_day);
		}
		_tl_drag_anchor = -1;
		_tl_drag_current = -1;
		invalidate();
	}
}

bool explore_view::on_event(const ui::control_event& event)
{
	return ui::dispatch_or(event, [this](const ui::control_event& e) { return ui::view_base::on_event(e); },
	                       [this](const ui::key_event& e) -> bool { return handle_key_event(e); },
	                       [this](const ui::pointer_down_event& e) { handle_pointer_down(e); },
	                       [this](const ui::pointer_move_event& e) { handle_pointer_move(e); },
	                       [this](const ui::pointer_up_event&) { handle_pointer_up(); },
	                       [this](const ui::pointer_leave_event&)
	{
		if (!_tl_dragging && !_minimap_dragging)
		{
			clear_hover();
			invalidate();
			if (on_hover_changed) on_hover_changed();
		}
	},
	                       [this](const ui::capture_lost_event&)
	{
		_tl_dragging = false;
		_minimap_dragging = false;
		invalidate();
	}, [this](const ui::wheel_event& e) -> bool
	{
		if (e.axis == platform::wheel_axis::vertical && timeline_visible() && _right_rect.contains(e.loc))
		{
			scroll_timeline_to(_tl_scroll_y - e.delta / 2);
			return true;
		}
		return false;
	});
}

void explore_view::dispatch_event(const ui::element_event& event)
{
	if (event.type == ui::element_event_type::free_graphics_resources)
	{
		_tl_minimap.free_graphics_resources();
		_tl_map_model = nullptr;
	}
	ui::view_base::dispatch_event(event);
}

platform::cursor explore_view::cursor_at(const core::pointi point) const
{
	for (const auto& p : _pills)
		if (p.rect.contains(point)) return platform::cursor::link;
	return platform::cursor::normal;
}
