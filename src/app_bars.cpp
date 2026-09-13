// app_bars.cpp — The window's bars, as Diffractor, ImageWalker and Potato arrange theirs: the title bar - the name,
// the history, the address box centred in it, and the Review and Explore buttons beside the main menu, "..." - over
// the panes, and the status bar under them, with the document's repository, the file's health and the editor's
// options. The address box shows breadcrumbs of where the document is until it is typed in. And the one accelerator
// dispatcher, which runs the command table's keys, chords included, through its command set.

#include "pch.h"

#include "app_state.h"
#include "view_list_files.h"
#include "view_list_search.h"
#include "view_list_changes.h"

namespace
{
	// The title bar over the panes and the status bar under them: app_state's, declared before this, so they outlive it
	class rethinkify_root_element final : public ui::element
	{
		ui::element& _title;
		ui::element* _content;
		ui::element& _status;

	public:
		rethinkify_root_element(ui::element& title, ui::element& content, ui::element& status) :
			ui::element(ui::element_options{}), _title(title), _content(&content), _status(status)
		{
			padding = {0, 0};
		}

		void set_content(ui::element* const content) noexcept { _content = content; }

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			core::sizei result;
			for (auto* const e : {&_title, _content, &_status})
			{
				if (!e) continue;
				const auto extent = e->measure(mc, width_limit);
				result.cx = std::max(result.cx, extent.cx);
				result.cy += extent.cy;
			}
			return result;
		}

		void layout(render::measure_context& mc, const core::recti b) override
		{
			bounds = b;
			const auto title = std::min(b.height(), _title.measure(mc, b.width()).cy);
			const auto status = std::min(b.height() - title, _status.measure(mc, b.width()).cy);
			_title.layout(mc, {b.left, b.top, b.right, b.top + title});
			if (_content) _content->layout(mc, {b.left, b.top + title, b.right, b.bottom - status});
			_status.layout(mc, {b.left, b.bottom - status, b.right, b.bottom});
		}

		void render(render::draw_context& dc, const core::pointi offset) const override
		{
			if (_content) _content->render(dc, offset);
			_title.render(dc, offset);
			_status.render(dc, offset);

			// Crisp 1px hairline framing separating title bar, workspace panes, and status bar.
			const auto b = bounds.offset(offset);
			const auto line = core::color(palette::current().hairline);
			const int ty = _title.bounds.bottom + offset.y;
			const int sy = _status.bounds.top + offset.y;
			if (ty > b.top && ty < b.bottom) dc.draw_rect({b.left, ty - 1, b.right, ty}, line);
			if (sy > b.top && sy < b.bottom) dc.draw_rect({b.left, sy, b.right, sy + 1}, line);
		}

		// The order Tab visits their controls in: the title bar's, the panes', the status bar's
		void visit_children(core::function_ref<void(ui::element&)> visit) const override
		{
			visit(_title);
			if (_content) visit(*_content);
			visit(_status);
		}
	};

}

void app_state::build_window_content()
{
	_sidebar_nav = std::make_unique<sidebar_nav_control>(_styles);
	_sidebar_nav->on_select_panel = [this](const sidebar_panel_kind panel)
	{
		if (panel == sidebar_panel_kind::files)
		{
			if (is_search(get_mode())) set_mode(with_search(get_mode(), false));
			if (_changes_panel) set_changes_panel(false);
			else
			{
				place_panes();
				if (_frame) _frame->layout();
			}
			set_focus(view_focus::list);
		}
		else if (panel == sidebar_panel_kind::review)
		{
			set_changes_panel(true);
		}
		else if (panel == sidebar_panel_kind::search)
		{
			if (_changes_panel) set_changes_panel(false);
			if (!is_search(get_mode())) set_mode(with_search(get_mode(), true));
			else
			{
				place_panes();
				if (_frame) _frame->layout();
			}
			set_focus(view_focus::list);
		}
	};
	_sidebar_root = std::make_unique<sidebar_root_element>(*_sidebar_nav, left_pane(), _styles);

	_panel_element = std::make_unique<ui::split_element>(_sidebar_root.get(), document_pane(),
	                                                     ui::split_element::orientation::vertical,
	                                                     _changes_panel ? _review_splitter._ratio
	                                                                    : _panel_splitter._ratio,
	                                                     _styles);
	// The divider is also the scrollbar of the panel under the tabs, as Diffractor's sidebar has it: its upper part
	// resizes the sidebar, the track below scrolls the panel
	_panel_element->bar_scrolls_first(true);
	create_bars();
	_root_element = std::make_unique<rethinkify_root_element>(*_title_bar, *_panel_element, *_status_bar);
	sync_root_content();
	sync_sidebar_nav();
	update_breadcrumbs();
	sync_status_bar_layout(true);
	update_bars();
}

