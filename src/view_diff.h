// view_diff.h — A file's changes against HEAD side by side, split down the middle: HEAD's text on the left and the
// working copy's on the right, the lines both keep across from each other, a line replaced beside its replacement with
// what changed in it marked, and what only one side has across from a gap; down the right, a map of where the changes
// are. Read-only: what it shows is changed in the editor, which a double-click opens at the line.

#pragma once

#include "app.h"
#include "diff.h"

// What the view shows: both texts, their rows, and what colours them
struct diff_model
{
	core::file_path path;
	std::vector<std::string> left;  // HEAD's lines, or the file's on disk
	std::vector<std::string> right; // the working copy's, unsaved edits and all
	bool head_missing = false;      // the file is not in HEAD: new, or untracked; or not on disk
	bool unsaved = false;           // the right side holds edits not yet saved
	ui::highlight_fn highlight;

	std::vector<diff::row> rows;
	std::vector<int> changes; // the row each change starts at
	// The cookie each line's highlighting starts from, so a comment carried from a line above colours it
	std::vector<uint32_t> left_cookies;
	std::vector<uint32_t> right_cookies;
	int added = 0;
	int removed = 0;

	// Works out the rows, the changes, the counts and the cookies from the lines: on a worker, off the UI thread
	void build();
};

using diff_model_ptr = std::shared_ptr<const diff_model>;

class diff_view final : public ui::view_base
{
	app_events& _events;
	diff_model_ptr _model;
	render::font_face _font = render::font_face::code;
	int _line_height = 16;
	int _char_width = 8;
	int _header_height = 24;
	int _current_change = -1;
	bool _has_focus = false;
	bool _rail_tracking = false;
	mutable std::vector<ui::text_block> _blocks;
	mutable std::string _piece;

	[[nodiscard]] int rail_width() const;
	// The message bar the editor shows the application's messages in, over the header; none without a message
	[[nodiscard]] int bar_height() const;
	[[nodiscard]] int body_top() const;
	[[nodiscard]] core::recti body_rect() const;
	[[nodiscard]] bool on_rail(core::pointi point) const;
	void measure(render::measure_context& mc);
	void update_extent();
	void scroll_rail_to(int y);
	void draw_side(render::draw_context& dc, const core::recti& half, int line, bool left, diff::row_kind change, int y,
	               diff::shared_ends ends) const;
	void draw_text(render::draw_context& dc, const core::recti& clip, int x, int y, std::string_view text,
	               uint32_t cookie, int emphasis_from, int emphasis_to, core::color32 emphasis) const;
	void draw_rail(render::draw_context& dc) const;

public:
	// What the application does with Escape, and with a double-click on a row: opens the working copy at a line,
	// the one nearest where only HEAD has one
	std::function<void()> on_close;
	std::function<void(int line)> on_open_line;
	// The left side is the file as it is on disk, for Compare with Disk, rather than HEAD's
	bool against_disk = false;

	explicit diff_view(app_events& events);

	void set_model(diff_model_ptr model);
	[[nodiscard]] const diff_model_ptr& model() const { return _model; }
	[[nodiscard]] bool has_focus() const { return _has_focus; }
	// Brings the next or the previous change into view, wrapping round; false where there is none
	bool step_change(bool forward);
	[[nodiscard]] int current_change() const { return _current_change; }
	// The row under a point, -1 for none; and the working copy's line it stands for, the nearest below where it has
	// none
	[[nodiscard]] int row_at(core::pointi point) const;
	[[nodiscard]] int right_line(int row) const;

	core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
	void on_placed(render::measure_context& mc) override;
	void scale_changed() override;
	void paint(render::draw_context& dc, bool focused) const override;
	void on_focus(bool focused, bool select_all) override;
	bool on_key(char32_t key, platform::key_state keys) override;
	bool on_wheel(const platform::wheel_event& e) override;
	void on_pointer_down(const platform::pointer_event& e) override;
	void on_pointer_move(const platform::pointer_event& e) override;
	void on_pointer_up(const platform::pointer_event& e) override;
	void on_double_click(const platform::pointer_event& e) override;
	std::vector<ui::command_ptr> context_commands(core::pointi point) override;
	platform::cursor cursor_at(core::pointi point) const override;
};

using diff_view_ptr = std::shared_ptr<diff_view>;
