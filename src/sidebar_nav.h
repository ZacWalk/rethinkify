// sidebar_nav.h — The sidebar's one row of tabs - Review (with what is left to review), Files and Search - over the
// panel the tab chose. Explore's lenses are in Explore's own header, beside what they change.
#pragma once

#include "explore_model.h"
#include "icons.h"
#include "palette.h"
#include "ui.h"

enum class sidebar_panel_kind : uint8_t
{
	review = 0,
	files,
	search,
};

struct sidebar_nav_state
{
	sidebar_panel_kind panel = sidebar_panel_kind::files;
	int to_review = 0;
	// The panel under the tabs has the keyboard
	bool focused = false;
};

class sidebar_nav_control final : public ui::control
{
	const ui::view_theme& _theme;
	sidebar_nav_state _state;

	struct item_hit
	{
		core::recti rect;
		sidebar_panel_kind panel = sidebar_panel_kind::files;
		std::string label;
		std::string badge;
		bool active = false;
		icon_index icon = icon_index::none;
	};

	mutable std::vector<item_hit> _items;
	// Too narrow for the labels: every tab shows its symbol, the count beside Review's
	mutable bool _as_icons = false;
	mutable core::recti _last_bounds;
	mutable double _last_scale = 1.0;
	int _hover = -1;

	[[nodiscard]] int calc_height(const double scale, const int line_h) const
	{
		const int pad = std::max(4, core::round(5 * scale));
		return pad * 2 + std::max(24, line_h + core::round(10 * scale)) + 1;
	}

	[[nodiscard]] int badge_width(render::draw_context& dc, const std::string& badge,
	                              const render::font_face font) const
	{
		return badge.empty() ? 0 : dc.measure_text(badge, font, render::text_style::single_line, 200, 0).cx + 8;
	}

	// Each tab as wide as its label and count need, what is left shared out; where the labels do not fit, three
	// equal tabs of symbols
	void build_items(render::draw_context& dc, const core::recti b, const int line_h,
	                 const render::font_face font) const
	{
		_items.clear();
		_last_bounds = b;
		_last_scale = dc.scale_factor;
		const auto scale = dc.scale_factor;
		const int pad = std::max(4, core::round(5 * scale));
		const int gap = std::max(2, core::round(3 * scale));
		const int inner = std::max(8, core::round(10 * scale));
		const int row_h = std::max(24, line_h + core::round(10 * scale));
		const int avail_w = std::max(1, b.width() - pad * 2 - gap * 2);
		const int y = b.top + pad;
		const auto badge = _state.to_review > 0 ? std::to_string(_state.to_review) : std::string{};
		const std::tuple<sidebar_panel_kind, const char*, icon_index> tabs[] =
			{{sidebar_panel_kind::review, "Review", icon_index::flag},
		     {sidebar_panel_kind::files, "Files", icon_index::folder},
		     {sidebar_panel_kind::search, "Search", icon_index::search}};
		std::array<int, 3> natural{};
		int needed = 0;
		for (int i = 0; i < 3; ++i)
		{
			const auto& [panel, label, icon] = tabs[i];
			const int b_w = panel == sidebar_panel_kind::review ? badge_width(dc, badge, font) : 0;
			natural[static_cast<size_t>(i)] = dc.measure_text(label, font, render::text_style::single_line, 400, 0).cx +
			                                  (b_w > 0 ? b_w + 5 : 0) + inner * 2;
			needed += natural[static_cast<size_t>(i)];
		}
		_as_icons = needed > avail_w;
		const int spare = _as_icons ? 0 : (avail_w - needed) / 3;
		int x = b.left + pad;
		for (int i = 0; i < 3; ++i)
		{
			const auto& [panel, label, icon] = tabs[i];
			const int w = _as_icons ? avail_w / 3 : natural[static_cast<size_t>(i)] + spare;
			const int right = i == 2 ? b.right - pad : x + w;
			_items.push_back({{x, y, right, y + row_h},
			                  panel,
			                  label,
			                  panel == sidebar_panel_kind::review ? badge : std::string{},
			                  _state.panel == panel,
			                  icon});
			x = right + gap;
		}
	}

	[[nodiscard]] int hit_test(const core::pointi pt) const
	{
		for (int i = 0; i < static_cast<int>(_items.size()); ++i)
			if (_items[static_cast<size_t>(i)].rect.contains(pt)) return i;
		return -1;
	}

public:
	std::function<void(sidebar_panel_kind)> on_select_panel;

	explicit sidebar_nav_control(const ui::view_theme& theme) : _theme(theme)
	{
		traits.focus_on_click = false;
		traits.local_coordinates = true;
	}

	void set_state(const sidebar_nav_state state)
	{
		if (_state.panel == state.panel && _state.to_review == state.to_review && _state.focused == state.focused)
			return;
		_state = state;
		_items.clear();
		invalidate();
	}

	[[nodiscard]] const sidebar_nav_state& state() const noexcept { return _state; }
	bool can_focus() const override { return false; }

	core::sizei measure_content(render::measure_context& mc, const int width_limit) const override
	{
		const auto font = render::make_font(_theme.list_font);
		const int lh = std::max(12, mc.measure_text("Ag", font, render::text_style::single_line, 1000, 0).cy);
		return {width_limit, calc_height(mc.scale_factor, lh)};
	}

