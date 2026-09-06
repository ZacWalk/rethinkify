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

diff_view::diff_view(view_events& events) : view_base(events.styles()), _events(events)
{
}

void diff_view::set_model(diff_model_ptr model)
{
	// The same file's changes read again keep their place; another's start at its first change
	const auto same_file = _model && model && _model->path == model->path;
	_model = std::move(model);
	place_message(same_file ? _message_finding : -1);
	update_extent();
	if (_model && _pending_line >= 0 && _model->path == _pending_path)
	{
		reveal_line(_pending_path, std::exchange(_pending_line, -1));
		return;
	}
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

bool diff_view::one_sided() const
{
	return _model && (_model->left.empty() != _model->right.empty());
}

int diff_view::body_top() const
{
	return _header_height + findings_height();
}

int diff_view::findings_height() const
{
	return _findings.empty() ? 0 : _line_height + _line_height / 2;
}

void diff_view::set_findings(std::vector<finding_chip> findings)
{
	_findings = std::move(findings);
	_current_finding = -1;
	_hover_finding = -1;
	_finding_rects.clear();
	place_message(-1);
	update_extent();
	invalidate();
}

int diff_view::model_row(const int shown) const
{
	if (_message_row < 0 || shown < _message_row) return shown;
	return shown == _message_row ? -1 : shown - 1;
}

int diff_view::shown_rows() const
{
	return (_model ? static_cast<int>(_model->rows.size()) : 0) + (_message_row >= 0 ? 1 : 0);
}

void diff_view::place_message(const int finding)
{
	_message_row = -1;
	_message_finding = -1;
	if (!_model || finding < 0 || finding >= static_cast<int>(_findings.size()) ||
	    _findings[static_cast<size_t>(finding)].message.empty())
		return;
	// Over the row of the working copy's line; a finding on the whole file over the first row
	const auto line = _findings[static_cast<size_t>(finding)].line;
	for (size_t r = 0; r < _model->rows.size(); ++r)
	{
		if (line >= 0 && _model->rows[r].right != line) continue;
		_message_row = static_cast<int>(r);
		_message_finding = finding;
		break;
	}
}

void diff_view::show_finding(const int index)
{
	if (!_model || index < 0 || index >= static_cast<int>(_findings.size())) return;
	_current_finding = index;
	place_message(index);
	update_extent();
	const auto line = _findings[static_cast<size_t>(index)].line;
	if (_message_row >= 0) scroll_to({0, std::max(0, (_message_row - 3) * _line_height)});
	else if (line >= 0)
	{
		for (size_t r = 0; r < _model->rows.size(); ++r)
		{
			if (_model->rows[r].right != line) continue;
			scroll_to({0, std::max(0, (display_row(static_cast<int>(r)) - 3) * _line_height)});
			break;
		}
	}
	invalidate();
}

bool diff_view::step_finding(const bool forward)
{
	if (_findings.empty()) return false;
	const auto count = static_cast<int>(_findings.size());
	show_finding(_current_finding < 0 ? (forward ? 0 : count - 1)
	                                  : (_current_finding + (forward ? 1 : count - 1)) % count);
	return true;
}

int diff_view::finding_at(const core::pointi point) const
{
	for (int i = 0; i < static_cast<int>(_finding_rects.size()); ++i)
		if (_finding_rects[static_cast<size_t>(i)].contains(point)) return i;
	return -1;
}

void diff_view::reveal_line(const core::file_path& path, const int line)
{
	if (!_model || _model->rows.empty() || !(_model->path == path))
	{
		_pending_path = path;
		_pending_line = line;
		return;
	}
	_pending_line = -1;
	auto finding = -1;
	for (int i = 0; i < static_cast<int>(_findings.size()); ++i)
		if (_findings[static_cast<size_t>(i)].line == line && finding < 0) finding = i;
	if (finding >= 0)
	{
		show_finding(finding);
		return;
	}
	place_message(-1);
	update_extent();
	for (size_t r = 0; r < _model->rows.size(); ++r)
	{
		if (_model->rows[r].right < line) continue;
		scroll_to({0, std::max(0, (static_cast<int>(r) - 3) * _line_height)});
		break;
	}
	invalidate();
}

int diff_view::line_in_view() const
{
	const auto shown = std::max(0, (_scroll_offset.y + 3 * _line_height) / _line_height);
	const auto row = model_row(shown);
	return right_line(row >= 0 ? row : _message_row);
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
	// Room below the last row, so the last change can come up from the bottom edge
	_content_extent = {_view_extent.cx, _header_height + (shown_rows() + 3) * _line_height};
	clamp_scroll_offset();
}

core::sizei diff_view::measure_content(render::measure_context&, int) const
{
	return {};
}

bool diff_view::step_change(const bool forward)
{
	if (!_model || _model->changes.empty()) return false;
	const auto count = static_cast<int>(_model->changes.size());
	_current_change = _current_change < 0 ? (forward ? 0 : count - 1)
	                                      : (_current_change + (forward ? 1 : count - 1)) % count;
	// A change shows a few rows below the top, with what comes before it for context
	const auto row = _model->changes[static_cast<size_t>(_current_change)];
	scroll_to({0, std::max(0, (display_row(row) - 3) * _line_height)});
	invalidate();
	return true;
}

int diff_view::row_at(const core::pointi point) const
{
	const auto top = body_top();
	if (!_model || point.y < top) return -1;
	const auto row = model_row((point.y - top + _scroll_offset.y) / _line_height);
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
	if (changed && !one_sided())
		dc.draw_rect(row.crop(half), core::color(left ? removed_line : added_line, dc.colors.alpha));

	const auto gutter = (digits(static_cast<int>(std::max(_model->left.size(), _model->right.size()))) + 2) *
	                    _char_width;
	const core::recti number{half.left, y, half.left + gutter - _char_width, y + _line_height};
	dc.draw_text(std::to_string(line + 1), number, _font, render::text_style::single_line_far,
	             core::color(palette::current().text_faint, dc.colors.alpha), transparent());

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
	// A new file is all on the right, a deleted one all on the left
	const auto single = one_sided();
	const auto middle = !single ? body.left + body.width() / 2 : _model->left.empty() ? body.left - 1 : body.right;
	const core::recti left_half{body.left, body.top, std::max(body.left, middle), body.bottom};
	const core::recti right_half{std::min(body.right, middle + 1), body.top, body.right, body.bottom};

	// The header: what each side is, and what changed
	const core::recti header{0, 0, client.right, _header_height};
	dc.draw_rect(header, core::color(_theme.header_background, dc.colors.alpha));
	dc.draw_rect({header.left, header.bottom - 1, header.right, header.bottom},
	             core::color(_theme.line, dc.colors.alpha));
	if (_model)
	{
		const auto pad = _char_width;
		const auto name = std::string(_model->path.name().sv());
		const auto changed = _model->added + _model->removed > 0;
		const auto counts = changed        ? std::format("+{}  \xE2\x88\x92{}", _model->added, _model->removed)
		                    : against_disk ? std::string("same as on disk")
		                                   : std::format("no changes against {}", _model->baseline);
		const auto counts_width = static_cast<int>(core::utf8_codepoint_count(counts)) * _char_width;
		const auto left_title = std::format("{}  ({})", name,
		                                    against_disk ? std::string(_model->head_missing ? "not on disk" : "on disk")
		                                    : _model->head_missing ? std::format("not in {}", _model->baseline)
		                                                           : _model->baseline);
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
		if (single)
		{
			// One side, one title: what the file is against the baseline
			const auto title = _model->left.empty()
			                       ? std::format("{}  (new: not in {})", name,
			                                     against_disk ? std::string("the file on disk") : _model->baseline)
			                       : std::format("{}  (gone from the {})", name,
			                                     against_disk ? "disk" : "working copy");
			draw_title(title, body.left + pad, body.right - counts_width - 2 * pad);
		}
		else
		{
			draw_title(left_title, left_half.left + pad, left_half.right - pad);
			draw_title(right_title, right_half.left + pad, right_half.right - counts_width - 2 * pad);
		}
		dc.draw_text(counts, {right_half.right - counts_width - pad, header.top, right_half.right - pad, header.bottom},
		             _font, render::text_style::single_line_far,
		             core::color(changed ? git_colors::modified : _theme.dim_text, dc.colors.alpha), transparent());
	}

	// The review's findings, each a chip that takes the view to its line
	_finding_rects.clear();
	if (const auto strip_h = findings_height(); strip_h > 0)
	{
		const core::recti strip{0, header.bottom, client.right, header.bottom + strip_h};
		dc.draw_rect(strip, core::color(_theme.tool_background, dc.colors.alpha));
		const auto ui_font = render::make_font(_theme.list_font);
		const int pad = std::max(4, _char_width / 2);
		int x = pad;
		for (int i = 0; i < static_cast<int>(_findings.size()); ++i)
		{
			const auto& f = _findings[static_cast<size_t>(i)];
			const int tw = dc.measure_text(f.text, ui_font, render::text_style::single_line, 2000, 0).cx;
			const core::recti chip{x, strip.top + 3, x + tw + 2 * pad + 6, strip.bottom - 3};
			if (chip.right > client.right - rail_width())
			{
				dc.draw_text(std::format("+{} more  ] next", _findings.size() - static_cast<size_t>(i)),
				             {x, strip.top, client.right - rail_width(), strip.bottom}, ui_font,
				             render::text_style::single_line, core::color(_theme.dim_text, dc.colors.alpha), {});
				break;
			}
			const auto accent = palette::finding(f.severity);
			const bool hot = i == _hover_finding || i == _current_finding;
			dc.draw_rounded_rect(chip,
			                     core::color(core::lerp(_theme.tool_background, accent, hot ? 90 : 46),
			                                 dc.colors.alpha),
			                     4);
			dc.draw_rect({chip.left, chip.top + 2, chip.left + 3, chip.bottom - 2},
			             core::color(accent, dc.colors.alpha));
			dc.draw_text(f.text, {chip.left + pad + 3, chip.top, chip.right, chip.bottom}, ui_font,
			             render::text_style::single_line, core::color(_theme.text, dc.colors.alpha), {});
			_finding_rects.push_back(chip);
			x = chip.right + pad;
		}
	}

	if (!_model || _model->rows.empty())
	{
		const auto* empty = !_model        ? (against_disk ? "Reading the file..." : "Reading the baseline...")
		                    : against_disk ? "The file is empty here and on disk."
		                                   : "The file is empty here and in the baseline.";
		ui::draw_empty_message(dc, body, empty);
		draw_rail(dc);
		return;
	}

	{
		const render::scoped_clip clipped(dc, body);
		const auto first = std::max(0, _scroll_offset.y / _line_height);
		const auto last = std::min(shown_rows(), (_scroll_offset.y + body.height()) / _line_height + 1);
		for (auto shown = first; shown < last; ++shown)
		{
			const auto y = body.top + shown * _line_height - _scroll_offset.y;
			const auto i = model_row(shown);
			if (i < 0)
			{
				draw_message(dc, body, y);
				continue;
			}
			const auto& row = _model->rows[static_cast<size_t>(i)];
			const auto ends = row.kind == diff::row_kind::changed
			                      ? diff::common_ends(_model->left[static_cast<size_t>(row.left)],
			                                          _model->right[static_cast<size_t>(row.right)])
			                      : diff::shared_ends{};
			if (left_half.width() > 0) draw_side(dc, left_half, row.left, true, row.kind, y, ends);
			if (right_half.width() > 0) draw_side(dc, right_half, row.right, false, row.kind, y, ends);
		}
	}

	if (!single) dc.draw_rect({middle, body.top, middle + 1, body.bottom}, core::color(_theme.line, dc.colors.alpha));
	draw_rail(dc);
}

void diff_view::draw_message(render::draw_context& dc, const core::recti& body, const int y) const
{
	if (_message_finding < 0) return;
	const auto& f = _findings[static_cast<size_t>(_message_finding)];
	const auto& colors = palette::current();
	const core::recti band{body.left, y, body.right, y + _line_height};
	dc.draw_rect(band, core::color(palette::finding_background(colors, f.severity), dc.colors.alpha));
	dc.draw_rect({band.left, band.top, band.left + std::max(2, _char_width / 3), band.bottom},
	             core::color(palette::finding(f.severity), dc.colors.alpha));
	// From where the text of the lines starts, under the code it is about, in the lists' face as the editor's are
	const auto gutter = (digits(static_cast<int>(std::max(_model->left.size(), _model->right.size()))) + 2) *
	                    _char_width;
	const auto left = (one_sided() ? band.left : band.left + band.width() / 2 + 1) + gutter;
	const auto font = render::make_font(_theme.list_font);
	const auto shown = ui::table_layout::fit_text(dc, f.message, std::max(0, band.right - left - _char_width), font);
	dc.draw_text(shown, {left, y, band.right, band.bottom}, font, render::text_style::single_line,
	             core::color(palette::finding_text(colors, f.severity), dc.colors.alpha), transparent());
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

bool diff_view::on_event(const ui::control_event& event)
{
	return ui::dispatch_or(event, [this](const ui::control_event& e) { return view_base::on_event(e); },
	                       [this](const ui::placed_event& e)
	{
		view_base::on_event(e);
		measure(e.mc());
		update_extent();
	},
	                       [this](const ui::scale_changed_event& e)
	{
		view_base::on_event(e);
		if (auto* const mc = metrics()) measure(*mc);
		update_extent();
	},
	                       [this](const ui::focus_event& e)
	{
		_has_focus = e.focused;
		if (e.focused) _events.set_focus(view_focus::diff);
		invalidate();
	},
	                       [this](const ui::key_event& e) -> bool
	{
		const auto page = std::max(1, body_rect().height() / std::max(1, _line_height) - 1) * _line_height;
		if (e.key == platform::key::escape)
		{
			if (on_close) on_close();
			return true;
		}
		if (e.key == platform::key::enter)
		{
			if (on_open_line) on_open_line(right_line((_scroll_offset.y + 3 * _line_height) / _line_height));
			return true;
		}
		// One key per decision while reviewing: the next or previous finding, reviewed and on, a note
		if (!e.keys.has_command_modifier())
		{
			if (e.key == platform::key::right_bracket) return step_finding(true) || true;
			if (e.key == platform::key::left_bracket) return step_finding(false) || true;
			if (e.key == platform::key::space && on_mark_reviewed)
			{
				on_mark_reviewed();
				return true;
			}
			if (e.key == platform::key::f && on_add_note)
			{
				on_add_note();
				return true;
			}
		}
		if (e.keys.primary() && (e.key == platform::key::equal || e.key == platform::key::minus))
		{
			_events.on_zoom(e.key == platform::key::equal ? 2 : -2, zoom_target::text);
			return true;
		}
		// clang-format off
		if (e.key == platform::key::down) { scroll_to({0, _scroll_offset.y + _line_height}); return true; }
		if (e.key == platform::key::up) { scroll_to({0, _scroll_offset.y - _line_height}); return true; }
		if (e.key == platform::key::page_down) { scroll_to({0, _scroll_offset.y + page}); return true; }
		if (e.key == platform::key::page_up) { scroll_to({0, _scroll_offset.y - page}); return true; }
		if (e.key == platform::key::home && e.keys.primary()) { scroll_to({0, 0}); return true; }
		if (e.key == platform::key::end && e.keys.primary()) { scroll_to({0, max_scroll_y()}); return true; }
		// clang-format on
		return false;
	},
	                       [this](const ui::wheel_event& e) -> bool
	{
		if (e.keys.primary())
		{
			_events.on_zoom(e.delta > 0 ? 2 : -2, zoom_target::text);
			return true;
		}
		return view_base::on_event(e);
	},
	                       [this](const ui::pointer_down_event& e)
	{
		take_focus(false);
		if (const auto chip = finding_at(e.loc); chip >= 0)
		{
			show_finding(chip);
			return;
		}
		if (on_rail(e.loc))
		{
			_rail_tracking = true;
			if (auto* const h = host()) h->capture_pointer(true);
			scroll_rail_to(e.loc.y);
		}
	},
	                       [this](const ui::pointer_move_event& e)
	{
		if (_rail_tracking && e.captured) scroll_rail_to(e.loc.y);
		if (const auto chip = finding_at(e.loc); chip != _hover_finding)
		{
			_hover_finding = chip;
			invalidate();
		}
	},
	                       [this](const ui::pointer_up_event&)
	{
		if (!_rail_tracking) return;
		_rail_tracking = false;
		if (auto* const h = host()) h->capture_pointer(false);
	}, [this](const ui::double_click_event& e)
	{
		if (const auto row = row_at(e.loc); row >= 0 && on_open_line) on_open_line(right_line(row));
	});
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
	if (finding_at(point) >= 0) return platform::cursor::link;
	return on_rail(point) ? platform::cursor::up_down : platform::cursor::normal;
}