void app_state::sync_root_content()
{
	// Explore now lives inside document_pane() right beside the persistent Sidebar Navigation Root.
	place_panes();
	if (auto* root = dynamic_cast<rethinkify_root_element*>(_root_element.get()))
		root->set_content(_panel_element.get());
}

void app_state::sync_sidebar_nav()
{
	if (!_sidebar_nav) return;
	sidebar_nav_state st;
	st.panel = is_search(get_mode()) ? sidebar_panel_kind::search
	           : _changes_panel      ? sidebar_panel_kind::review
	                                 : sidebar_panel_kind::files;
	int unreviewed = 0;
	if (_review)
		for (const auto& f : _review->files)
			if (!is_file_reviewed(f.path)) ++unreviewed;
	st.to_review = unreviewed;
	st.focused = list_has_focus();
	_sidebar_nav->set_state(st);
}

ui::command_ptr app_state::bar_command(const command_id id, const icon_index icon)
{
	auto command = command_menu_item(id);
	command->icon = icon;
	if (const auto* def = get_commands().find(id)) command->tooltip_text = def->description;
	_bar_commands.push_back(command);
	return command;
}

void app_state::create_bars()
{
	_bar_commands.clear();
	_update_command = bar_command(command_id::help_new_version, icon_index::lightbulb);
	_update_command->visible = !_available_version.empty();
	_update_command->highlight = true;
	const auto back = bar_command(command_id::nav_back, icon_index::back);
	const auto forward = bar_command(command_id::nav_forward, icon_index::forward);
	const auto search_btn = bar_command(command_id::edit_search_files, icon_index::find);
	// The Review button counts what is left to review, so the next agent turn shows in the title bar
	_review_command = bar_command(command_id::view_toggle_changes, icon_index::flag);
	const auto explore = bar_command(command_id::view_explore, icon_index::history);

	// Open Folder sits right beside Back/Forward in the Title Bar (with recent folders dropdown).
	_folder_command = make_ui_command("Open Folder");
	_folder_command->icon = icon_index::open_folder;
	_folder_command->tooltip_text = "Open a folder or switch recent workspaces";
	_folder_command->menu = [this]
	{
		return build_folder_menu();
	};

	// Settings and more: the main menu, behind "...", as Chrome's and Edge's
	_menu_command = make_ui_command("Settings and More");
	_menu_command->icon = icon_index::more;
	_menu_command->tooltip_text = platform::alt_activates_menu_bar ? "Settings and more (Alt+F)" : "Settings and more";
	_menu_command->menu = [this]
	{
		return main_menu();
	};

	ui::toolbar_styles navigation;
	navigation.button_extent = {30, 40};
	_history_bar = ui::make_toolbar(navigation, {_update_command, back, forward, _folder_command});
	_history_compact = ui::make_toolbar(navigation, {_update_command, back, _folder_command});
	// Buttons as wide as what they say, as Review's count of what is left must be read
	const ui::toolbar_styles actions;
	_actions_bar = ui::make_toolbar(actions, {search_btn, nullptr, _review_command, explore});
	_actions_compact = ui::make_toolbar(actions, {_review_command});

	ui::toolbar_styles caption;
	caption.button_extent = {40, 40};
	_caption_commands = ui::make_caption_commands(window(), [this]
	{
		if (_frame) _frame->close();
	});
	// Maximize from full screen puts the window back first, as the screen it fills is not a maximized window
	if (_caption_commands.size() > 1 && _caption_commands[1])
		_caption_commands[1]->invoke = [this, maximize = std::move(_caption_commands[1]->invoke)]
		{
			if (_full_screen) set_full_screen(false);
			else if (maximize) maximize();
		};
	_caption_bar = ui::make_toolbar(caption, _caption_commands);
	_menu_bar = ui::make_toolbar(caption, {_menu_command});

	ui::title_bar_parts parts;
	parts.leading = _history_bar.get();
	parts.leading_compact = _history_compact.get();
	parts.trailing = _actions_bar.get();
	parts.trailing_compact = _actions_compact.get();
	parts.menu = _menu_bar.get();
	parts.caption = _caption_bar.get();
	_title_bar = ui::make_title_bar(window(), parts, icon_index::none, g_app_name,
	                                _address && _address->active() ? static_cast<ui::control*>(_address->edit())
	                                                               : static_cast<ui::control*>(_breadcrumbs.get()),
	                                _menu_command);

	// --- The status bar: what it reports, and the editor's options ---
	_repository_command = make_ui_command("Repository");
	_repository_command->icon = icon_index::branch;
	_repository_command->tooltip_text = "The document's repository, its branch and its uncommitted changes";
	_repository_command->menu = [this]
	{
		std::vector<ui::command_ptr> items;
		const auto* current = target_repository();
		for (const auto& r : _repos)
		{
			const auto status = workspace::describe_status(r);
			auto text = ui::escape_mnemonic(r.name);
			if (!status.empty()) text += " \xE2\x80\x94 " + status;
			// A repository chosen here is shown in the folder browser, where its project's buttons are
			auto item = make_ui_command(text, [this, path = r.path] { show_folder_in_files(path); });
			item->checkable = true;
			item->checked = current == &r;
			items.push_back(std::move(item));
		}
		if (items.empty()) items.push_back(make_ui_command("(No repository in this folder)", {}, false));
		items.push_back(make_ui_separator());
		items.push_back(command_menu_item(command_id::view_toggle_changes));
		items.push_back(make_ui_command("Refresh &Git Status", [this] { refresh_git(); }, !_repos.empty()));
		return items;
	};

	// The file's Code Health and why, which jumps to its worst function
	_file_health_command = make_ui_command("Health", [this]
	{
		const auto item = active_item();
		if (!item || !_latest_explore_model) return;
		std::string norm = item->path.str();
		std::ranges::replace(norm, '\\', '/');
		if (const auto it = _latest_explore_model->path_to_file.find(norm);
		    it != _latest_explore_model->path_to_file.end())
		{
			const auto& f = _latest_explore_model->files[it->second];
			if (f.worst_fn_line > 0) open_location(f.path, static_cast<int>(f.worst_fn_line) - 1, 0);
			else
			{
				if (!_explore_shown) record_location();
				_explore_focus_file = f.path;
				make_explore_view();
				_explore_view->set_lens(explore::lens::dependencies);
				_explore_view->set_dep_scope(explore::dep_scope::active_file);
				show_explore(true);
			}
		}
	});
	_file_health_command->tooltip_text = "The file's Code Health \xE2\x80\x94 click to go to its most complex function";

	// The caret's place, which opens Go to Line
	_cursor_command = make_ui_command("Ln 1, Col 1", [this] { open_address(nullptr, ":"); });
	_cursor_command->tooltip_text = "Go to Line (Ctrl+G)";

	// The two modes, side by side at the bar's end where they never move, the one in use checked: navigating, the
	// code's names are links and Markdown and CSV read as they render; editing, the text changes
	_navigate_command = make_ui_command("Navigate", [this]
	{
		if (!navigating()) set_navigating(true);
	});
	_navigate_command->icon = icon_index::navigate;
	_navigate_command->toolbar_text = "Navigate";
	_navigate_command->checkable = true;
	_navigate_command->tooltip_text = "Navigate: a name that leads somewhere is a link a click follows, Markdown and "
									  "CSV read as they render, and the text does not change (Ctrl+Shift+E switches)";
	_edit_command = make_ui_command("Edit", [this]
	{
		if (navigating()) set_navigating(false);
	});
	_edit_command->icon = icon_index::edit;
	_edit_command->toolbar_text = "Edit";
	_edit_command->checkable = true;
	_edit_command->tooltip_text = "Edit: the text, Markdown and CSV included, changes as you type "
								  "(Ctrl+Shift+E switches)";

	// The editor's options, each shown only where it means something: Word Wrap in the code view, the file's
	// changes where it has some, and the zoom once it is not 100%
	_wrap_command = make_ui_command("Wrap", [this] { toggle_word_wrap(); });
	_wrap_command->icon = icon_index::word_wrap;
	_wrap_command->toolbar_text = "Wrap";
	_wrap_command->checkable = true;
	_wrap_command->tooltip_text = "Toggle Word Wrap (Alt+Z)";

	_diff_toggle_command = make_ui_command("Changes", [this]
	{
		record_location();
		if (_changes_shown) close_changes();
		else if (const auto item = active_item()) show_changes(item);
	});
	_diff_toggle_command->icon = icon_index::changes;
	_diff_toggle_command->toolbar_text = "Changes";
	_diff_toggle_command->checkable = true;
	_diff_toggle_command->tooltip_text = "The file's changes since the checkpoint, side by side; again for the text "
										 "(Ctrl+K Ctrl+D)";

	_zoom_command = make_ui_command("100%");
	_zoom_command->toolbar_text = "100%";
	_zoom_command->tooltip_text = "The editor's zoom; Ctrl++ and Ctrl+- change it";
	_zoom_command->visible = false;
	_zoom_command->menu = [this]
	{
		return std::vector<ui::command_ptr>{
			command_menu_item(command_id::view_zoom_in),
			command_menu_item(command_id::view_zoom_out),
			command_menu_item(command_id::view_zoom_reset),
		};
	};

	const ui::toolbar_styles plain;
	_repository_bar = ui::make_toolbar(plain, {_repository_command});
	_file_health_bar = ui::make_toolbar(plain, {_file_health_command});
	_mode_bar = ui::make_toolbar(plain, {_navigate_command, _edit_command});
	_cursor_bar = ui::make_toolbar(plain, {_cursor_command});
	_view_options_bar = ui::make_toolbar(plain, {_wrap_command, _diff_toggle_command, _zoom_command});
	_status_bar = std::make_unique<ui::status_bar>();
	sync_status_bar_layout(true);
}

