// view_doc_edit.h — The code view: the document's text with the review's marks in its gutter - lines changed since the
// checkpoint or by a reload from disk, and a dot where the review found something - and the scope the top line is in
// stuck to its top. It works in one of two modes. Editing changes the text. Navigating does not: the names that lead
// somewhere are links, which a click follows to the most relevant place and a right-click offers the ways to.
#pragma once

#include "view_doc.h"
#include "libdesktop/ui/views/edit_doc_view.h"

struct code_view_hooks
{
	std::function<bool(int line_0based)> is_changed_line;
	// The review's worst finding on a line: 0 for none, else 1 + its review::level
	std::function<int(int line_0based)> finding_on_line;
	std::function<void(int line_0based)> on_finding_click;
	// Returns {sticky breadcrumb text, 0-based declaration line} for the top visible line; cached per line.
	std::function<std::pair<std::string, int>(int top_line_0based)> sticky_scope_at;
	std::function<void(int line_0based)> on_jump_to_line;
	// While navigating: the text a place in it links from - a name with a declaration, an include that resolves - or
	// none; following the link at a place; and an edit refused
	std::function<std::optional<ui::text_selection>(ui::text_location at)> link_at;
	std::function<void(ui::text_location at)> on_follow_link;
	// The link the pointer rests on, as it changes; none once it leaves one
	std::function<void(const std::optional<ui::text_selection>& link)> on_link_hover;
	std::function<void()> on_edit_refused;
};

class code_edit_view final : public ui::edit_doc_view
{
	code_view_hooks _hooks;
	mutable int _cached_top_line = -1;
	mutable uint64_t _cached_scope_gen = 0;
	uint64_t _scope_gen = 1;
	mutable std::string _cached_scope_text;
	mutable int _cached_scope_line = -1;
	mutable core::recti _sticky_rect;

	bool _navigating = false;
	// The link the pointer rests on while navigating; and a press on one, followed if the button comes up where it
	// went down rather than at the end of a selection dragged
	std::optional<ui::text_selection> _hover_link;
	bool _press_on_link = false;
	core::pointi _press_point{};
	// A line's text and its highlighter's runs, for what is drawn or asked of one line at a time
	mutable std::string _line_text;
	mutable std::vector<ui::text_block> _line_blocks;

	[[nodiscard]] int gutter_strip_width() const { return std::max(14, _font_extent.cx + 4); }

	// The highlighter's runs for a line, as it is drawn; how many there are
	int highlight_runs(const int line) const
	{
		(*_doc)[line].render(_line_text);
		const auto needed = ui::syntax::blocks_for_line(_line_text.size());
		if (_line_blocks.size() < needed) _line_blocks.resize(needed);
		int count = 0;
		(void)highlight_line(highlight_cookie(line - 1), _line_text, _line_blocks, count);
		return count;
	}

	// The link under the pointer, its text drawn again over a tint of the colour a click follows and underlined in
	// it: the tint lies under the text, in the text's own colours, rather than over it
	void draw_hovered_link(render::draw_context& draw, const core::recti& client) const
	{
		const auto& link = *_hover_link;
		if (link.start.y != link.end.y || link.start.y < 0 || link.start.y >= static_cast<int>(_doc->size())) return;
		const auto from = text_to_client(link.start);
		const auto to = text_to_client(link.end);
		if (from.y != to.y) return;
		const core::recti row{std::max(from.x, text_left()), std::max(from.y, text_top()), std::min(to.x, client.right),
		                      std::min(from.y + _font_extent.cy, client.bottom)};
		if (row.left >= row.right || row.top >= row.bottom) return;

		const auto accent = _theme.focus_handle;
		const auto tint = core::lerp(_theme.style_color(ui::text_style::normal_bkgnd), accent, 72);
		const auto line = link.start.y;
		const auto count = highlight_runs(line);
		const auto end = std::min(link.end.x, static_cast<int>(_line_text.size()));
		core::pointi origin{from.x, from.y};
		for (auto at = link.start.x; at < end;)
		{
			auto run_style = ui::text_style::normal_text;
			auto next = end;
			for (int i = 0; i < count; ++i)
			{
				if (_line_blocks[i].pos <= at) run_style = _line_blocks[i].style;
				else
				{
					next = std::min(next, _line_blocks[i].pos);
					break;
				}
			}
			draw_line(draw, origin, row, run_style, _line_text, at, next - at, {at, line}, body_font(),
			          _theme.style_color(run_style), tint);
			at = next;
		}

		const auto thick = std::max(1, core::round(draw.scale_factor));
		const auto y = from.y + _font_extent.cy - thick;
		if (y >= row.top && y < client.bottom) draw.draw_rect({row.left, y, row.right, y + thick}, core::color(accent));
		// Drawn again over the link, which was drawn over it
		draw_caret(draw);
	}

