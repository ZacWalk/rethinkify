// view_list_changes.h — The Review queue: every file changed since the checkpoint - or HEAD, before one is set - in
// three groups: what needs eyes, because the review found something in it; what to skim; and what is reviewed. A file
// that needs eyes has what was found beneath it, each a link to its line. Above the queue, what the change came to and
// the two actions that end a review: a checkpoint, and the notes and findings copied as a prompt for the agent.
// Space marks a file reviewed and moves on to the next.
#pragma once

#include "commands.h"
#include "icons.h"
#include "review_model.h"
#include "view_list.h"
#include "workspace.h"

struct changed_symbol_entry
{
	std::string name;
	std::string kind;
	int line = 0; // 0-based
};

struct change_row
{
	core::file_path path;
	// A finding's or a note's line, 0-based; -1 for the file itself
	int line = -1;
	bool is_group = false;
	review::group group = review::group::needs_eyes;
	bool is_finding = false;
	// A note's index in the notes; -1 for anything else
	int note = -1;
	review::level severity = review::level::info;
};

// What the queue shows: the review, which of its files are reviewed, the notes, and what the baseline is
struct review_queue_data
{
	review::model_ptr model;
	std::function<bool(const review::file_entry&)> is_reviewed;
	std::vector<review::note> notes;
	// "HEAD", or "the checkpoint at 14:02"
	std::string baseline;
	bool building = false;
	bool has_git = false;
	bool multi_repo = false;
};

class changes_list_view final : public list_view
{
	review_queue_data _data;
	int _total_files = 0;
	int _left_files = 0;
	std::array<int, 3> _group_counts{};
	// Groups folded away by the user, the reviewed group starting folded
	std::array<bool, 3> _folded{false, false, true};

	struct prelude_layout
	{
		core::recti summary;
		core::recti checkpoint;
		core::recti prompt;
	};
	mutable prelude_layout _layout;
	int _hover_button = -1;

	[[nodiscard]] int line_height() const { return _font_extent.cy + _events.styles().padding_y; }

	[[nodiscard]] static core::color32 severity_color(const review::level l)
	{
		return palette::finding(static_cast<int>(l));
	}

	// A file's folder as the rows show it: the last folder alone, which is what tells two files of a name apart
	[[nodiscard]] static std::string folder_hint(const review::file_entry& f, const bool multi_repo)
	{
		const auto& rel = f.rel_path;
		const auto slash = rel.find_last_of('/');
		std::string hint;
		if (slash != std::string::npos)
		{
			const auto parent = std::string_view(rel).substr(0, slash);
			const auto up = parent.find_last_of('/');
			hint = std::string(up == std::string_view::npos ? parent : parent.substr(up + 1)) + "/";
		}
		if (multi_repo && !f.repo_name.empty() && !rel.starts_with(f.repo_name + "/"))
			hint = f.repo_name + " \xC2\xB7 " + hint;
		return hint;
	}

protected:
	int calc_header_height() const { return _font_extent.cy + _events.styles().padding_y * 2; }

	void draw_header(render::draw_context& dc, const core::recti& header_rect) const override
	{
		const auto& styles = _events.styles();
		dc.draw_rect(header_rect, core::color(styles.header_background));
		const auto title = _data.building && !_data.model ? std::string("Review \xC2\xB7 reading the changes...")
		                   : _total_files == 0            ? std::string("Review")
		                   : _left_files == 0 ? std::format("Review \xC2\xB7 all {} reviewed", _total_files)
		                                      : std::format("Review \xC2\xB7 {} of {} left", _left_files, _total_files);
		dc.draw_text(title,
		             {header_rect.left + styles.padding_x, header_rect.top + styles.padding_y,
		              header_rect.right - scroll_column() - styles.padding_x, header_rect.bottom},
		             render::make_font(styles.list_font), render::text_style::single_line, core::color(styles.text),
		             {});
	}

	int calc_prelude_height(const int) const override
	{
		// The summary's two lines and the row of buttons
		return line_height() * 2 + line_height() + _events.styles().padding_y * 4;
	}