// The status bar reports: in Explore, what the lens's hover says, Explore's own header holding its options. Otherwise
// what the document is, then what can be done with it, the mode last, at the end, where it stays put
void app_state::sync_status_bar_layout(const bool force)
{
	if (!_status_bar) return;
	const bool exp = _explore_shown && _explore_view != nullptr;
	if (!force && exp == _status_bar_explore_mode) return;
	_status_bar_explore_mode = exp;
	if (!exp)
	{
		_status_bar->leading({{_repository_bar.get()}});
		_status_bar->trailing({{_file_health_bar.get(), 0, true},
		                       {_cursor_bar.get(), 0, true},
		                       {_view_options_bar.get(), 0, true},
		                       {_mode_bar.get()}});
	}
	else
	{
		_status_bar->leading({{_repository_bar.get()}});
		_status_bar->trailing({});
	}
	if (_frame) _frame->layout();
}

std::vector<ui::command_ptr> app_state::build_folder_menu()
{
	std::vector<ui::command_ptr> items{command_menu_item(command_id::file_open_folder)};
	auto recent = recent_folder_items(max_recent_root_folders);
	if (!recent.empty()) items.push_back(make_ui_separator());
	items.insert(items.end(), recent.begin(), recent.end());

	const auto root = root_item();
	if (root && !root->path.is_empty())
	{
		items.push_back(make_ui_separator());
		auto reveal = make_ui_command(std::string(reveal_menu_text()), [root] { reveal_item(root); });
		reveal->icon = icon_index::reveal;
		items.push_back(std::move(reveal));
		auto copy = make_ui_command("Copy &Path", [this, root] { copy_item_path(root, false); });
		copy->icon = icon_index::copy_path;
		items.push_back(std::move(copy));
		items.push_back(command_menu_item(command_id::view_refresh_folder));
	}
	return items;
}