	void paint(render::draw_context& dc, const bool) const override
	{
		const core::recti b{0, 0, bounds.width(), bounds.height()};
		if (b.is_empty()) return;

		const auto font = render::make_font(_theme.list_font);
		const int lh = std::max(12, dc.measure_text("Ag", font, render::text_style::single_line, 1000, 0).cy);
		if (_items.empty() || _last_bounds != b || _last_scale != dc.scale_factor) build_items(dc, b, lh, font);

		const auto& colors = palette::current();
		const auto bg = _theme.header_background;
		dc.draw_rect(b, core::color(bg));
		dc.draw_rect({b.left, b.bottom - 1, b.right, b.bottom}, core::color(_theme.line));

		const int r = std::max(3, core::round(4 * dc.scale_factor));
		const int bar_h = std::max(2, core::round(2 * dc.scale_factor));
		for (int i = 0; i < static_cast<int>(_items.size()); ++i)
		{
			const auto& it = _items[static_cast<size_t>(i)];
			const bool hov = i == _hover;
			if (it.active || hov)
				dc.draw_rounded_rect(it.rect, core::color(it.active ? colors.selected : colors.hover), r);
			// The tab chosen is always marked; in the accent while its panel has the keyboard
			if (it.active)
				dc.draw_rect({it.rect.left + 4, it.rect.bottom - bar_h, it.rect.right - 4, it.rect.bottom},
				             core::color(_state.focused ? colors.accent : colors.text_faint));
			const auto txt = core::color(it.active || hov ? _theme.text : _theme.dim_text);

			// The label and its count side by side, centred together, so the count never pushes the label out; where
			// any tab's label does not fit, every tab shows its symbol instead, the count beside Review's
			const int badge_w = badge_width(dc, it.badge, font);
			auto label_w = _as_icons ? std::min(it.rect.height() - 6, core::round(18 * dc.scale_factor))
			                         : dc.measure_text(it.label, font, render::text_style::single_line, 400, 0).cx;
			// Where even the symbol and the count do not fit, the count stands for the tab
			const auto count_alone = _as_icons && badge_w > 0 && label_w + badge_w + 5 > it.rect.width() - 4;
			if (count_alone) label_w = -5;
			const int total = label_w + (badge_w > 0 ? badge_w + 5 : 0);
			int x = it.rect.left + std::max(2, (it.rect.width() - total) / 2);
			if (_as_icons && !count_alone)
				ui::draw_icon(dc, it.icon, {x, it.rect.top + 3, x + label_w, it.rect.bottom - 3}, txt, {},
				              render::font_face::small_icons);
			else if (!_as_icons)
				dc.draw_text(it.label, {x, it.rect.top, it.rect.right, it.rect.bottom}, font,
				             render::text_style::single_line, txt, {});
			if (badge_w > 0)
			{
				x += label_w + 5;
				const core::recti badge_r{x, it.rect.top + 4, x + badge_w, it.rect.bottom - 4};
				dc.draw_rounded_rect(badge_r, core::color(colors.thumb), r);
				dc.draw_text(it.badge, badge_r, font, render::text_style::single_line_center, core::color(colors.text),
				             {});
			}
		}
	}

	bool on_event(const ui::control_event& event) override
	{
		return ui::dispatch_or(event, [](const ui::control_event&) { return false; },
		                       [this](const ui::pointer_move_event& e)
		{
			const int next = hit_test(e.loc);
			if (next != _hover)
			{
				_hover = next;
				invalidate();
			}
		},
		                       [this](const ui::pointer_leave_event&)
		{
			if (_hover != -1)
			{
				_hover = -1;
				invalidate();
			}
		}, [this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			const int hit = hit_test(e.loc);
			if (hit < 0 || hit >= static_cast<int>(_items.size())) return;
			if (on_select_panel) on_select_panel(_items[static_cast<size_t>(hit)].panel);
		});
	}

	platform::cursor cursor_at(const core::pointi pt) const override
	{
		return hit_test(pt) >= 0 ? platform::cursor::link : platform::cursor::normal;
	}
};

// The sidebar: its tabs over the panel they chose. The divider beside it is the panel's scrollbar, a column that runs
// up beside the tabs too, which keep clear of it.
class sidebar_root_element final : public ui::element
{
	ui::element& _nav;
	ui::view_base* _body = nullptr;
	const ui::view_theme& _theme;
	// The column beside the tabs, in the panel's colour, so the column is one strip from top to bottom
	core::recti _beside_tabs;

public:
	sidebar_root_element(ui::element& nav, ui::view_base* body, const ui::view_theme& theme) :
		ui::element(ui::element_options{}), _nav(nav), _body(body), _theme(theme)
	{
		padding = {0, 0};
	}

	void set_body(ui::view_base* const body) noexcept { _body = body; }
	[[nodiscard]] ui::view_base* body() const noexcept { return _body; }

	core::sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		auto res = _nav.measure(mc, width_limit);
		if (_body)
		{
			const auto be = _body->measure(mc, width_limit);
			res.cx = std::max(res.cx, be.cx);
			res.cy += be.cy;
		}
		return res;
	}

	void layout(render::measure_context& mc, const core::recti b) override
	{
		bounds = b;
		const int nav_h = std::min(b.height(), _nav.measure(mc, b.width()).cy);
		// The split gives the panel its column before laying the sidebar out
		const auto column = _body ? std::clamp(_body->scroll_column(), 0, b.width()) : 0;
		_nav.layout(mc, {b.left, b.top, b.right - column, b.top + nav_h});
		_beside_tabs = {b.right - column, b.top, b.right, b.top + nav_h};
		if (_body) _body->layout(mc, {b.left, b.top + nav_h, b.right, b.bottom});
	}

	void render(render::draw_context& dc, const core::pointi offset) const override
	{
		if (!_beside_tabs.is_empty())
			dc.draw_rect(_beside_tabs.offset(offset), core::color(_theme.tool_background, dc.colors.alpha));
		if (_body) _body->render(dc, offset);
		_nav.render(dc, offset);
	}

	void visit_children(core::function_ref<void(ui::element&)> visit) const override
	{
		visit(_nav);
		if (_body) visit(*_body);
	}
};