	void refresh_sticky_scope(const int top_line) const
	{
		if (_cached_top_line == top_line && _cached_scope_gen == _scope_gen) return;
		_cached_top_line = top_line;
		_cached_scope_gen = _scope_gen;
		_cached_scope_text.clear();
		_cached_scope_line = -1;
		if (top_line > 0 && _hooks.sticky_scope_at)
		{
			auto [text, decl_line] = _hooks.sticky_scope_at(top_line);
			if (!text.empty() && decl_line >= 0 && decl_line < top_line)
			{
				_cached_scope_text = std::move(text);
				_cached_scope_line = decl_line;
			}
		}
	}

	void refuse_edit() const
	{
		if (_hooks.on_edit_refused) _hooks.on_edit_refused();
	}

	// The link a point is on, where it is over the link's own characters and not past the end of the line
	[[nodiscard]] std::optional<ui::text_selection> link_under(const core::pointi point) const
	{
		if (!_navigating || !_doc || _doc->empty() || !_hooks.link_at || point.x < text_left() ||
		    point.y < text_top() || (!_sticky_rect.is_empty() && _sticky_rect.contains(point)))
			return {};
		const auto client = client_rect();
		if (point.x >= client.right || point.y >= client.bottom || annotation_at(point) >= 0) return {};
		auto link = _hooks.link_at(client_to_text(point));
		if (!link || link->start.y != link->end.y || link->end.x <= link->start.x) return {};
		const auto from = text_to_client(link->start);
		const auto to = text_to_client(link->end);
		if (from.y != to.y || point.x < from.x || point.x >= to.x || point.y < from.y ||
		    point.y >= from.y + _font_extent.cy)
			return {};
		return link;
	}

	void hover_link(const std::optional<ui::text_selection>& link)
	{
		const auto same = link.has_value() == _hover_link.has_value() &&
		                  (!link || (link->start == _hover_link->start && link->end == _hover_link->end));
		if (same) return;
		_hover_link = link;
		invalidate();
		if (_hooks.on_link_hover) _hooks.on_link_hover(_hover_link);
	}

	// Keys that would change the text
	[[nodiscard]] static bool is_edit_key(const ui::key_event& e)
	{
		using platform::key;
		if (e.key == key::backspace || e.key == key::del || (e.key == key::tab && !e.keys.has_command_modifier()))
			return true;
		return e.keys.primary() && !e.keys.alt && (e.key == key::z || e.key == key::y);
	}

protected:
	[[nodiscard]] bool allows_text_drag() const override
	{
		return !_navigating && ui::edit_doc_view::allows_text_drag();
	}
	[[nodiscard]] bool can_cut_text() const override { return !_navigating && ui::edit_doc_view::can_cut_text(); }
	[[nodiscard]] bool can_paste_text() const override { return !_navigating && ui::edit_doc_view::can_paste_text(); }
	[[nodiscard]] bool can_delete_text() const override { return !_navigating && ui::edit_doc_view::can_delete_text(); }

	bool cut_text_to_clipboard() override
	{
		if (!_navigating) return ui::edit_doc_view::cut_text_to_clipboard();
		refuse_edit();
		return false;
	}

	bool paste_text_from_clipboard() override
	{
		if (!_navigating) return ui::edit_doc_view::paste_text_from_clipboard();
		refuse_edit();
		return false;
	}

	bool delete_selected_text() override
	{
		if (!_navigating) return ui::edit_doc_view::delete_selected_text();
		refuse_edit();
		return false;
	}

	[[nodiscard]] int margin_width() const override
	{
		if (!_sel_margin) return 1;
		return ui::edit_doc_view::margin_width() + gutter_strip_width();
	}