std::vector<ui::command_ptr> app_state::main_menu()
{
	return build_menu();
}

void app_state::open_main_menu()
{
	if (_menu_bar && _menu_bar->open_menu(_menu_command)) return;

	// Before the bar is laid out, from the window's top right corner
	core::recti bounds;
	if (_frame)
	{
		const auto corner = _frame->client_to_screen({_frame->client_extent().cx, 0});
		bounds = {corner.x - 1, corner.y, corner.x, corner.y + 1};
	}
	track_menu(window(), bounds, main_menu());
}

void app_state::set_full_screen(const bool full)
{
	if (_full_screen == full) return;
	_full_screen = full;
	if (_frame) _frame->full_screen(full);
	update_bars();
}

void app_state::update_bars()
{
	auto resized = false;

	if (_folder_command)
	{
		const auto root = root_item();
		const auto open = root && !root->path.is_empty();
		auto text = !open ? std::string("Open Folder") : std::string(root->path.name().sv());
		if (text.empty()) text = root->path.str();
		_folder_command->text = text;
		// Icon-only button in the Title Bar beside Back/Forward; tooltip names the current folder.
		_folder_command->tooltip_text =
			open ? std::format("{}\nOpen another folder or switch recent workspaces", root->path.str())
			     : std::string("Open a folder to work in");
	}

	if (_repository_command)
	{
		const auto* target = target_repository();
		auto text = target           ? target->name
		            : _repos.empty() ? std::string("No repository")
		                             : std::format("{} repositories", _repos.size());
		if (target)
			if (const auto status = workspace::describe_status(*target); !status.empty()) text += "  " + status;
		_repository_command->text = text;
		if (std::exchange(_repository_command->toolbar_text, std::move(text)) != _repository_command->text)
		{
			if (_repository_bar) _repository_bar->update_button_state(true, true);
			resized = true;
		}
	}

	sync_sidebar_nav();
	sync_status_bar_layout();
	resized |= refresh_bar_states(false);
	update_status();
	if (resized && _frame) _frame->layout();
}

