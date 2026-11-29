// view_diff.cpp — The side-by-side view of a file's changes against HEAD

#include "pch.h"
#include "view_diff.h"
#include "commands.h"
#include "ui.h"

namespace
{
	// Dark+'s diff colours over the editor's background
	constexpr core::color32 removed_line = core::rgba(75, 33, 33);
	constexpr core::color32 removed_text = core::rgba(125, 45, 45);
	constexpr core::color32 added_line = core::rgba(44, 66, 38);
	constexpr core::color32 added_text = core::rgba(72, 112, 54);
	constexpr core::color32 gap_line = core::rgba(42, 42, 42);
	constexpr core::color32 gutter_text = core::rgba(110, 110, 110);
	constexpr core::color32 divider = core::rgba(60, 60, 60);
	constexpr int tab_size = 4;

	core::color transparent()
	{
		return {0.0f, 0.0f, 0.0f, 0.0f};
	}

	int digits(int n)
	{
		auto count = 1;
		while (n >= 10)
		{
			n /= 10;
			++count;
		}
		return count;
	}
}

void diff_model::build()
{
	rows = diff::side_by_side(left, right);
	changes = diff::change_starts(rows);
	added = removed = 0;
	for (const auto& r : rows)
	{
		if (r.kind == diff::row_kind::changed || r.kind == diff::row_kind::added) ++added;
		if (r.kind == diff::row_kind::changed || r.kind == diff::row_kind::removed) ++removed;
	}

	const auto cookies = [this](const std::vector<std::string>& lines, std::vector<uint32_t>& out)
	{
		out.assign(lines.size(), 0);
		if (!highlight) return;
		uint32_t cookie = 0;
		auto count = 0;
		for (size_t i = 0; i < lines.size(); ++i)
		{
			out[i] = cookie;
			cookie = highlight(cookie, lines[i], {}, count);
		}
	};
	cookies(left, left_cookies);
	cookies(right, right_cookies);
}

diff_view::diff_view(app_events& events) : view_base(events.styles()), _events(events)
{
}

void diff_view::set_model(diff_model_ptr model)
{
	// The same file's changes read again keep their place; another's start at its first change
	const auto same_file = _model && model && _model->path == model->path;
	_model = std::move(model);
	update_extent();
	if (same_file)
	{
		if (_current_change >= static_cast<int>(_model->changes.size())) _current_change = -1;
	}
	else
	{
		_current_change = -1;
		_scroll_offset = {};
		if (_model && !_model->changes.empty()) step_change(true);
	}
	invalidate();
}

int diff_view::rail_width() const
{
	// The map of changes is the view's scrollbar, along the window's edge, so as wide as a bar there must be to be
	// pressed beside the window's resize border
	return _vscroll.min_edge_width();
}

int diff_view::bar_height() const
{
	return _events.message_bar_text().empty() ? 0 : _line_height + _line_height / 2;
}

int diff_view::body_top() const
{
	return bar_height() + _header_height;
}

core::recti diff_view::body_rect() const
{
	return {0, body_top(), std::max(0, _view_extent.cx - rail_width()), _view_extent.cy};
}

void diff_view::measure(render::measure_context& mc)
{
	_font = render::make_font(_events.styles().text_font);
	const auto extent = mc.measure_text("X", _font, render::text_style::single_line,
	                                    std::numeric_limits<int>::max() / 4, 0);
	_char_width = std::max(1, extent.cx);
	_line_height = std::max(1, extent.cy + core::round(2 * mc.scale_factor));
	_header_height = _line_height + core::round(8 * mc.scale_factor);
}

void diff_view::update_extent()
{
	// Room below the last row for the message bar, which comes and goes over the header
	const auto rows = _model ? static_cast<int>(_model->rows.size()) : 0;
	_content_extent = {_view_extent.cx, _header_height + (rows + 3) * _line_height};
	clamp_scroll_offset();
}

core::sizei diff_view::measure_content(render::measure_context&, int) const
{
	return {};
}

void diff_view::on_placed(render::measure_context& mc)
{
	view_base::on_placed(mc);
	measure(mc);
	update_extent();
}