	void draw_margin(render::draw_context& draw, const core::recti& rect, const int line_index,
	                 const render::font_face font) const override
	{
		if (!_sel_margin) return;
		const auto& colors = palette::current();
		const auto strip = gutter_strip_width();
		const auto margin_bg = core::color(_theme.style_color(ui::text_style::sel_margin));
		draw.draw_rect(rect, margin_bg);

		// Draw line number in the right part of the margin, the caret's brighter
		auto num_rect = rect;
		num_rect.left += strip;
		num_rect.right -= 4;
		if (_word_wrap && rect.height() > _font_extent.cy) num_rect.bottom = num_rect.top + _font_extent.cy;
		const auto number = std::to_string(line_index + 1);
		const auto measured = draw.measure_text(number, font, render::text_style::single_line, 100000);
		const auto nx = num_rect.right - measured.cx;
		const auto ny = num_rect.top + (num_rect.height() - measured.cy) / 2;
		const auto on_caret = _doc && _doc->cursor_pos().y == line_index;
		draw.draw_text(number, {nx, ny, num_rect.right, ny + measured.cy}, font, render::text_style::single_line,
		               core::color(on_caret ? colors.text_dim : colors.text_faint), {});

		const auto row_top = rect.top;
		const auto row_h = std::min(rect.height(), _font_extent.cy);
		const auto cy = row_top + row_h / 2;

		// A bar down the edge of a line changed since the checkpoint, or by a reload from disk
		if (_hooks.is_changed_line && _hooks.is_changed_line(line_index))
		{
			draw.draw_rect({rect.right - 3, row_top, rect.right, row_top + rect.height()},
			               core::color(palette::changed_line));
		}

		// A dot where the review found something, coloured by how much it matters
		if (const auto finding = _hooks.finding_on_line ? _hooks.finding_on_line(line_index) : 0; finding > 0)
		{
			const auto r = std::max(3, std::min(strip, row_h) / 3);
			const auto cx = rect.left + strip / 2;
			draw.draw_rounded_rect({cx - r, cy - r, cx + r, cy + r}, core::color(palette::finding(finding - 1)), r);
		}
	}

	bool on_margin_click(const int line_index, const core::pointi point, const platform::key_state) override
	{
		if (point.x < gutter_strip_width() && _hooks.on_finding_click && _hooks.finding_on_line &&
		    _hooks.finding_on_line(line_index) > 0)
		{
			_hooks.on_finding_click(line_index);
			return true;
		}
		return false;
	}

	void draw_overlay(render::draw_context& draw, const core::recti& client) const override
	{
		_sticky_rect = {};
		if (!_doc || _doc->empty()) return;

		if (_hover_link) draw_hovered_link(draw, client);

		const auto top_line = first_visible_line();
		refresh_sticky_scope(top_line);
		if (_cached_scope_text.empty() || _cached_scope_line < 0) return;

		const auto top = text_top();
		const auto h = _font_extent.cy + 6;
		if (top + h >= client.bottom) return;

		_sticky_rect = {client.left, top, client.right, top + h};
		const auto bg = _theme.header_background;
		draw.draw_rect(_sticky_rect, core::color(bg));
		draw.draw_rect({_sticky_rect.left, _sticky_rect.bottom - 1, _sticky_rect.right, _sticky_rect.bottom},
		               core::color(_theme.line));

		const auto font = body_font();
		const int left_x = margin_width() + _font_extent.cx;
		const int right_x = std::max(left_x, client.right - 12);
		const int ty = top + 3;

		// Split leading symbol name from trailing " · cx ..." metrics for crisp visual hierarchy.
		const auto sep = _cached_scope_text.find(" \xC2\xB7 ");
		if (sep != std::string::npos)
		{
			const auto head = std::string_view(_cached_scope_text).substr(0, sep);
			const auto tail = std::string_view(_cached_scope_text).substr(sep + 4);
			const int tail_w = draw.measure_text(tail, font, render::text_style::single_line, 1000, 0).cx;
			const int head_right = std::max(left_x, right_x - tail_w - 14);
			draw.draw_text(head, {left_x, ty, head_right, ty + _font_extent.cy}, font, render::text_style::single_line,
			               core::color(_theme.text), {});
			draw.draw_text(tail, {head_right + 8, ty, right_x, ty + _font_extent.cy}, font,
			               render::text_style::single_line_far, core::color(_theme.dim_text), {});
		}
		else
		{
			draw.draw_text(_cached_scope_text, {left_x, ty, right_x, ty + _font_extent.cy}, font,
			               render::text_style::single_line, core::color(_theme.text), {});
		}
	}

	bool on_overlay_click(const core::pointi point) override
	{
		if (!_sticky_rect.is_empty() && _sticky_rect.contains(point) && _cached_scope_line >= 0 &&
		    _hooks.on_jump_to_line)
		{
			_hooks.on_jump_to_line(_cached_scope_line);
			return true;
		}
		return false;
	}

public:
	code_edit_view(app_events& events, code_view_hooks hooks = {}) :
		ui::edit_doc_view(events, events.styles(), events), _hooks(std::move(hooks))
	{
		show_minimap(true);
	}

	// Navigating, the text cannot change and the names that lead somewhere are links
	void navigating(const bool on)
	{
		if (_navigating == on) return;
		_navigating = on;
		_press_on_link = false;
		hover_link({});
		invalidate();
	}

