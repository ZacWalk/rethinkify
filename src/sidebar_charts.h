// sidebar_charts.h — The Files panel's overview, drawn flat in its prelude: a small treemap of the code coloured by
// health with what changed since the checkpoint lit, how the code's size divides across health bands beside the
// workspace's three health figures, a sparkline of recent activity, and the projects the folder holds, each with
// buttons that open a console running it or not. It scrolls off with the file list.
#pragma once

#include "explore_model.h"
#include "libdesktop/ui/views/view_theme.h"

struct sidebar_day_point
{
	uint32_t day = 0;
	uint32_t commits = 0;
	int64_t added = 0;
	int64_t removed = 0;
	uint32_t files = 0; // files modified that day, where git has no history
};

struct sidebar_project_row
{
	std::string name;
	std::string kind;   // "dd", "CMake", "Cargo"...
	std::string detail; // the run command, or what the project is
	std::string branch; // the repository's branch, for a repository's root project
	int changes = 0;    // files changed in its repository
	bool can_run = false;
	bool current = false; // the project of the document on screen
	int depth = 0;
};

struct sidebar_overview_data
{
	explore::model_ptr model;
	// Code by size in each health band: healthy (9+), moderate (7-9), complex (4-7), at risk (under 4)
	std::array<uint64_t, 4> band_bytes{};
	float hotspot_health = 10.0f;
	float line_health = 10.0f;
	float mean_health = 10.0f;
	std::string worst_name;
	float worst_health = 10.0f;
	bool has_health = false;
	// Most recent last
	std::vector<sidebar_day_point> days;
	uint32_t today = 0;
	int to_review = 0;
	int findings = 0;
	bool since_checkpoint = false;
	std::vector<sidebar_project_row> projects;
	bool projects_expanded = true;
	uint32_t generation = 0;
};

class sidebar_overview
{
public:
	enum class project_button : uint8_t
	{
		run,
		console,
		menu,
	};

	std::function<void(const core::file_path& path, bool changed)> on_open_file;
	std::function<void(explore::color_mode color)> on_open_map;
	std::function<void(uint32_t day)> on_filter_day;
	std::function<void()> on_clear_filter;
	std::function<void()> on_open_review;
	std::function<void(size_t index, project_button button, core::recti bounds)> on_project;
	std::function<void()> on_toggle_projects;
	std::function<void()> on_invalidate;

	void set_visible(bool visible);
	[[nodiscard]] bool visible() const noexcept { return _visible; }

	void set_data(sidebar_overview_data data);
	void set_filter(const code::sidebar_filter& filter, int matched_files);
	[[nodiscard]] const sidebar_overview_data& data() const noexcept { return _data; }

	[[nodiscard]] int calc_height(int width, double scale, int line_height) const;
	void draw(render::draw_context& dc, const core::recti& prelude_rect, const ui::view_theme& theme) const;

	bool on_pointer_down(core::pointi pt, const ui::pointer_down_event& e);
	bool on_pointer_move(core::pointi pt, const ui::pointer_move_event& e);
	bool on_pointer_up(core::pointi pt, const ui::pointer_up_event& e);
	void on_pointer_leave();
	bool on_wheel(core::pointi pt, const ui::wheel_event& e);
	void free_graphics_resources() const;

	// What the hovered part says, for the message bar
	[[nodiscard]] std::string caption_text() const;

	[[nodiscard]] static int health_band(float score) noexcept;
	[[nodiscard]] static core::color32 band_color(int band) noexcept;

private:
	struct project_hit
	{
		core::recti row;
		core::recti run;
		core::recti console;
		core::recti menu;
	};

	struct layout_rects
	{
		core::recti map;
		core::recti map_caption;
		core::recti bands;
		core::recti bands_caption;
		core::recti spark;
		core::recti spark_caption;
		core::recti filter;
		core::recti projects_header;
		std::vector<project_hit> projects;
		int total_height = 0;
		int line_h = 16;
		int row_h = 22;
	};

	[[nodiscard]] layout_rects compute_layout(int width, double scale, int line_height) const;
	void ensure_tiles(const core::recti& map) const;
	[[nodiscard]] int tile_at(core::pointi pt) const;
	[[nodiscard]] int day_at(core::pointi pt) const;
	void notify_invalidate() const;

	// What each part of draw paints with, and where the prelude is
	struct paint_context;
	void draw_map(const paint_context& p) const;
	void draw_bands(const paint_context& p) const;
	void draw_activity(const paint_context& p) const;
	void draw_filter(const paint_context& p) const;
	void draw_projects(const paint_context& p) const;
	void draw_project_row(const paint_context& p, const sidebar_project_row& project, bool hover,
	                      const project_hit& hit) const;
	[[nodiscard]] std::string map_caption(const paint_context& p) const;
	[[nodiscard]] std::string health_caption(const paint_context& p, uint64_t total) const;
	[[nodiscard]] std::string activity_caption(const paint_context& p) const;

	bool _visible = true;
	sidebar_overview_data _data;
	uint32_t _active_day = 0;
	std::string _filter_label;
	int _matched_files = 0;

	// Hover
	int _hover_tile = -1;
	int _hover_day = -1;
	int _hover_project = -1;
	int _hover_button = -1; // 0 run, 1 console, 2 menu
	bool _hover_bands = false;
	bool _hover_header = false;
	bool _hover_filter_clear = false;

	mutable layout_rects _last_layout;
	mutable int _last_width = 0;
	mutable double _last_scale = 1.0;
	mutable int _last_line_h = 16;
	mutable size_t _last_rows = 0;

	mutable std::vector<explore::treemap_tile> _tiles;
	mutable core::recti _tiles_rect;
	mutable const explore::model* _tiles_model = nullptr;
};
