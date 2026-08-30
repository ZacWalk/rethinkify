// app_bars.cpp — The window's bars, as Diffractor, ImageWalker and Potato arrange theirs: the title bar - the name,
// the history, the address box centred in it, and dd's actions beside the main menu, "..." - over the panes, and
// the status bar under them, with the repository dd runs in, its configuration and
// what dd is doing. The address box shows breadcrumbs of where the document is until it is typed in. And the one
// accelerator dispatcher, which runs the command table's keys, chords included, through its command set.

#include "pch.h"

#include "app_state.h"
#include "view_list_files.h"
#include "view_list_search.h"
#include "view_output.h"

namespace
{
	// The title bar over the panes and the status bar under them
	class dde_root_element final : public ui::element
	{
		ui::element_ptr _title;
		ui::element_ptr _content;
		ui::element_ptr _status;

	public:
		dde_root_element(ui::element_ptr title, ui::element_ptr content, ui::element_ptr status) :
			ui::element(ui::element_options{}), _title(std::move(title)), _content(std::move(content)),
			_status(std::move(status))
		{
			padding = {0, 0};
		}

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			core::sizei result;
			for (const auto& e : {_title, _content, _status})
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
			const auto title = _title ? std::min(b.height(), _title->measure(mc, b.width()).cy) : 0;
			const auto status = _status ? std::min(b.height() - title, _status->measure(mc, b.width()).cy) : 0;
			if (_title) _title->layout(mc, {b.left, b.top, b.right, b.top + title});
			if (_content) _content->layout(mc, {b.left, b.top + title, b.right, b.bottom - status});
			if (_status) _status->layout(mc, {b.left, b.bottom - status, b.right, b.bottom});
		}

		void render(render::draw_context& dc, const core::pointi offset) const override
		{
			for (const auto& e : {_content, _title, _status})
				if (e) e->render(dc, offset);
		}

		// The order Tab visits their controls in: the title bar's, the panes', the status bar's
		void visit_children(const std::function<void(const ui::element_ptr&)>& visit) const override
		{
			for (const auto& e : {_title, _content, _status})
				if (e) visit(e);
		}
	};

	// Ninja's "12/345" as how far a build has got; nothing where it says nothing
	std::optional<double> progress_fraction(const std::string_view progress)
	{
		const auto slash = progress.find('/');
		if (slash == std::string_view::npos) return std::nullopt;
		auto done = 0;
		auto total = 0;
		std::from_chars(progress.data(), progress.data() + slash, done);
		std::from_chars(progress.data() + slash + 1, progress.data() + progress.size(), total);
		if (total <= 0) return std::nullopt;
		return std::clamp(static_cast<double>(done) / total, 0.0, 1.0);
	}
}