bool app_state::refresh_bar_states(const bool relayout)
{
	auto changed = false;
	auto resized = false;

	for (const auto& command : _bar_commands)
	{
		const auto* def = get_commands().find(command->id);
		if (!def) continue;

		const auto enable = !def->is_enabled || def->is_enabled();
		const auto checked = def->is_checked && def->is_checked();
		if (enable == command->enable && checked == command->checked) continue;

		ui::update_command(*command);
		changed = true;
	}

	// View-specific Code status bar items: active file health, cursor position, wrap, diff toggle, zoom.
	if (!_explore_shown)
	{
		if (_file_health_command)
		{
			std::string htext;
			std::string htip = "Active file Code Health";
			const auto item = active_item();
			if (item && !item->is_folder && _latest_explore_model)
			{
				std::string norm = item->path.str();
				std::ranges::replace(norm, '\\', '/');
				if (const auto it = _latest_explore_model->path_to_file.find(norm);
				    it != _latest_explore_model->path_to_file.end())
				{
					const auto& f = _latest_explore_model->files[it->second];
					if (code::is_code_category(f.cat))
					{
						// The score with its biggest reason, so the colour is never all there is to go on
						const auto why = explore::compute_health_breakdown(f);
						std::string reason;
						float biggest = 0.25f;
						const auto consider = [&](const float penalty, std::string text)
						{
							if (penalty > biggest)
							{
								biggest = penalty;
								reason = std::move(text);
							}
						};
						consider(why.complexity, std::format("cx {} {}", f.max_complexity, f.worst_fn_name));
						consider(why.nesting, std::format("nesting {}", f.max_nesting));
						consider(why.size, code::format_bytes(f.bytes));
						consider(why.coupling, std::format("{} imports", f.out_degree));
						consider(why.cycle, "in a cycle");
						consider(why.duplication, std::format("{} duplicate blocks", f.duplicate_blocks));
						htext = reason.empty() ? std::format("Health {:.1f}", f.health_score)
						                       : std::format("Health {:.1f} \xC2\xB7 {}", f.health_score, reason);
						htip = !f.worst_fn_name.empty()
						           ? std::format("{} \xC2\xB7 worst: {} (cx {}, L{}) \xE2\x80\x94 click to go there",
						                         f.rel_path, f.worst_fn_name, f.max_complexity, f.worst_fn_line)
						           : std::format("{} \xC2\xB7 Health {:.1f}/10 \xE2\x80\x94 click for its dependencies",
						                         f.rel_path, f.health_score);
						if (f.in_review && f.complexity_delta != 0)
							htip += std::format("\nComplexity {:+} since {}", f.complexity_delta,
							                    _checkpoint ? "the checkpoint" : "HEAD");
					}
				}
			}
			_file_health_command->tooltip_text = std::move(htip);
			if (_file_health_command->toolbar_text != htext)
			{
				_file_health_command->toolbar_text = htext;
				_file_health_command->text = htext.empty() ? std::string("Health") : htext;
				resized = true;
			}
		}

		// A bar item shows only where it means something, rather than dimmed where it does not
		const auto show = [&](const ui::command_ptr& command, const bool shown)
		{
			if (!command || command->visible == shown) return;
			command->visible = shown;
			resized = true;
		};
		// With nothing open, the blank document has no caret worth reporting and no lines to wrap until it is typed in
		const bool nothing_open = !_active_item || (_active_item->path.is_empty() &&
		                                            !(_active_item->doc && _active_item->doc->is_modified()));
		const bool code_view = is_edit_text(get_mode()) && !_changes_shown && !nothing_open;

		if (_cursor_command)
		{
			std::string ctext;
			if (const auto& d = doc(); d && code_view)
			{
				const auto pos = d->cursor_pos();
				ctext = std::format("Ln {}, Col {}", pos.y + 1, pos.x + 1);
			}
			show(_cursor_command, !ctext.empty());
			if (_cursor_command->toolbar_text != ctext)
			{
				_cursor_command->toolbar_text = ctext;
				_cursor_command->text = ctext.empty() ? std::string("Line") : ctext;
				resized = true;
			}
		}

		if (_wrap_command)
		{
			show(_wrap_command, code_view);
			if (_wrap_command->checked != _word_wrap)
			{
				_wrap_command->checked = _word_wrap;
				changed = true;
			}
		}

		// Navigate and Edit are the window's two modes, chosen for whatever the document is
		for (auto* const mode : {&_navigate_command, &_edit_command})
		{
			if (!*mode) continue;
			const bool on = (mode == &_navigate_command) == _navigating;
			if ((*mode)->checked != on)
			{
				(*mode)->checked = on;
				changed = true;
			}
		}

		if (_diff_toggle_command)
		{
			const auto item = active_item();
			bool dirty = false;
			if (item && shows_changes_of(item))
			{
				if (const int ri = workspace::repository_of(_repos, item->path); ri >= 0)
				{
					const auto& r = _repos[static_cast<size_t>(ri)];
					if (r.status_known)
					{
						auto rel = item->path.str().substr(r.path.str().size());
						std::ranges::replace(rel, '\\', '/');
						while (!rel.empty() && rel.front() == '/') rel.erase(0, 1);
						dirty = std::ranges::any_of(r.status.files,
						                            [&](const auto& f) { return core::icmp(f.path, rel) == 0; });
					}
				}
			}
			show(_diff_toggle_command, _changes_shown || dirty);
			if (_diff_toggle_command->checked != _changes_shown)
			{
				_diff_toggle_command->checked = _changes_shown;
				changed = true;
			}
		}

		if (_zoom_command)
		{
			const auto pct = zoom_percent();
			const auto ztext = std::format("{}%", pct);
			show(_zoom_command, pct != 100);
			if (_zoom_command->toolbar_text != ztext)
			{
				_zoom_command->toolbar_text = ztext;
				_zoom_command->text = ztext;
				resized = true;
			}
		}
	}

	if (_review_command)
	{
		int unreviewed = 0;
		if (_review)
			for (const auto& f : _review->files)
				if (!is_file_reviewed(f.path)) ++unreviewed;
		const auto text = unreviewed > 0 ? std::format("Review {}", unreviewed) : std::string{};
		if (_review_command->toolbar_text != text)
		{
			_review_command->toolbar_text = text;
			_review_command->tooltip_text =
				unreviewed > 0
					? std::format("{} files changed since the checkpoint are left to review (Ctrl+Shift+G)", unreviewed)
					: std::string("Nothing left to review (Ctrl+Shift+G)");
			resized = true;
		}
	}

	resized |= ui::update_caption_commands(_caption_commands, window());

	if (changed || resized)
		for (auto* const bar : {_history_bar.get(), _history_compact.get(), _actions_bar.get(), _actions_compact.get(),
		                        _caption_bar.get(), _repository_bar.get(), _file_health_bar.get(), _mode_bar.get(),
		                        _cursor_bar.get(), _view_options_bar.get()})
			if (bar) bar->update_button_state(resized, resized);

	if (resized && relayout && _frame) _frame->layout();
	return resized;
}