	void draw_prelude(render::draw_context& dc, const core::recti& prelude_rect) const override
	{
		// Clear of the list's scrollbar, as the rows' cells are
		auto r = prelude_rect;
		r.right = std::max(r.left, r.right - scrollbar_reserve());
		const auto& styles = _events.styles();
		const auto font = render::make_font(styles.list_font);
		const auto lh = line_height();
		const auto pad_x = styles.padding_x + 4;
		const auto bg = styles.tool_background;
		dc.draw_rect(r, core::color(bg));
		const auto text = core::color(styles.text);
		const auto dim = core::color(styles.dim_text);

		auto y = r.top + styles.padding_y;
		const auto* m = _data.model.get();
		const auto since = std::format("Since {}", _data.baseline.empty() ? std::string("HEAD") : _data.baseline);
		dc.draw_text(since, {r.left + pad_x, y, r.right - pad_x, y + lh}, font, render::text_style::single_line, dim,
		             {});
		if (m && (m->added || m->removed))
		{
			const auto counts = std::format("+{}  \xE2\x88\x92{}", m->added, m->removed);
			dc.draw_text(counts, {r.left + pad_x, y, r.right - pad_x, y + lh}, font,
			             render::text_style::single_line_far, core::color(git_colors::modified), {});
		}
		y += lh;

		// What needs eyes, what to skim, and complexity added: the change in one line
		std::string summary;
		if (!_data.has_git) summary = "No git repository: nothing to compare against";
		else if (!m) summary = _data.building ? "Reading the changes..." : "Waiting for git";
		else if (_total_files == 0) summary = "Nothing changed";
		else
		{
			summary = std::format("{} need eyes \xC2\xB7 {} to skim", _group_counts[0], _group_counts[1]);
			if (m->complexity_delta != 0)
				summary += std::format(" \xC2\xB7 complexity {}{}", m->complexity_delta > 0 ? "+" : "",
				                       m->complexity_delta);
		}
		_layout.summary = {r.left + pad_x, y, r.right - pad_x, y + lh};
		dc.draw_text(summary, _layout.summary, font, render::text_style::single_line, _group_counts[0] > 0 ? text : dim,
		             {});
		y += lh + styles.padding_y * 2;

		// The two actions that end a turn of review
		const auto button = [&](const int index, const std::string_view label, const int left, const bool usable)
		{
			const auto w = dc.measure_text(label, font, render::text_style::single_line, 2000, 0).cx + pad_x * 2;
			const core::recti b{left, y, std::min(r.right - pad_x, left + w), y + lh};
			const auto fill = !usable ? bg : _hover_button == index ? styles.handle_hover : styles.handle;
			dc.draw_rounded_rect(b, core::color(fill), 4);
			dc.draw_text(label, b, font, render::text_style::single_line_center, usable ? text : dim, {});
			return b;
		};
		_layout.checkpoint = button(0, "Set checkpoint", r.left + pad_x, _data.has_git);
		const auto prompt_label = _data.notes.empty() ? std::string("Copy prompt")
		                                              : std::format("Copy prompt ({} notes)", _data.notes.size());
		_layout.prompt = button(1, prompt_label, _layout.checkpoint.right + pad_x / 2,
		                        !_data.notes.empty() || (m && m->warnings + m->cautions > 0));
		dc.draw_rect({r.left, r.bottom - 1, r.right, r.bottom}, core::color(styles.line));
	}

	[[nodiscard]] int button_at(const core::pointi pt) const
	{
		if (_layout.checkpoint.contains(pt)) return 0;
		if (_layout.prompt.contains(pt)) return 1;
		return -1;
	}

	bool on_prelude_pointer_down(const core::pointi pt, const ui::pointer_down_event&) override
	{
		const auto b = button_at(pt);
		if (b == 0 && on_checkpoint) on_checkpoint();
		else if (b == 1 && on_copy_prompt) on_copy_prompt();
		else if (_layout.summary.contains(pt) && on_open_changes_map) on_open_changes_map();
		return true;
	}

	bool on_prelude_pointer_move(const core::pointi pt, const ui::pointer_move_event&) override
	{
		if (const auto b = button_at(pt); b != _hover_button)
		{
			_hover_button = b;
			invalidate();
		}
		return true;
	}

	bool on_prelude_pointer_up(const core::pointi, const ui::pointer_up_event&) override { return true; }

	void on_prelude_pointer_leave() override
	{
		if (_hover_button < 0) return;
		_hover_button = -1;
		invalidate();
	}

	[[nodiscard]] core::color32 item_text_color(const list_view_item& item) const override
	{
		if (const auto row = item.as<change_row>(); row && row->is_finding)
			return row->severity == review::level::info ? _theme.dim_text : _theme.text;
		if (const auto row = item.as<change_row>(); row && !row->is_group && row->group == review::group::reviewed)
			return _theme.dim_text;
		return list_view::item_text_color(item);
	}