void app_state::build_window_content()
{
	_output_element = std::make_shared<ui::split_element>(std::static_pointer_cast<ui::element>(_doc_view),
	                                                      std::static_pointer_cast<ui::element>(_output_view),
	                                                      ui::split_element::orientation::vertical,
	                                                      _output_splitter._ratio, &_styles);
	_panel_element = std::make_shared<ui::split_element>(std::static_pointer_cast<ui::element>(_files_view),
	                                                     _output_visible
	                                                         ? std::static_pointer_cast<ui::element>(_output_element)
	                                                         : std::static_pointer_cast<ui::element>(_doc_view),
	                                                     ui::split_element::orientation::vertical,
	                                                     _panel_splitter._ratio, &_styles);
	// The divider beside the files or the search results is their scrollbar, as Diffractor's beside its lists
	_panel_element->bar_scrolls_first(true);
	_content_element = std::static_pointer_cast<ui::element>(_panel_element);
	create_bars();
	_root_element = std::make_shared<dde_root_element>(_title_bar, _content_element, _status_bar);
	update_breadcrumbs();
	update_bars();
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
	const auto back = bar_command(command_id::nav_back, icon_index::back);
	const auto forward = bar_command(command_id::nav_forward, icon_index::forward);
	const auto build = bar_command(command_id::dd_build, icon_index::build);
	const auto test = bar_command(command_id::dd_test, icon_index::test);
	const auto run = bar_command(command_id::dd_run, icon_index::run);
	const auto stop = bar_command(command_id::dd_stop, icon_index::stop);
	const auto output = bar_command(command_id::view_toggle_output, icon_index::output);

	// Settings and more: the main menu, behind "...", as Chrome's and Edge's
	_menu_command = make_ui_command("Settings and More");
	_menu_command->icon = icon_index::more;
	_menu_command->tooltip_text = "Settings and more (Alt+F)";
	_menu_command->menu = [this]
	{
		return main_menu();
	};

	ui::toolbar_styles navigation;
	navigation.button_extent = {30, 40};
	_history_bar = ui::make_toolbar(navigation, {back, forward});
	_history_compact = ui::make_toolbar(navigation, {back});
	_actions_bar = ui::make_toolbar(navigation, {build, test, run, stop, nullptr, output});
	// Short of room, dd's buttons give way: the menu holds them
	_actions_compact = ui::make_toolbar(navigation, {});

	ui::toolbar_styles caption;
	caption.button_extent = {40, 40};
	_caption_commands = ui::make_caption_commands(_frame, [this]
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
	parts.leading = _history_bar;
	parts.leading_compact = _history_compact;
	parts.trailing = _actions_bar;
	parts.trailing_compact = _actions_compact;
	parts.menu = _menu_bar;
	parts.caption = _caption_bar;
	_title_bar = std::make_shared<ui::title_bar>(parts);
	_title_bar->name(icon_index::none, g_app_name);
	_title_bar->logo(platform::load_app_icon());
	_title_bar->address(_address && _address->active() ? ui::control_ptr(_address->edit())
	                                                   : ui::control_ptr(_breadcrumbs));

	// The status bar: the repository dd runs in, with its branch and changes, and the configuration dd builds
	_repository_command = make_ui_command("Repository");
	_repository_command->icon = icon_index::branch;
	_repository_command->tooltip_text = "The repository dd commands run in, its branch and its changes";
	_repository_command->menu = [this]
	{
		std::vector<ui::command_ptr> items;
		const auto* target = target_repository();
		for (const auto& r : _repos)
		{
			const auto status = workspace::describe_status(r);
			auto text = ui::escape_mnemonic(r.name);
			if (!status.empty()) text += " \xE2\x80\x94 " + status;
			auto item = make_ui_command(text, [this, path = r.path] { choose_repository(path); });
			item->checkable = true;
			item->checked = target == &r;
			items.push_back(std::move(item));
		}
		if (items.empty()) items.push_back(make_ui_command("(No repository in this folder)", {}, false));
		if (_repos.size() > 1)
		{
			items.push_back(make_ui_separator());
			auto follow = make_ui_command("&Follow the Document", [this] { choose_repository({}); });
			follow->checkable = true;
			follow->checked = _dd_pick.is_empty();
			items.push_back(std::move(follow));
		}
		items.push_back(make_ui_separator());
		items.push_back(make_ui_command("Refresh &Git Status", [this] { refresh_git(); }, !_repos.empty()));
		return items;
	};

	_configuration_command = make_ui_command("Debug");
	_configuration_command->tooltip_text = "The configuration dd builds and cleans";
	_configuration_command->menu = [this]
	{
		return std::vector<ui::command_ptr>{command_menu_item(command_id::dd_config_debug),
		                                    command_menu_item(command_id::dd_config_release),
		                                    command_menu_item(command_id::dd_config_both)};
	};

	const ui::toolbar_styles plain;
	// First, the folder dde works on: its name, and a menu to open another
	_folder_command = make_ui_command("Open Folder");
	_folder_command->icon = icon_index::open_folder;
	_folder_command->tooltip_text = "Open a folder to work in";
	_folder_command->menu = [this]
	{
		return build_folder_menu();
	};
	_folder_bar = ui::make_toolbar(plain, {_folder_command});
	_repository_bar = ui::make_toolbar(plain, {_repository_command});
	_configuration_bar = ui::make_toolbar(plain, {_configuration_command});
	_status_bar = std::make_shared<ui::status_bar>();
	_status_bar->leading({{_folder_bar}, {_repository_bar}});
	_status_bar->trailing({{_configuration_bar}});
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
		auto reveal = make_ui_command(std::string(reveal_menu_text), [root] { reveal_item(root); });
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
	track_menu(_frame, bounds, main_menu());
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
		// A drive's root has no name of its own, so it shows as its path
		auto text = !open ? std::string("Open Folder") : std::string(root->path.name().sv());
		if (text.empty()) text = root->path.str();
		_folder_command->text = text;
		_folder_command->tooltip_text =
			open ? std::format("{}\nThe folder dde works in: open another, or one opened before", root->path.str())
			     : std::string("Open a folder to work in");
		if (std::exchange(_folder_command->toolbar_text, text) != text)
		{
			if (_folder_bar) _folder_bar->update_button_state(true, true);
			resized = true;
		}
	}

	if (_repository_command)
	{
		const auto* target = target_repository();
		auto text = target           ? target->name
		            : _repos.empty() ? std::string("No repository")
		                             : std::string("No repository chosen");
		if (target)
			if (const auto status = workspace::describe_status(*target); !status.empty()) text += "  " + status;
		_repository_command->text = text;
		if (std::exchange(_repository_command->toolbar_text, std::move(text)) != _repository_command->text)
		{
			// The button is measured for its text, so new text is a new size
			if (_repository_bar) _repository_bar->update_button_state(true, true);
			resized = true;
		}
	}

	resized |= refresh_bar_states(false);
	update_status();
	if (resized && _frame) _frame->layout();
}

