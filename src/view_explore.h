// view_explore.h — Full-window Code Explore mode (F4): a header of lens tabs and their options over switchable
// lenses (treemap Map, Changes impact graph, Dependency/Include/Target graphs, Complexity x Churn Hotspots and weekly
// Trends), the Map and Hotspots cross-linked by live brushing to a collapsible Code Timeline with a ui::scroll_map
// minimap and drag-to-range selection.
#pragma once

#include "app.h"
#include "explore_model.h"
#include "trends.h"
#include "libdesktop/ui/scroll_map.h"
#include "libdesktop/ui/views/view_base.h"

class explore_view final : public ui::view_base
{
public:
	std::function<void(const core::file_path&, uint32_t line)> on_open_file;
	std::function<void(const core::file_path&)> on_open_diff;
	std::function<void()> on_open_changes_panel;
	std::function<void(uint32_t first_day, uint32_t last_day)> on_select_day_range;
	std::function<void(const core::file_path& repo_path)> on_zoom_repo;
	std::function<void(const core::file_path& file_path)> on_focus_dep_file;
	std::function<void()> on_close;
	std::function<void()> on_state_changed;
	std::function<void()> on_hover_changed;
	// Before a click or a key moves somewhere - into a folder, out of one - so Back can return
	std::function<void()> on_navigate;

	explicit explore_view(app_events& events);
	~explore_view() override = default;

	void set_model(explore::model_ptr model);
	[[nodiscard]] const explore::model_ptr& model() const noexcept { return _model; }

	void set_lens(explore::lens l);
	[[nodiscard]] explore::lens active_lens() const noexcept { return _lens; }

	void set_color_mode(explore::color_mode c);
	[[nodiscard]] explore::color_mode active_color_mode() const noexcept { return _color; }

	void set_dep_scope(explore::dep_scope s);
	[[nodiscard]] explore::dep_scope active_dep_scope() const noexcept { return _dep_scope; }

	void set_changes_as_map(bool as_map);
	[[nodiscard]] bool changes_as_map() const noexcept { return _changes_as_map; }

	void zoom_to_node(uint32_t node_index);
	void zoom_out();
	[[nodiscard]] uint32_t zoom_node() const noexcept { return _zoom_node; }
	[[nodiscard]] std::string zoom_path() const;
	// The folder zoomed into by its path from the top, empty for the top; and zooming to one so named, now or once the
	// model that has it arrives
	[[nodiscard]] std::string zoom_folder() const;
	void zoom_to_folder(std::string_view folder);
	[[nodiscard]] std::vector<std::pair<std::string, uint32_t>> zoom_crumbs() const;
	[[nodiscard]] std::string status_text() const { return footer_text(); }

	// The timeline beside the Map and Hotspots, shown or folded away
	void set_timeline_shown(bool shown);
	[[nodiscard]] bool timeline_shown() const noexcept { return _timeline_on; }

	// What the Trends lens draws: the weekly model, and whether a newer one is being read
	void set_trends(std::shared_ptr<const trends::model> model, bool building);
	std::function<void()> on_trends_needed;

	void paint(render::draw_context& dc, bool focused) const override;
	bool on_event(const ui::control_event& event) override;
	void dispatch_event(const ui::element_event& event) override;
	platform::cursor cursor_at(core::pointi point) const override;

private:
	struct pill_button
	{
		core::recti rect;
		std::string label;
		bool active = false;
		int kind = 0; // 0=lens, 1=color, 2=dep_scope, 3=zoom_up, 4=close, 5=changes as map, 7=timeline
		int value = 0;
	};

	struct timeline_row
	{
		bool is_header = false;
		bool is_working_tree = false;
		bool is_notice = false;
		int32_t day_index = -1; // into _model->days
		std::string header_text;
		int top = 0;
		int bottom = 0;
	};

	struct graph_node_layout
	{
		uint32_t node_index = 0;
		core::recti rect;
	};

	app_events& _events;
	explore::model_ptr _model;
	explore::lens _lens = explore::lens::map;
	explore::color_mode _color = explore::color_mode::language;
	explore::dep_scope _dep_scope = explore::dep_scope::includes;
	bool _changes_as_map = false; // in Changes lens: false = Causal Impact Graph, true = Change-Lit Map
	bool _timeline_on = true;
	std::shared_ptr<const trends::model> _trends;
	bool _trends_building = false;
	int _hover_week = -1;
	mutable core::recti _trends_rect;
	mutable int _trends_bar_w = 0;
	uint32_t _zoom_node = 0;
	// A folder to zoom into once the model has it
	std::string _pending_zoom;

	// Cached pane geometry
	mutable core::recti _topbar_rect;
	mutable core::recti _briefing_rect;
	mutable core::recti _left_rect;
	mutable core::recti _legend_rect;
	mutable core::recti _right_rect;
	mutable core::recti _timeline_rect;
	mutable core::recti _minimap_rect;
	mutable core::recti _footer_rect;
	mutable std::vector<pill_button> _pills;