	void on_item_selected(const list_view_item_ptr& item, const bool activated) override
	{
		if (!item) return;
		const auto row = item->as<change_row>();
		if (!row) return;
		if (row->is_group)
		{
			if (activated)
			{
				auto& folded = _folded[static_cast<size_t>(row->group)];
				folded = !folded;
				if (on_refresh_list) on_refresh_list();
			}
			return;
		}
		if (row->note >= 0)
		{
			if (on_open_line) on_open_line(row->path, row->line);
			return;
		}
		if (row->is_finding)
		{
			if (activated && on_open_line) on_open_line(row->path, row->line);
			else if (on_open_finding) on_open_finding(row->path, row->line);
			return;
		}
		if (activated)
		{
			if (on_open_editor) on_open_editor(row->path);
		}
		else if (on_open_diff) on_open_diff(row->path);
	}

	bool on_event(const ui::control_event& event) override
	{
		return ui::dispatch_or(event, [this](const ui::control_event& e) { return list_view::on_event(e); },
		                       [this](const ui::key_event& e) -> bool
		{
			if (e.key == platform::key::escape)
			{
				if (on_close_panel) on_close_panel();
				return true;
			}
			const auto sel = selected_item();
			const auto row = sel ? sel->as<change_row>() : nullptr;
			if (e.key == platform::key::space && !e.keys.has_command_modifier() && row && !row->is_group &&
			    row->note < 0 && !row->path.is_empty() && on_toggle_reviewed)
			{
				on_toggle_reviewed(row->path);
				return true;
			}
			if (e.key == platform::key::del && row && row->note >= 0 && on_remove_note)
			{
				on_remove_note(static_cast<size_t>(row->note));
				return true;
			}
			return list_view::on_event(e);
		});
	}

	[[nodiscard]] std::string row_text(const list_view_item& item) const override
	{
		if (const auto row = item.as<change_row>(); row && !row->path.is_empty() && !row->is_finding && row->note < 0)
			return row->path.str();
		return ui::list_view::row_text(item);
	}

	std::vector<ui::command_ptr> context_commands(const core::pointi point) override
	{
		(void)ui::list_view::context_commands(point);
		take_focus(false);
		const auto hit = selection_from_point({point.x, point.y + scroll_offset().y});
		const auto row = hit ? hit->as<change_row>() : nullptr;
		std::vector<ui::command_ptr> items;
		if (row && row->note >= 0)
		{
			items.push_back(make_ui_command("&Remove Note", [this, index = static_cast<size_t>(row->note)]
			{
				if (on_remove_note) on_remove_note(index);
			}));
			items.push_back(make_ui_separator());
		}
		else if (row && !row->is_group && !row->path.is_empty())
		{
			const auto path = row->path;
			items.push_back(make_ui_command("Show &Changes", [this, path]
			{
				if (on_open_diff) on_open_diff(path);
			}));
			items.push_back(make_ui_command("&Open in Editor", [this, path]
			{
				if (on_open_editor) on_open_editor(path);
			}));
			items.push_back(make_ui_command("Toggle &Reviewed (Space)", [this, path]
			{
				if (on_toggle_reviewed) on_toggle_reviewed(path);
			}));
			items.push_back(make_ui_separator());
			auto reveal = make_ui_command(std::string(reveal_menu_text()),
			                              [path] { platform::show_in_file_browser(path); });
			reveal->icon = icon_index::reveal;
			items.push_back(std::move(reveal));
			items.push_back(_events.command_menu_item(command_id::edit_copy, nullptr, nullptr, nullptr, "Copy &Path"));
			items.push_back(make_ui_separator());
		}
		items.push_back(_events.command_menu_item(command_id::review_next_finding));
		items.push_back(_events.command_menu_item(command_id::git_next_changed_file));
		items.push_back(make_ui_separator());
		items.push_back(_events.command_menu_item(command_id::review_copy_prompt));
		items.push_back(_events.command_menu_item(command_id::review_checkpoint));
		items.push_back(_events.command_menu_item(command_id::review_clear_checkpoint));
		items.push_back(make_ui_separator());
		items.push_back(_events.command_menu_item(command_id::git_refresh));
		items.push_back(
			_events.command_menu_item(command_id::view_toggle_changes, nullptr, nullptr, nullptr, "Close &Review"));
		return items;
	}

public:
	std::function<void(const core::file_path&)> on_open_diff;
	std::function<void(const core::file_path&)> on_open_editor;
	// A finding chosen: its file's changes at its line; activated, the editor there
	std::function<void(const core::file_path&, int line_0based)> on_open_finding;
	std::function<void(const core::file_path&, int line_0based)> on_open_line;
	std::function<void(const core::file_path&)> on_toggle_reviewed;
	std::function<void(size_t)> on_remove_note;
	std::function<void()> on_checkpoint;
	std::function<void()> on_copy_prompt;
	std::function<void()> on_open_changes_map;
	std::function<void()> on_close_panel;
	std::function<void()> on_refresh_list;