void diff_view::scale_changed()
{
	view_base::scale_changed();
	if (auto* const mc = metrics()) measure(*mc);
	update_extent();
}

bool diff_view::step_change(const bool forward)
{
	if (!_model || _model->changes.empty()) return false;
	const auto count = static_cast<int>(_model->changes.size());
	_current_change = _current_change < 0 ? (forward ? 0 : count - 1)
	                                      : (_current_change + (forward ? 1 : count - 1)) % count;
	// A change shows a few rows below the top, with what comes before it for context
	const auto row = _model->changes[static_cast<size_t>(_current_change)];
	scroll_to({0, std::max(0, (row - 3) * _line_height)});
	invalidate();
	return true;
}

int diff_view::row_at(const core::pointi point) const
{
	const auto top = body_top();
	if (!_model || point.y < top) return -1;
	const auto row = (point.y - top + _scroll_offset.y) / _line_height;
	return row >= 0 && row < static_cast<int>(_model->rows.size()) ? row : -1;
}

int diff_view::right_line(const int row) const
{
	if (!_model || row < 0) return -1;
	for (auto i = static_cast<size_t>(row); i < _model->rows.size(); ++i)
		if (_model->rows[i].right >= 0) return _model->rows[i].right;
	return static_cast<int>(_model->right.size()) - 1;
}

void diff_view::draw_text(render::draw_context& dc, const core::recti& clip, const int x, const int y,
                          const std::string_view text, const uint32_t cookie, const int emphasis_from,
                          const int emphasis_to, const core::color32 emphasis) const
{
	// The line's styled runs, drawn a run at a time on the fixed-pitch grid, tabs to their stops
	auto count = 0;
	const auto needed = ui::syntax::blocks_for_line(text.size());
	if (_blocks.size() < needed) _blocks.resize(needed);
	if (_model->highlight) _model->highlight(cookie, text, _blocks, count);
	else
	{
		_blocks[0] = {0, ui::text_style::normal_text};
		count = 1;
	}

	auto column = 0;
	const auto draw_piece = [&](const int from, const int to, const ui::text_style run_style)
	{
		if (to <= from) return;
		_piece.clear();
		const auto start = column;
		for (auto i = from; i < to; ++i)
		{
			const auto c = text[static_cast<size_t>(i)];
			if (c == '\t')
			{
				const auto spaces = tab_size - column % tab_size;
				_piece.append(static_cast<size_t>(spaces), ' ');
				column += spaces;
				continue;
			}
			_piece += c;
			if (!((static_cast<unsigned char>(c) & 0xC0) == 0x80)) ++column;
		}
		const core::recti bounds{x + start * _char_width, y, x + column * _char_width, y + _line_height};
		if (bounds.right < clip.left || bounds.left > clip.right) return;
		const auto marked = emphasis_from < to && emphasis_to > from && emphasis_from < emphasis_to;
		if (marked) dc.draw_rect(bounds.crop(clip), core::color(emphasis, dc.colors.alpha));
		dc.draw_text(_piece, bounds, _font, render::text_style::single_line,
		             core::color(_theme.style_color(run_style), dc.colors.alpha), transparent());
	};

	// The runs, split where the changed middle starts and ends so it can be marked
	const auto len = static_cast<int>(text.size());
	for (auto b = 0; b < count; ++b)
	{
		const auto from = std::clamp(_blocks[static_cast<size_t>(b)].pos, 0, len);
		const auto to = b + 1 < count ? std::clamp(_blocks[static_cast<size_t>(b) + 1].pos, from, len) : len;
		const auto run_style = _blocks[static_cast<size_t>(b)].style;
		auto at = from;
		for (const auto cut : {emphasis_from, emphasis_to})
		{
			if (cut > at && cut < to)
			{
				draw_piece(at, cut, run_style);
				at = cut;
			}
		}
		draw_piece(at, to, run_style);
	}
}