void app_state::update_status()
{
	if (!_status_bar) return;

	if (_explore_shown && _explore_view)
	{
		_status_bar->text(_explore_view->status_text());
		_status_bar->progress(std::nullopt);
	}
	else
	{
		// What the application has to say - a match found, where a jump went, why something cannot be done - or,
		// while the pointer rests on a link, where a click goes
		_status_bar->text(_hover_text.empty() ? _message_bar_text : _hover_text);
		_status_bar->progress(std::nullopt);
	}

	if (_frame) _frame->invalidate(_status_bar->bounds);
}

std::string app_state::active_symbol_at_caret() const
{
	if (!_cpp_index || _explore_shown || _changes_shown) return {};
	const auto item = active_item();
	const auto& d = doc();
	if (!item || item->is_folder || !d || d->empty()) return {};
	const auto fid = _cpp_index->find_file(item->path.str());
	if (fid == 0) return {};

	const uint32_t line = static_cast<uint32_t>(std::max(0, d->cursor_pos().y));
	const auto syms = _cpp_index->in_file(fid);
	const cpp::symbol* best = nullptr;
	uint32_t best_span = std::numeric_limits<uint32_t>::max();
	for (const auto& s : syms)
	{
		if (s.line <= line && s.end_line >= line && s.end_line > s.line)
		{
			const uint32_t span = s.end_line - s.line;
			if (span < best_span)
			{
				best_span = span;
				best = &s;
			}
		}
	}
	if (!best) return {};
	return std::string(_cpp_index->name_of(*best));
}