	explicit changes_list_view(app_events& events) : list_view(events) {}

	[[nodiscard]] int total_files() const { return _total_files; }
	[[nodiscard]] int files_left() const { return _left_files; }
	[[nodiscard]] int group_count(const review::group g) const { return _group_counts[static_cast<size_t>(g)]; }

	// The path of the file the selection is on, or under
	[[nodiscard]] core::file_path selected_path() const
	{
		const auto sel = selected_item();
		const auto row = sel ? sel->as<change_row>() : nullptr;
		return row && row->note < 0 ? row->path : core::file_path{};
	}

	// Selects a file's row, without opening anything: what opens it is the caller's
	void select_path(const core::file_path& path)
	{
		for (int i = 0; i < static_cast<int>(_items.size()); ++i)
		{
			const auto& item = _items[static_cast<size_t>(i)];
			const auto row = item ? item->as<change_row>() : nullptr;
			if (!row || row->is_group || row->is_finding || row->note >= 0 || !(row->path == path)) continue;
			set_selected(i);
			ensure_visible(item);
			invalidate();
			return;
		}
	}

	// Selects a finding's row, or its file's where the finding has none of its own in the queue
	void select_finding(const core::file_path& path, const int line)
	{
		for (int i = 0; i < static_cast<int>(_items.size()); ++i)
		{
			const auto& item = _items[static_cast<size_t>(i)];
			const auto row = item ? item->as<change_row>() : nullptr;
			if (!row || !row->is_finding || row->line != line || !(row->path == path)) continue;
			set_selected(i);
			ensure_visible(item);
			invalidate();
			return;
		}
		select_path(path);
	}