void diff_view::draw_side(render::draw_context& dc, const core::recti& half, const int line, const bool left,
                          const diff::row_kind change, const int y, const diff::shared_ends ends) const
{
	const auto& lines = left ? _model->left : _model->right;
	const auto& cookies = left ? _model->left_cookies : _model->right_cookies;
	const core::recti row{half.left, y, half.right, y + _line_height};

	if (line < 0)
	{
		// The other side has a line here that this one has not
		dc.draw_rect(row.crop(half), core::color(gap_line, dc.colors.alpha));
		return;
	}

	const auto changed = change != diff::row_kind::same;
	if (changed) dc.draw_rect(row.crop(half), core::color(left ? removed_line : added_line, dc.colors.alpha));

	const auto gutter = (digits(static_cast<int>(std::max(_model->left.size(), _model->right.size()))) + 2) *
	                    _char_width;
	const core::recti number{half.left, y, half.left + gutter - _char_width, y + _line_height};
	dc.draw_text(std::to_string(line + 1), number, _font, render::text_style::single_line_far,
	             core::color(gutter_text, dc.colors.alpha), transparent());

	const auto& text = lines[static_cast<size_t>(line)];
	const core::recti clip{half.left + gutter, half.top, half.right, half.bottom};
	const render::scoped_clip clipped(dc, clip);
	const auto from = change == diff::row_kind::changed ? ends.prefix : 0;
	const auto to = change == diff::row_kind::changed ? static_cast<int>(text.size()) - ends.suffix : 0;
	draw_text(dc, clip, clip.left, y, text, cookies[static_cast<size_t>(line)], from, to,
	          left ? removed_text : added_text);
}

void diff_view::draw_rail(render::draw_context& dc) const
{
	const core::recti rail{_view_extent.cx - rail_width(), body_top(), _view_extent.cx, _view_extent.cy};
	dc.draw_rect(rail, core::color(_theme.tool_background, dc.colors.alpha));
	if (!_model || _model->rows.empty() || rail.height() <= 0) return;

	const auto rows = static_cast<int64_t>(_model->rows.size());
	const auto at = [&](const int64_t row)
	{
		return rail.top + static_cast<int>(row * rail.height() / rows);
	};

	// A mark for each change, in the colour of what it does: red where lines only go, green where they only come
	for (const auto start : _model->changes)
	{
		auto end = static_cast<size_t>(start);
		auto removes = false;
		auto adds = false;
		while (end < _model->rows.size() && _model->rows[end].kind != diff::row_kind::same)
		{
			removes |= _model->rows[end].left >= 0;
			adds |= _model->rows[end].right >= 0;
			++end;
		}
		const auto color = removes && adds ? git_colors::modified : removes ? git_colors::removed : git_colors::added;
		const auto top = at(start);
		const auto bottom = std::max(top + std::max(2, core::round(2 * scale())), at(static_cast<int64_t>(end)));
		dc.draw_rect({rail.left + 2, top, rail.right - 2, std::min(bottom, rail.bottom)},
		             core::color(color, dc.colors.alpha));
	}

	// What shows of the rows now
	const auto first = _scroll_offset.y / std::max(1, _line_height);
	const auto shown = std::max(1, body_rect().height() / std::max(1, _line_height));
	const core::recti view{rail.left, at(first), rail.right, std::max(at(first) + 4, at(first + shown))};
	dc.draw_rect(view, core::color(core::rgba(255, 255, 255), dc.colors.alpha * 0.12f));
}