	// Cached left-lens layouts
	mutable std::vector<explore::treemap_tile> _tiles;
	mutable core::recti _tiles_bounds;
	mutable uint32_t _tiles_zoom = 0;
	mutable const explore::model* _tiles_model = nullptr;

	mutable std::vector<graph_node_layout> _graph_nodes;
	mutable core::recti _graph_bounds;
	mutable explore::dep_scope _graph_scope = explore::dep_scope::includes;
	mutable explore::lens _graph_lens = explore::lens::dependencies;
	mutable const explore::model* _graph_model = nullptr;

	// Cached DSM geometry & hover
	mutable core::recti _dsm_grid_rect;
	mutable int _dsm_cell_px = 0;
	mutable int _dsm_label_w = 0;
	int _hover_dsm_row = -1;
	int _hover_dsm_col = -1;

	// Cached timeline rows & scroll_map minimap
	mutable std::vector<timeline_row> _tl_rows;
	mutable int _tl_content_height = 0;
	mutable const explore::model* _tl_model = nullptr;
	mutable int _tl_scroll_y = 0;
	mutable ui::scroll_map _tl_minimap;
	mutable core::sizei _tl_map_extent;
	mutable const explore::model* _tl_map_model = nullptr;

	// Hover & linked brushing state
	int _hover_pill = -1;
	int _hover_tile = -1;        // index into _tiles
	int _hover_graph_node = -1;  // index into _graph_nodes
	int _hover_hotspot = -1;     // index into _model->hotspots
	int _hover_tl_row = -1;      // index into _tl_rows
	bool _brushing_from_right = false;
	bool _brushing_from_left = false;
	std::vector<uint8_t> _brushed_files;             // size = _model->files.size()
	std::unordered_set<uint32_t> _brushed_days;      // calendar days highlighted on timeline

	// Timeline drag-to-range & minimap drag
	bool _tl_dragging = false;
	int _tl_drag_anchor = -1;
	int _tl_drag_current = -1;
	bool _minimap_dragging = false;

	void ensure_layout(render::draw_context& dc) const;
	void ensure_treemap_layout() const;
	void ensure_graph_layout() const;
	void ensure_timeline_layout(int row_h, int header_h) const;
	void ensure_timeline_minimap() const;
	void scroll_timeline_to(int y);

	void update_brush_from_left();
	void update_brush_from_right();
	void clear_hover();

	[[nodiscard]] core::color32 tile_color(const explore::treemap_tile& tile) const;
	void hotspot_rects(core::recti& plot, core::recti& table) const noexcept;
	[[nodiscard]] core::pointi hotspot_pos(const explore::hotspot_point& pt, const core::recti& plot) const;
	[[nodiscard]] int hit_test_tile(core::pointi pt) const;
	[[nodiscard]] int hit_test_graph_node(core::pointi pt) const;
	[[nodiscard]] int hit_test_hotspot(core::pointi pt) const;
	[[nodiscard]] int hit_test_timeline_row(core::pointi pt) const;
	[[nodiscard]] std::string footer_text() const;

	bool handle_key_event(const ui::key_event& e);
	void handle_pointer_down(const ui::pointer_down_event& e);
	void handle_pointer_move(const ui::pointer_move_event& e);
	void handle_pointer_up();

	[[nodiscard]] const explore::dep_graph& current_graph() const noexcept;
	[[nodiscard]] bool showing_treemap() const noexcept
	{
		return _lens == explore::lens::map || (_lens == explore::lens::changes && _changes_as_map);
	}
	[[nodiscard]] bool showing_graph() const noexcept
	{
		return (_lens == explore::lens::dependencies && _dep_scope != explore::dep_scope::dsm) ||
		       (_lens == explore::lens::changes && !_changes_as_map);
	}
	[[nodiscard]] bool showing_dsm() const noexcept
	{
		return _lens == explore::lens::dependencies && _dep_scope == explore::dep_scope::dsm;
	}
	// The timeline sits beside the lenses where time explains what they show
	[[nodiscard]] bool timeline_visible() const noexcept
	{
		return _timeline_on && (_lens == explore::lens::map || _lens == explore::lens::hotspots);
	}
	[[nodiscard]] int hit_test_week(core::pointi pt) const;
	void build_pills(render::draw_context& dc, render::font_face font, int top, int height) const;

	void draw_topbar(render::draw_context& dc, render::font_face font) const;
	void draw_briefing(render::draw_context& dc, render::font_face font) const;
	void draw_treemap(render::draw_context& dc, render::font_face font) const;
	void draw_dep_graph(render::draw_context& dc, render::font_face font) const;
	void draw_dsm(render::draw_context& dc, render::font_face font) const;
	void draw_hotspots(render::draw_context& dc, render::font_face font) const;
	void draw_legend(render::draw_context& dc, render::font_face font) const;
	void draw_timeline(render::draw_context& dc, render::font_face font) const;
	void draw_trends(render::draw_context& dc, render::font_face font) const;
	void draw_footer(render::draw_context& dc, render::font_face font) const;
};

using explore_view_ptr = std::unique_ptr<explore_view>;