bool app_state::refresh_bar_states(const bool relayout)
{
	auto changed = false;
	auto resized = false;

	// The buttons' states are the table's, and a dimmed button says why. The table's predicates are asked first, so a
	// button is brought up to date - and why it is dimmed worked out - only as it changes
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

	if (_configuration_command)
	{
		const std::string_view text = _dd_config == "both"      ? "Debug and Release"
		                              : _dd_config == "release" ? "Release"
		                                                        : "Debug";
		if (_configuration_command->toolbar_text != text)
		{
			_configuration_command->toolbar_text = text;
			resized = true;
		}
		if (_configuration_command->enable != dd_available())
		{
			_configuration_command->enable = dd_available();
			changed = true;
		}
	}

	resized |= ui::update_caption_commands(_caption_commands, _frame);

	if (changed || resized)
		for (const auto& bar : {_history_bar, _history_compact, _actions_bar, _actions_compact, _caption_bar,
		                        _folder_bar, _repository_bar, _configuration_bar})
			if (bar) bar->update_button_state(resized, resized);

	if (resized && relayout && _frame) _frame->layout();
	return resized;
}

void app_state::update_status()
{
	if (!_status_bar) return;

	if (tools_busy())
	{
		const auto progress = _tools->progress();
		_status_bar->text(progress.empty() ? _status_text : std::format("{}  {}", _status_text, progress));
		const auto fraction = progress_fraction(progress);
		_status_bar->progress(fraction ? fraction : std::optional<double>(-1.0));
	}
	else
	{
		_status_bar->text(_status_text);
		_status_bar->progress(std::nullopt);
	}

	if (_frame) _frame->invalidate(_status_bar->bounds);
}

void app_state::update_breadcrumbs()
{
	if (!_breadcrumbs) return;

	std::vector<ui::breadcrumbs::crumb> crumbs;
	_crumb_paths.clear();

	const auto root = root_item() ? root_item()->path : core::file_path{};
	const auto item = active_item();
	const auto path = item && !item->path.is_empty() ? item->path : core::file_path{};

	// The parts of a path from a folder down, each with the folder or file it names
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
			}
			start = end + 1;
		}
	};

	if (!root.is_empty() && (path.is_empty() || workspace::contains(root, path)))
	{
		// A drive's root has no name of its own
		crumbs.push_back({root.name().sv().empty() ? root.str() : std::string(root.name().sv())});
		_crumb_paths.push_back(root);
		if (!path.is_empty() && path != root) add_parts(root, std::string_view(path.str()).substr(root.str().size()));
	}
	else if (!path.is_empty())
	{
		// A document outside the folder: its own path from the top
		const auto text = path.str();
		const auto first = text.find_first_of("\\/");
		const auto top = first == std::string::npos ? text : text.substr(0, first + 1);
		crumbs.push_back({core::is_path_sep(top.back()) ? top.substr(0, top.size() - 1) : top});
		_crumb_paths.push_back(core::file_path{top});
		if (first != std::string::npos) add_parts(core::file_path{top}, std::string_view(text).substr(first + 1));
	}

	_breadcrumbs->crumbs(std::move(crumbs));
}

void app_state::breadcrumb_pressed(const size_t index)
{
	if (index >= _crumb_paths.size()) return;

	const auto& path = _crumb_paths[index];
	const auto item = active_item();

	// The document's own part lists what is in it; a folder's lists what the folder holds
	if (item && !item->is_folder && path == item->path) open_address(nullptr, "@");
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
	_executor.foreground([weak = weak_from_this(), reason, back = _address_return]
	{
		const auto self = weak.lock();
		if (!self || (self->_address && self->_address->active())) return;

		if (self->_title_bar && self->_title_bar->address() != self->_breadcrumbs)
		{
			self->_title_bar->address(self->_breadcrumbs);
			if (self->_frame) self->_frame->layout();
		}

		if (reason != ui::completion_box::end_reason::focus_lost && self->_focus == view_focus::address)
			self->set_focus(back);
	});
}

bool app_state::dispatch_key(const char32_t key, const platform::key_state keys)
{
	// The table's chords first, then its accelerators; a disabled command leaves its key to the control with the
	// keyboard, as a disabled menu item does
	return get_commands().set().key(key, keys);
}

bool app_state::key_down(const char32_t key, const platform::key_state keys)
{
	if (_frame)
	{
		const auto focused = _frame->focused_control();
		if (focused == std::static_pointer_cast<ui::control>(_doc_view)) _focus = view_focus::text;
		else if (_diff_view && focused == std::static_pointer_cast<ui::control>(_diff_view)) _focus = view_focus::diff;
		else if (focused == std::static_pointer_cast<ui::control>(_output_view)) _focus = view_focus::output;
		else if (focused == std::static_pointer_cast<ui::control>(_files_view) ||
		         focused == std::static_pointer_cast<ui::control>(_search_view))
			_focus = view_focus::list;
		else if (_address && focused == std::static_pointer_cast<ui::control>(_address->edit()))
			_focus = view_focus::address;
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

	// The pill slides while how far dd has got is unknown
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
	_tooltips.hover(_frame, c, window_bounds);
}