void diff_view::paint(render::draw_context& dc, const bool) const
{
	const auto client = client_rect();
	dc.draw_rect(client, core::color(_theme.style_color(ui::text_style::normal_bkgnd), dc.colors.alpha));

	const auto body = body_rect();
	const auto middle = body.left + body.width() / 2;
	const core::recti left_half{body.left, body.top, middle, body.bottom};
	const core::recti right_half{middle + 1, body.top, body.right, body.bottom};

	// What the application has to say, in the bar the editor shows it in
	const auto bar = bar_height();
	if (bar > 0)
	{
		const auto text = _events.message_bar_text();
		const auto bg = _has_focus ? _theme.focus_handle : _theme.handle;
		const core::recti strip{0, 0, client.right, bar};
		dc.draw_rect(strip, core::color(bg, dc.colors.alpha));
		dc.draw_text(text, strip, _font, render::text_style::single_line_center,
		             core::color(_theme.text, dc.colors.alpha), core::color(bg, dc.colors.alpha));
	}

	// The header: what each side is, and what changed
	const core::recti header{0, bar, client.right, bar + _header_height};
	dc.draw_rect(header, core::color(_theme.tool_background, dc.colors.alpha));
	if (_model)
	{
		const auto pad = _char_width;
		const auto name = std::string(_model->path.name().sv());
		const auto changed = _model->added + _model->removed > 0;
		const auto counts = changed        ? std::format("+{}  \xE2\x88\x92{}", _model->added, _model->removed)
		                    : against_disk ? std::string("same as on disk")
		                                   : std::string("no changes against HEAD");
		const auto counts_width = static_cast<int>(core::utf8_codepoint_count(counts)) * _char_width;
		const auto left_title = std::format("{}  ({})", name,
		                                    against_disk ? (_model->head_missing ? "not on disk" : "on disk")
		                                                 : (_model->head_missing ? "not in HEAD" : "HEAD"));
		const auto right_title = std::format("{}  ({})", name,
		                                     _model->unsaved ? "unsaved"
		                                     : against_disk  ? "in the editor"
		                                                     : "working copy");
		const auto title_color = core::color(_theme.text, dc.colors.alpha);
		// Each title is cut short where its half ends, the working copy's before the counts
		const auto draw_title = [&](const std::string& title, const int left, const int right)
		{
			const core::recti bounds{left, header.top, std::max(left, right), header.bottom};
			const render::scoped_clip clipped(dc, bounds);
			dc.draw_text(title, bounds, _font, render::text_style::single_line, title_color, transparent());
		};
		draw_title(left_title, left_half.left + pad, left_half.right - pad);
		draw_title(right_title, right_half.left + pad, right_half.right - counts_width - 2 * pad);
		dc.draw_text(counts, {right_half.right - counts_width - pad, header.top, right_half.right - pad, header.bottom},
		             _font, render::text_style::single_line_far,
		             core::color(changed ? git_colors::modified : _theme.dim_text, dc.colors.alpha), transparent());
	}

	if (!_model || _model->rows.empty())
	{
		const auto* empty = !_model        ? (against_disk ? "Reading the file..." : "Reading HEAD...")
		                    : against_disk ? "The file is empty here and on disk."
		                                   : "The file is empty here and in HEAD.";
		ui::draw_empty_message(dc, body, empty);
		draw_rail(dc);
		return;
	}

	{
		const render::scoped_clip clipped(dc, body);
		const auto first = std::max(0, _scroll_offset.y / _line_height);
		const auto last = std::min(static_cast<int>(_model->rows.size()),
		                           (_scroll_offset.y + body.height()) / _line_height + 1);
		for (auto i = first; i < last; ++i)
		{
			const auto& row = _model->rows[static_cast<size_t>(i)];
			const auto y = body.top + i * _line_height - _scroll_offset.y;
			const auto ends = row.kind == diff::row_kind::changed
			                      ? diff::common_ends(_model->left[static_cast<size_t>(row.left)],
			                                          _model->right[static_cast<size_t>(row.right)])
			                      : diff::shared_ends{};
			draw_side(dc, left_half, row.left, true, row.kind, y, ends);
			draw_side(dc, right_half, row.right, false, row.kind, y, ends);
		}
	}

	dc.draw_rect({middle, body.top, middle + 1, body.bottom}, core::color(divider, dc.colors.alpha));
	draw_rail(dc);
}

void diff_view::on_focus(const bool focused, bool)
{
	_has_focus = focused;
	if (focused) _events.set_focus(view_focus::diff);
	invalidate();
}