	// Another document has none of this one's links
	void set_buffer(const ui::text_buffer_ptr& d, ui::highlight_fn highlight) override
	{
		_press_on_link = false;
		hover_link({});
		ui::edit_doc_view::set_buffer(d, std::move(highlight));
	}
	[[nodiscard]] bool navigating() const { return _navigating; }
	[[nodiscard]] const std::optional<ui::text_selection>& hovered_link() const { return _hover_link; }
	// A line put at the view's top, the rows of the lines it wraps to and the messages over them counted
	void scroll_line_to_top(const int line) { set_scroll_pixel(line_offset(line)); }
	// Where a place in the text is drawn, in the view's own pixels
	[[nodiscard]] core::pointi point_of(const ui::text_location& at) const { return text_to_client(at); }
	// What the highlighter makes of a place in the text - a comment, a string, a name - as it is drawn
	[[nodiscard]] ui::text_style style_at(const ui::text_location& at) const
	{
		if (!_doc || at.y < 0 || at.y >= static_cast<int>(_doc->size())) return ui::text_style::normal_text;
		const auto count = highlight_runs(at.y);
		auto found = ui::text_style::normal_text;
		for (int i = 0; i < count && _line_blocks[i].pos <= at.x; ++i) found = _line_blocks[i].style;
		return found;
	}

	bool on_event(const ui::control_event& event) override
	{
		if (!_navigating) return ui::edit_doc_view::on_event(event);
		return ui::dispatch_or(event, [this](const ui::control_event& e) { return ui::edit_doc_view::on_event(e); },
		                       [this](const ui::text_event& e) -> bool
		{
			// Typing changes nothing while navigating; Return is the key that follows a link, and says nothing
			if (!e.text.empty() && e.text.find_first_not_of("\r\n") != std::string_view::npos) refuse_edit();
			return true;
		}, [](const ui::text_editing_event&) -> bool { return true; },
		                       [this, &event](const ui::key_event& e) -> bool
		{
			if (e.key == platform::key::enter && !e.keys.has_command_modifier() && !e.keys.shift)
			{
				if (_doc && _hooks.on_follow_link) _hooks.on_follow_link(_doc->cursor_pos());
				return true;
			}
			if (is_edit_key(e))
			{
				refuse_edit();
				return true;
			}
			return ui::edit_doc_view::on_event(event);
		},
		                       [this, &event](const ui::pointer_move_event& e) -> bool
		{
			const auto handled = ui::edit_doc_view::on_event(event);
			hover_link(e.captured ? std::nullopt : link_under(e.loc));
			if (_hover_link)
				if (auto* const h = host()) h->set_cursor(platform::cursor::link);
			return handled;
		},
		                       [this, &event](const ui::pointer_leave_event&) -> bool
		{
			hover_link({});
			return ui::edit_doc_view::on_event(event);
		},
		                       [this, &event](const ui::pointer_down_event& e) -> bool
		{
			_press_on_link = e.button == platform::pointer_button::left && !e.keys.shift && !e.keys.primary() &&
			                 link_under(e.loc).has_value();
			_press_point = e.loc;
			return ui::edit_doc_view::on_event(event);
		}, [this, &event](const ui::pointer_up_event& e) -> bool
		{
			const auto handled = ui::edit_doc_view::on_event(event);
			const auto slop = std::max(4, _font_extent.cx / 2);
			const auto clicked = std::exchange(_press_on_link, false) && e.button == platform::pointer_button::left &&
			                     std::abs(e.loc.x - _press_point.x) <= slop &&
			                     std::abs(e.loc.y - _press_point.y) <= slop && _doc && !_doc->has_selection();
			if (clicked)
				if (const auto link = link_under(e.loc); link && _hooks.on_follow_link)
					_hooks.on_follow_link(client_to_text(e.loc));
			return handled;
		});
	}

	platform::cursor cursor_at(const core::pointi point) const override
	{
		if (_navigating && _hover_link && link_under(point)) return platform::cursor::link;
		return ui::edit_doc_view::cursor_at(point);
	}

	void invalidate_sticky_scope()
	{
		++_scope_gen;
		invalidate();
	}

	[[nodiscard]] std::string current_sticky_scope() const
	{
		if (!_doc || _doc->empty()) return {};
		refresh_sticky_scope(first_visible_line());
		return _cached_scope_text;
	}

	void set_hooks(code_view_hooks hooks)
	{
		_hooks = std::move(hooks);
		++_scope_gen;
		invalidate();
	}
};

using edit_doc_view = ui::edit_doc_view;

inline std::unique_ptr<code_edit_view> make_edit_doc_view(app_events& events, code_view_hooks hooks = {})
{
	return std::make_unique<code_edit_view>(events, std::move(hooks));
}