void app_state::update_breadcrumbs()
{
	if (!_breadcrumbs) return;

	std::vector<ui::breadcrumbs::crumb> crumbs;
	_crumb_paths.clear();
	_crumb_explore_nodes.clear();
	_crumb_has_symbol = false;

	const auto root = root_item() ? root_item()->path : core::file_path{};

	// In Explore mode, the Navigation Address Bar reflects the Explore lens and zoomed folder path!
	if (_explore_shown && _explore_view)
	{
		const std::string root_lbl =
			root.is_empty() ? std::string("Workspace")
			                : (root.name().sv().empty() ? root.str() : std::string(root.name().sv()));
		crumbs.push_back({root_lbl});
		_crumb_paths.push_back(root);
		_crumb_explore_nodes.push_back(0); // clicking root zooms to workspace root

		const auto lens = _explore_view->active_lens();
		const char* lens_name = lens == explore::lens::changes        ? "Changes"
		                        : lens == explore::lens::dependencies ? "Dependencies"
		                        : lens == explore::lens::hotspots     ? "Hotspots"
		                        : lens == explore::lens::trends       ? "Trends"
		                                                              : "Map";
		crumbs.push_back({std::format("Explore · {}", lens_name)});
		_crumb_paths.push_back(root);
		_crumb_explore_nodes.push_back(-2); // lens switcher

		for (const auto& [name, node_idx] : _explore_view->zoom_crumbs())
		{
			crumbs.push_back({name});
			_crumb_paths.push_back(root);
			_crumb_explore_nodes.push_back(static_cast<int32_t>(node_idx));
		}
		if (lens == explore::lens::dependencies && _explore_view->active_dep_scope() == explore::dep_scope::active_file)
		{
			const auto& focus = !_explore_focus_file.is_empty()
			                        ? _explore_focus_file
			                        : (active_item() ? active_item()->path : core::file_path{});
			if (!focus.is_empty())
			{
				crumbs.push_back({std::string(focus.name().sv())});
				_crumb_paths.push_back(focus);
				_crumb_explore_nodes.push_back(-1);
			}
		}

		_breadcrumbs->crumbs(std::move(crumbs));
		return;
	}

	const auto item = active_item();
	const auto path = item && !item->path.is_empty() ? item->path : core::file_path{};

	const auto add_parts = [&](core::file_path folder, const std::string_view relative)
	{
		size_t start = 0;
		while (start < relative.size())
		{
			auto end = relative.find_first_of("\\/", start);
			if (end == std::string_view::npos) end = relative.size();
			const auto part = relative.substr(start, end - start);
			if (!part.empty())
			{
				folder = folder.is_empty() ? core::file_path{part} : core::folder_path{folder.str()}.combine_file(part);
				crumbs.push_back({std::string(part)});
				_crumb_paths.push_back(folder);
				_crumb_explore_nodes.push_back(-1);
			}
			start = end + 1;
		}
	};

	if (!root.is_empty() && (path.is_empty() || workspace::contains(root, path)))
	{
		crumbs.push_back({root.name().sv().empty() ? root.str() : std::string(root.name().sv())});
		_crumb_paths.push_back(root);
		_crumb_explore_nodes.push_back(-1);
		if (!path.is_empty() && path != root) add_parts(root, std::string_view(path.str()).substr(root.str().size()));
	}
	else if (!path.is_empty())
	{
		const auto text = path.str();
		const auto first = text.find_first_of("\\/");
		const auto top = first == std::string::npos ? text : text.substr(0, first + 1);
		crumbs.push_back({core::is_path_sep(top.back()) ? top.substr(0, top.size() - 1) : top});
		_crumb_paths.push_back(core::file_path{top});
		_crumb_explore_nodes.push_back(-1);
		if (first != std::string::npos) add_parts(core::file_path{top}, std::string_view(text).substr(first + 1));
	}

	// Append active symbol crumb in Code view so the Address Bar reflects full symbol-level navigation!
	_last_crumb_symbol = active_symbol_at_caret();
	if (!_last_crumb_symbol.empty() && item && !item->is_folder)
	{
		crumbs.push_back({_last_crumb_symbol});
		_crumb_paths.push_back(item->path);
		_crumb_explore_nodes.push_back(-1);
		_crumb_has_symbol = true;
	}

	_breadcrumbs->crumbs(std::move(crumbs));
}

void app_state::breadcrumb_pressed(const size_t index)
{
	if (index >= _crumb_paths.size()) return;

	// Explore breadcrumb navigation: zoom directly to ancestor node, or cycle/open quick-open.
	if (_explore_shown && _explore_view && index < _crumb_explore_nodes.size())
	{
		const int32_t node = _crumb_explore_nodes[index];
		if (node >= 0)
		{
			if (static_cast<uint32_t>(node) != _explore_view->zoom_node()) record_location();
			_explore_view->zoom_to_node(static_cast<uint32_t>(node));
			return;
		}
		if (node == -2)
		{
			const auto next = static_cast<explore::lens>((static_cast<int>(_explore_view->active_lens()) + 1) % 4);
			_explore_view->set_lens(next);
			return;
		}
	}

	const auto& path = _crumb_paths[index];
	const auto item = active_item();

	// Clicking either the document crumb or the live symbol crumb opens '@' symbol outline!
	if ((_crumb_has_symbol && index + 1 == _crumb_paths.size()) || (item && !item->is_folder && path == item->path))
		open_address(nullptr, "@");
	else open_address(quick_open::folder_pick(*this, path), {});
}