bool diff_view::on_key(const char32_t key, const platform::key_state keys)
{
	const auto page = std::max(1, body_rect().height() / std::max(1, _line_height) - 1) * _line_height;
	if (key == platform::keys::ESCAPE)
	{
		if (on_close) on_close();
		return true;
	}
	if (key == platform::keys::RETURN)
	{
		if (on_open_line) on_open_line(right_line((_scroll_offset.y + 3 * _line_height) / _line_height));
		return true;
	}
	if (keys.control && (key == platform::keys::OEM_PLUS || key == platform::keys::OEM_MINUS))
	{
		_events.on_zoom(key == platform::keys::OEM_PLUS ? 2 : -2, zoom_target::text);
		return true;
	}
	// clang-format off
	if (key == platform::keys::DOWN) { scroll_to({0, _scroll_offset.y + _line_height}); return true; }
	if (key == platform::keys::UP) { scroll_to({0, _scroll_offset.y - _line_height}); return true; }
	if (key == platform::keys::NEXT) { scroll_to({0, _scroll_offset.y + page}); return true; }
	if (key == platform::keys::PRIOR) { scroll_to({0, _scroll_offset.y - page}); return true; }
	if (key == platform::keys::HOME && keys.control) { scroll_to({0, 0}); return true; }
	if (key == platform::keys::END && keys.control) { scroll_to({0, max_scroll_y()}); return true; }
	// clang-format on
	return false;
}

bool diff_view::on_wheel(const platform::wheel_event& e)
{
	if (e.keys.control)
	{
		_events.on_zoom(e.delta > 0 ? 2 : -2, zoom_target::text);
		return true;
	}
	return view_base::on_wheel(e);
}

void diff_view::scroll_rail_to(const int y)
{
	if (!_model || _model->rows.empty()) return;
	const auto rail_top = body_top();
	const auto rail_height = std::max(1, _view_extent.cy - rail_top);
	const auto row = static_cast<int>(static_cast<int64_t>(std::clamp(y - rail_top, 0, rail_height)) *
	                                  static_cast<int64_t>(_model->rows.size()) / rail_height);
	// The row pressed on, in the middle of the view
	scroll_to({0, row * _line_height - body_rect().height() / 2});
}

bool diff_view::on_rail(const core::pointi point) const
{
	return point.x >= _view_extent.cx - rail_width() && point.y >= body_top();
}

void diff_view::on_pointer_down(const platform::pointer_event& e)
{
	take_focus(false);
	if (on_rail(e.loc))
	{
		_rail_tracking = true;
		if (auto* const h = host()) h->capture_pointer(true);
		scroll_rail_to(e.loc.y);
	}
}

void diff_view::on_pointer_move(const platform::pointer_event& e)
{
	if (_rail_tracking && e.captured) scroll_rail_to(e.loc.y);
}

void diff_view::on_pointer_up(const platform::pointer_event&)
{
	if (!_rail_tracking) return;
	_rail_tracking = false;
	if (auto* const h = host()) h->capture_pointer(false);
}

void diff_view::on_double_click(const platform::pointer_event& e)
{
	if (const auto row = row_at(e.loc); row >= 0 && on_open_line) on_open_line(right_line(row));
}

std::vector<ui::command_ptr> diff_view::context_commands(const core::pointi point)
{
	const auto row = row_at(point);
	std::vector<ui::command_ptr> items;
	items.push_back(make_ui_command("&Open in the Editor", [this, row]
	{
		if (on_open_line) on_open_line(right_line(row < 0 ? 0 : row));
	}, _model && !_model->right.empty()));
	items.push_back(make_ui_separator());
	items.push_back(_events.command_menu_item(command_id::git_next_change));
	items.push_back(_events.command_menu_item(command_id::git_previous_change));
	items.push_back(make_ui_separator());
	if (against_disk)
	{
		items.push_back(_events.command_menu_item(command_id::file_reload));
		items.push_back(
			_events.command_menu_item(command_id::file_compare_disk, nullptr, nullptr, nullptr, "&Close Comparison"));
	}
	else
		items.push_back(
			_events.command_menu_item(command_id::git_show_changes, nullptr, nullptr, nullptr, "&Close Changes"));
	return items;
}

platform::cursor diff_view::cursor_at(const core::pointi point) const
{
	return on_rail(point) ? platform::cursor::up_down : platform::cursor::normal;
}