	void populate(review_queue_data data)
	{
		_data = std::move(data);
		const auto keep = selected_item();
		const auto keep_row = keep ? keep->as<change_row>() : nullptr;

		std::vector<list_view_item_ptr> items;
		_total_files = 0;
		_left_files = 0;
		_group_counts = {};
		std::array<std::vector<const review::file_entry*>, 3> groups;
		if (_data.model)
		{
			for (const auto& f : _data.model->files)
			{
				const auto reviewed = _data.is_reviewed && _data.is_reviewed(f);
				const auto g = f.group_for(reviewed);
				groups[static_cast<size_t>(g)].push_back(&f);
				++_group_counts[static_cast<size_t>(g)];
				++_total_files;
				if (!reviewed) ++_left_files;
			}
		}

		for (size_t gi = 0; gi < groups.size(); ++gi)
		{
			const auto& files = groups[gi];
			if (files.empty()) continue;
			const auto g = static_cast<review::group>(gi);
			auto header = std::make_shared<list_view_item>();
			header->text = std::format("{}  {}", review::group_name(g), files.size());
			header->is_group = true;
			header->expanded = !_folded[gi];
			header->data = std::make_shared<change_row>(change_row{.path = {}, .is_group = true, .group = g});
			items.push_back(std::move(header));
			if (_folded[gi]) continue;

			for (const auto* f : files)
			{
				auto row = std::make_shared<list_view_item>();
				const auto slash = f->rel_path.find_last_of('/');
				row->text = slash == std::string::npos ? f->rel_path : f->rel_path.substr(slash + 1);
				row->prefix = folder_hint(*f, _data.multi_repo);
				row->depth = 1;
				if (f->report.complexity_delta != 0)
					row->trailing.push_back(
						{std::format("cx{}{}", f->report.complexity_delta > 0 ? "+" : "", f->report.complexity_delta),
					     f->report.complexity_delta >= 5 ? core::rgba(236, 172, 72) : _theme.dim_text});
				if (f->has_findings())
					row->trailing.push_back(
						{std::format("\xE2\x9A\x91{}", f->warnings + f->cautions), severity_color(f->worst)});
				if (f->is_binary) row->trailing.push_back({"binary", _theme.dim_text});
				else
				{
					if (f->report.added_lines > 0)
						row->trailing.push_back({std::format("+{}", f->report.added_lines), git_colors::added});
					if (f->report.removed_lines > 0)
						row->trailing.push_back(
							{std::format("\xE2\x88\x92{}", f->report.removed_lines), git_colors::removed});
				}
				if (f->is_deleted) row->trailing.push_back({"D", git_colors::of('D')});
				row->data = std::make_shared<change_row>(change_row{.path = f->path, .group = g});
				items.push_back(std::move(row));

				// Beneath a file that needs eyes, what was found in it, worst first
				if (g != review::group::needs_eyes) continue;
				int shown = 0;
				const auto findings = f->warnings + f->cautions;
				for (const auto& s : f->report.signals)
				{
					if (s.severity == review::level::info) continue;
					if (shown == 4 && findings > 5)
					{
						auto more = std::make_shared<list_view_item>();
						more->text = std::format("{} more in the changes", findings - shown);
						more->depth = 2;
						more->data = std::make_shared<change_row>(change_row{.path = f->path,
						                                                     .line = -1,
						                                                     .group = g,
						                                                     .is_finding = true,
						                                                     .severity = review::level::info});
						items.push_back(std::move(more));
						break;
					}
					auto finding = std::make_shared<list_view_item>();
					finding->text = s.message;
					finding->prefix = s.line >= 0 ? std::format(":{}  ", s.line + 1) : std::string{};
					finding->depth = 2;
					finding->trailing.push_back({s.severity == review::level::warning ? "\xE2\x97\x8F" : "\xE2\x97\x8B",
					                             severity_color(s.severity)});
					finding->data = std::make_shared<change_row>(change_row{.path = f->path,
					                                                        .line = s.line,
					                                                        .group = g,
					                                                        .is_finding = true,
					                                                        .severity = s.severity});
					items.push_back(std::move(finding));
					++shown;
				}
			}
		}

		// The notes written for the agent, which the prompt gathers
		if (!_data.notes.empty())
		{
			auto header = std::make_shared<list_view_item>();
			header->text = std::format("Notes  {}", _data.notes.size());
			header->is_group = true;
			header->expanded = true;
			header->data = std::make_shared<change_row>(
				change_row{.path = {}, .is_group = true, .group = review::group::skim});
			items.push_back(std::move(header));
			for (size_t i = 0; i < _data.notes.size(); ++i)
			{
				const auto& n = _data.notes[i];
				auto row = std::make_shared<list_view_item>();
				const auto slash = n.rel_path.find_last_of('/');
				row->prefix = std::format("{}:{}  ",
				                          slash == std::string::npos ? n.rel_path : n.rel_path.substr(slash + 1),
				                          n.line + 1);
				row->text = n.text;
				row->depth = 1;
				row->data = std::make_shared<change_row>(
					change_row{.path = n.path, .line = n.line, .note = static_cast<int>(i)});
				items.push_back(std::move(row));
			}
		}

		if (items.empty())
		{
			auto empty = std::make_shared<list_view_item>();
			empty->text = !_data.has_git ? "(Open a folder with a git repository to review its changes)"
			              : !_data.model ? "(Reading the changes...)"
			              : _data.model->since_checkpoint ? "(Nothing changed since the checkpoint)"
			                                              : "(No uncommitted changes)";
			empty->data = std::make_shared<change_row>(change_row{});
			items.push_back(std::move(empty));
		}

		_items = std::move(items);
		_header_height = calc_header_height();
		layout_list();

		// The selection stays on the row it was on, where that row is still there
		if (keep_row)
		{
			for (const auto& item : _items)
			{
				const auto row = item->as<change_row>();
				if (!row || row->is_group != keep_row->is_group || row->is_finding != keep_row->is_finding ||
				    row->note != keep_row->note || !(row->path == keep_row->path) || row->line != keep_row->line)
					continue;
				if (row->is_group && row->group != keep_row->group) continue;
				_selected_item = item;
				break;
			}
		}
		invalidate();
	}
};

using changes_view_ptr = std::unique_ptr<changes_list_view>;