bool app_state::address_has_focus() const
{
	return _focus == view_focus::address && _address && _address->active();
}

void app_state::open_address(const ui::completion_provider_ptr& provider, const std::string_view text)
{
	if (!_address) return;

	if (!_address->active()) _address_return = _focus == view_focus::address ? view_focus::text : _focus;

	if (_title_bar && _title_bar->address() != _address->edit())
	{
		_title_bar->address(_address->edit());
		if (_frame) _frame->layout();
	}

	_focus = view_focus::address;
	_address->begin(provider ? provider : _quick_open, text, false);
}

void app_state::address_ended(const ui::completion_box::end_reason reason)
{
	// After the key that ended it is handled, the edit leaves the bar, unless what was chosen opened the box again
	_executor.foreground(_scope.guard([this, reason, back = _address_return]
	{
		if (_address && _address->active()) return;

		if (_title_bar && _title_bar->address() != _breadcrumbs.get())
		{
			_title_bar->address(_breadcrumbs.get());
			if (_frame) _frame->layout();
		}

		if (reason != ui::completion_box::end_reason::focus_lost && _focus == view_focus::address) set_focus(back);
	}));
}

bool app_state::dispatch_key(const platform::key key, const platform::key_state keys)
{
	// The table's chords first, then its accelerators; a disabled command leaves its key to the control with the
	// keyboard, as a disabled menu item does
	return get_commands().set().key(key, keys);
}

bool app_state::key_down(const platform::key key, const platform::key_state keys)
{
	if (_frame)
	{
		auto* const focused = _frame->focused_control();
		if (focused == _doc_view.get()) _focus = view_focus::text;
		else if (_diff_view && focused == _diff_view.get()) _focus = view_focus::diff;
		else if (focused == _files_view.get() || focused == _search_view.get() || focused == _changes_view.get())
			_focus = view_focus::list;
		else if (_address && focused == _address->edit()) _focus = view_focus::address;
		_last_focus = _focus;
	}

	return dispatch_key(key, keys);
}

void app_state::on_window_layout(render::measure_context& mc, const core::sizei extent, bool)
{
	if (_root_element) _root_element->layout(mc, core::recti(extent));
	if (_address) _address->layout_changed();
}

void app_state::tick()
{
	_tooltips.tick();

	if (_status_bar && _status_bar->animating() && _frame) _frame->invalidate(_status_bar->text_bounds());
}

void app_state::system_event(const platform::os_event_type event)
{
	if (event != platform::os_event_type::graphics_device_lost) return;
	if (_doc_view) _doc_view->dispatch_event({ui::element_event_type::free_graphics_resources, {}});
	if (_frame) _frame->invalidate();
}

void app_state::activate(const bool is_active)
{
	if (!is_active)
	{
		_tooltips.hide();
		// A chord begun here is not finished in another application
		get_commands().set().cancel();
		// The popup is a window of its own, which is not left over another application
		if (_address && _address->active()) _address->focus_changed(false);
		return;
	}

	// Coming back from a terminal or another editor is when git's answer may have changed; and the open documents are
	// compared with their files, in case the watcher missed what happened - on a network share, or past its limits
	if (core::now_ms() - _git_refreshed_ms > 5000) refresh_git();
	check_open_documents();
	update_bars();
}

bool app_state::is_caption_area(const core::pointi loc) const
{
	return _title_bar && _title_bar->is_caption_area(loc);
}

void app_state::command_hover(const ui::command_ptr& c, const core::recti window_bounds)
{
	_tooltips.hover(window(), c, window_bounds);
}

bool app_state::on_event(const ui::frame_event& event)
{
	return ui::dispatch(event, [this](const ui::tick_event&) { tick(); }, [this](const ui::activate_event& e)
	{ activate(e.is_active); }, [this](const ui::command_hover_event& e) { command_hover(e.command, e.window_bounds); },
	                    [this](const ui::destroy_event&) { on_window_destroy(); },
	                    [this](const ui::focus_changed_event& e) { focus_changed(e.has_focus, e.child); },
	                    [this](const ui::key_event& e) -> bool { return key_down(e.key, e.keys); });
}

void app_state::show_folder_in_files(const core::file_path& path)
{
	const auto found = find_item_recursively(root_item(), path);
	if (!found || !_files_view) return;
	if (_changes_panel) set_changes_panel(false);
	if (is_search(get_mode())) set_mode(with_search(get_mode(), false));
	_files_view->populate();
	_files_view->select_index_item(found);
	set_focus(view_focus::list);
}
