// view_diff.h — A file's changes side by side, split down the middle: the baseline's text - the checkpoint's, or HEAD's
// before one is set - on the left and the working copy's on the right, the lines both keep across from each other, a
// line replaced beside its replacement with what changed in it marked, and what only one side has across from a gap;
// under the header, the review's findings on the file, each a link to its line; down the right, a map of where the
// changes are. Read-only: what it shows is changed in the editor, which a double-click opens at the line.

#pragma once

#include "app.h"
#include "diff.h"

// What the view shows: both texts, their rows, and what colours them
struct diff_model
{
	core::file_path path;
	std::vector<std::string> left;  // the baseline's lines, or the file's on disk
	std::string baseline = "HEAD";  // what the left side is: HEAD, or the checkpoint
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
	view_events& _events;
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

public:
	struct finding_chip
	{
		std::string text;
		int line = -1;        // 0-based in the working copy; -1 for the whole file
		uint8_t severity = 0; // review::level
		// What the row over its line says: what was found, and why it needs a look
		std::string message;
	};

private:
	std::vector<finding_chip> _findings;
	// A line of the working copy to show once the file's changes are read
	core::file_path _pending_path;
	int _pending_line = -1;
	int _current_finding = -1;
	int _hover_finding = -1;
	mutable std::vector<core::recti> _finding_rects;
	// The row of the changes a finding's message is drawn over, and the finding; -1 for none. A model row past it is
	// drawn a row further down.
	int _message_row = -1;
	int _message_finding = -1;

	[[nodiscard]] int display_row(int row) const { return _message_row >= 0 && row >= _message_row ? row + 1 : row; }
	// The model's row drawn at a row of the view; -1 for the message's
	[[nodiscard]] int model_row(int shown) const;
	[[nodiscard]] int shown_rows() const;
	// Puts the finding's message over its row, or none for -1
	void place_message(int finding);

	// The findings strip under the header; none without findings
	[[nodiscard]] int findings_height() const;
	[[nodiscard]] int finding_at(core::pointi point) const;
	void show_finding(int index);

	[[nodiscard]] int rail_width() const;
	// A file new since the baseline, or gone from the disk, has one side to show: it takes the width, untinted
	[[nodiscard]] bool one_sided() const;
	// The header: the file's two sides, with the review's findings on it under them; and the map of the changes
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
	// The finding's message, across both sides over its row
	void draw_message(render::draw_context& dc, const core::recti& body, int y) const;

public:
	// What the application does with Escape, and with a double-click on a row: opens the working copy at a line,
	// the one nearest where only HEAD has one
	std::function<void()> on_close;
	std::function<void(int line)> on_open_line;
	// The review's one-key decisions while the changes show: Space marks the file reviewed and moves on, F notes
	std::function<void()> on_mark_reviewed;
	std::function<void()> on_add_note;
	// The left side is the file as it is on disk, for Compare with Disk, rather than HEAD's
	bool against_disk = false;

	explicit diff_view(view_events& events);

	void set_model(diff_model_ptr model);
	[[nodiscard]] const diff_model_ptr& model() const { return _model; }
	[[nodiscard]] bool has_focus() const { return _has_focus; }
	// Brings the next or the previous change into view, wrapping round; false where there is none
	bool step_change(bool forward);
	// The review's findings on the file shown, as chips under the header
	void set_findings(std::vector<finding_chip> findings);
	// Brings the next or the previous finding into view, wrapping round; false where there is none
	bool step_finding(bool forward);
	// The finding whose message shows over its line, -1 for none
	[[nodiscard]] int message_finding() const { return _message_finding; }
	// The working copy's line at the top of what shows, for a note on it
	[[nodiscard]] int line_in_view() const;
	// Shows a line of the working copy, now or once the changes are read: a finding's, chosen in the Review queue
	void reveal_line(const core::file_path& path, int line);
	[[nodiscard]] int current_change() const { return _current_change; }
	// The row under a point, -1 for none; and the working copy's line it stands for, the nearest below where it has
	// none
	[[nodiscard]] int row_at(core::pointi point) const;
	[[nodiscard]] int right_line(int row) const;

	core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
	void paint(render::draw_context& dc, bool focused) const override;
	bool on_event(const ui::control_event& e) override;
	std::vector<ui::command_ptr> context_commands(core::pointi point) override;
	platform::cursor cursor_at(core::pointi point) const override;
};

using diff_view_ptr = std::unique_ptr<diff_view>;
