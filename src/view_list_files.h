// view_list_files.h — Folder browser panel: tree navigation, expansion, rename and moving by drag and drop.
#pragma once

#include "commands.h"
#include "icons.h"
#include "sidebar_charts.h"
#include "view_list.h"
#include "libdesktop/ui/edit_model.h"
#include "libdesktop/ui/list_selection.h"

// Every row here stands for an index_item; the shared list carries it as opaque
// data, and this is the one place that says what it really is.
inline index_item_ptr src_of(const list_view_item_ptr& item)
{
	return item ? item->as<index_item>() : nullptr;
}

class file_list_view final : public list_view
{
	list_view_item_ptr _renaming_item;
	ui::text_edit_model _rename_input;

	// A press on a row, which a move of a few pixels makes a drag of the rows it is on - the selection, where it is on
	// that - onto a folder, which moves them there
	core::pointi _press;
	list_view_item_ptr _pressed;
	bool _dragging = false;
	// A row pressed is only selected: let go of where it was pressed, a file opens and a folder opens or closes, so a
	// drag neither opens the file it carries nor holds it open while it moves
	bool _open_on_release = false;
	index_item_ptr _drop_folder;
	ui::edge_scroll _edge;
	sidebar_overview _overview;
	code::sidebar_filter _filter;
	int _matched_filter_files = 0;

	static bool is_row_selected(const std::vector<list_view_item_ptr>& items, const list_view_item_ptr& row,
	                            const list_view* view)
	{
		const auto found = std::ranges::find(items, row);
		return found != items.end() && view->is_selected(static_cast<int>(found - items.begin()));
	}

	void begin_rename(const list_view_item_ptr& item)
	{
		if (!item || !src_of(item)) return;
		_renaming_item = item;
		_rename_input.text(src_of(item)->name);
		const auto dot = item->is_group ? std::string::npos : core::find_ext(_rename_input.text());
		// Select name without extension
		_rename_input.select(0, dot < _rename_input.text().size() ? dot : _rename_input.text().size());
		traits.typing = true;
		focus();
		item->text = _rename_input.text();
		_events.invalidate(invalid::files_layout);
	}
	void commit_rename()
	{
		if (!_renaming_item) return;
		const auto item = _renaming_item;
		const auto text = _rename_input.text();
		_renaming_item.reset();
		traits.typing = false;
		_events.invalidate(invalid::files_layout);
		if (!text.empty() && text != src_of(item)->name) _events.rename_item(src_of(item), text);
		else item->text = src_of(item)->name;
	}
	void cancel_rename()
	{
		if (_renaming_item && src_of(_renaming_item)) _renaming_item->text = src_of(_renaming_item)->name;
		_renaming_item.reset();
		traits.typing = false;
		_events.invalidate(invalid::files_layout);
	}

protected:
	std::vector<ui::command_ptr> context_commands(const core::pointi point) override
	{
		// The row clicked is selected, and the list takes the keyboard, so the table's commands act on that row
		(void)ui::list_view::context_commands(point);
		take_focus(false);
		const auto hit = selection_from_point({point.x, point.y + scroll_offset().y});
		const auto single = [this, hit]
		{
			return hit && src_of(hit) && is_single_row_selected();
		};
		std::vector<ui::command_ptr> items;
		auto new_file = make_ui_command("New &File", [this, hit]
		{
			const auto folder = get_save_folder(hit);
			_events.create_new_file(core::folder_path{folder.str()}.combine_file_ext("new-file", "md"), "");
		});
		new_file->icon = icon_index::new_file;
		items.push_back(std::move(new_file));
		items.push_back(_events.command_menu_item(command_id::file_new_folder));
		items.push_back(make_ui_separator());
		items.push_back(_events.command_menu_item(command_id::git_show_changes, nullptr, single));
		items.push_back(_events.command_menu_item(command_id::file_reveal, nullptr, single));
		// A row inside a Shift range keeps the range, so Copy Paths takes every row in it
		items.push_back(single() ? _events.command_menu_item(command_id::file_copy_path)
		                         : _events.command_menu_item(command_id::edit_copy, nullptr, [hit]
		{ return hit && src_of(hit); }, nullptr, "Copy &Paths"));
		items.push_back(_events.command_menu_item(command_id::file_copy_relative_path, nullptr, single));
		items.push_back(make_ui_separator());
		// Rename and Delete act on one row, the one selected, which inside a range need not be the row clicked
		items.push_back(_events.command_menu_item(command_id::file_rename, nullptr, single));
		items.push_back(_events.command_menu_item(command_id::edit_delete, nullptr, single));
		items.push_back(make_ui_separator());
		items.push_back(make_ui_command("Co&llapse Folders", [this] { collapse_all(); }));
		items.push_back(_events.command_menu_item(command_id::view_refresh_folder));
		items.push_back(_events.command_menu_item(command_id::file_open_folder));
		return items;
	}

	bool on_event(const ui::control_event& event) override
	{
		return ui::dispatch_or(event, [this](const ui::control_event& e) { return list_view::on_event(e); },
		                       [this](const ui::pointer_down_event& e)
		{
			_dragging = false;
			_open_on_release = false;
			_drop_folder.reset();
			_edge.reset();
			const auto in_column = scroll_column() > 0 && scroll_column_bounds().contains(e.loc);
			_pressed = e.button == platform::pointer_button::left && !in_column && !_renaming_item
			               ? selection_from_point({e.loc.x, e.loc.y + scroll_offset().y})
			               : nullptr;
			_press = e.loc;
			// A row inside the selection keeps it, so the drag carries all of it; another becomes the selection alone
			if (_pressed && !e.keys.shift)
			{
				take_focus(false);
				if (!is_row_selected(_items, _pressed, this))
				{
					const auto found = std::ranges::find(_items, _pressed);
					set_selected(static_cast<int>(found - _items.begin()));
					invalidate();
				}
				_open_on_release = true;
				return;
			}
			list_view::on_event(e);
		},
		                       [this](const ui::pointer_move_event& e)
		{
			if (_pressed && e.captured && !_dragging && ui::is_drag(_press, e.loc))
			{
				_dragging = true;
				_open_on_release = false;
			}
			if (!_dragging)
			{
				list_view::on_event(e);
				return;
			}

			// The list is carried along near its ends, so a folder out of sight can be reached
			if (const auto step = _edge.step(e.loc.y, 0, view_extent().cy, scale()); step != 0)
				scroll_to(scroll_offset().y + step);
			const auto over = selection_from_point({e.loc.x, e.loc.y + scroll_offset().y});
			const auto folder = drop_folder_at(over);
			if (folder != _drop_folder)
			{
				_drop_folder = folder;
				invalidate();
			}
		},
		                       [this](const ui::pointer_up_event& e)
		{
			if (std::exchange(_dragging, false))
			{
				const auto folder = std::exchange(_drop_folder, nullptr);
				const auto sources = dragged_sources();
				_pressed.reset();
				invalidate();
				if (folder && !sources.empty()) _events.move_items(sources, folder);
				return;
			}
			// Let go where it was pressed, the row opens: the file, or the folder opened or closed
			if (std::exchange(_open_on_release, false) && _pressed &&
			    selection_from_point({e.loc.x, e.loc.y + scroll_offset().y}) == _pressed)
				select_list_item(_pressed, true);
			_pressed.reset();
			list_view::on_event(e);
		},
		                       [this](const ui::capture_lost_event& e)
		{
			_dragging = false;
			_open_on_release = false;
			_pressed.reset();
			_drop_folder.reset();
			invalidate();
			list_view::on_event(e);
		},
		                       [this](const ui::key_event& e) -> bool
		{
			if (_renaming_item)
			{
				// clang-format off
				if (e.key == platform::key::enter) { commit_rename(); return true; }
				if (e.key == platform::key::escape) { cancel_rename(); return true; }
				if (e.keys.primary() && e.key == platform::key::a) { _rename_input.select_all(); return true; }
				if (e.keys.primary() && e.key == platform::key::c) { (void)platform::set_clipboard(_rename_input.selected_text()); return true; }
				if (e.keys.primary() && e.key == platform::key::v) { (void)_rename_input.paste_from_clipboard([] { return platform::clipboard_text(); }); _renaming_item->text = _rename_input.text(); return true; }
				if (e.key == platform::key::backspace) _rename_input.backspace();
				else if (e.key == platform::key::del) _rename_input.delete_forward();
				else if (e.key == platform::key::left) _rename_input.move_left(e.keys.shift);
				else if (e.key == platform::key::right) _rename_input.move_right(e.keys.shift);
				else if (e.key == platform::key::home) _rename_input.move_home(e.keys.shift);
				else if (e.key == platform::key::end) _rename_input.move_end(e.keys.shift);
				else return true;
				// clang-format on
				_renaming_item->text = _rename_input.text();
				_events.invalidate(invalid::files_layout);
				return true;
			}
			if (_dragging && e.key == platform::key::escape)
			{
				_dragging = false;
				_pressed.reset();
				_drop_folder.reset();
				invalidate();
				return true;
			}
			if (_filter.active() && e.key == platform::key::escape)
			{
				clear_filter();
				return true;
			}
			if (e.key == platform::key::enter)
			{
				if (selected_item()) on_item_selected(selected_item(), true);
				return true;
			}
			return list_view::on_event(e);
		}, [this](const ui::text_event& e) -> bool
		{
			if (!_renaming_item) return list_view::on_event(e);
			_rename_input.insert(e.text);
			_renaming_item->text = _rename_input.text();
			_events.invalidate(invalid::files_layout);
			return true;
		});
	}

	platform::cursor cursor_at(const core::pointi point) const override
	{
		return _dragging ? platform::cursor::move : list_view::cursor_at(point);
	}

	// The overview keeps clear of the list's scrollbar, as the rows' cells do
	int calc_prelude_height(const int width) const override
	{
		return _overview.calc_height(std::max(0, width - scrollbar_reserve()), scale(), _font_extent.cy);
	}

	void draw_prelude(render::draw_context& dc, const core::recti& prelude_rect) const override
	{
		auto area = prelude_rect;
		area.right = std::max(area.left, area.right - scrollbar_reserve());
		_overview.draw(dc, area, _events.styles());
	}

	bool on_prelude_pointer_down(const core::pointi pt, const ui::pointer_down_event& e) override
	{
		return _overview.on_pointer_down(pt, e);
	}

	bool on_prelude_pointer_move(const core::pointi pt, const ui::pointer_move_event& e) override
	{
		return _overview.on_pointer_move(pt, e);
	}

	bool on_prelude_pointer_up(const core::pointi pt, const ui::pointer_up_event& e) override
	{
		return _overview.on_pointer_up(pt, e);
	}

	void on_prelude_pointer_leave() override { _overview.on_pointer_leave(); }

	bool on_prelude_wheel(const core::pointi pt, const ui::wheel_event& e) override
	{
		return _overview.on_wheel(pt, e);
	}

	void dispatch_event(const ui::element_event& event) override
	{
		if (event.type == ui::element_event_type::free_graphics_resources) _overview.free_graphics_resources();
		list_view::dispatch_event(event);
	}

	void paint(render::draw_context& dc, const bool focused) const override
	{
		list_view::paint(dc, focused);
		if (!_dragging || !_drop_folder) return;

		// Where the rows would go: the folder's row, or the whole list for the folder it shows
		core::recti target = {0, 0, view_extent().cx - scroll_column(), view_extent().cy};
		for (const auto& item : _items)
			if (src_of(item) == _drop_folder)
			{
				target = item->bounds.offset(0, -scroll_offset().y);
				break;
			}
		const auto thickness = std::max(1, core::round(2 * dc.scale_factor));
		const auto color = core::color(_events.styles().focus_handle, dc.colors.alpha);
		dc.draw_border(target.inflate(-thickness), target, color, color);
	}

	void on_item_selected(const list_view_item_ptr& item, const bool activated) override
	{
		if (_renaming_item) cancel_rename();
		if (!item) return;
		if (item->is_group)
		{
			if (activated)
			{
				// A workspace's folder that is not a repository is listed as it is first opened
				if (const auto source = src_of(item); !item->expanded && source && source->lazy)
					_events.list_folder(source);
				item->expanded = !item->expanded;
				populate();
			}
		}
		else
		{
			_events.path_selected(src_of(item));
			if (activated) _events.set_focus(view_focus::text);
		}
	}

	// A row copies as the path it stands for, so a run of selected rows pastes as a list of files
	[[nodiscard]] std::string row_text(const list_view_item& item) const override
	{
		const auto source = item.as<index_item>();
		return source ? source->path.str() : ui::list_view::row_text(item);
	}
	// A file with unsaved work is red. That is application knowledge, so the shared
	// list asks rather than assumes.
	[[nodiscard]] core::color32 item_text_color(const list_view_item& item) const override
	{
		if (item.is_group) return ui::list_view::item_text_color(item);
		const auto source = item.as<index_item>();
		return source && _events.is_path_modified(source) ? core::rgba(255, 80, 80) : _events.styles().text;
	}

public:
	std::function<void(const core::file_path& path, bool changed)> on_open_file_request;
	std::function<void(explore::color_mode color)> on_open_map;
	std::function<void(uint32_t day)> on_filter_day_request;
	std::function<void()> on_open_review;
	// A project row's button: its bounds in the window, for a menu to drop under
	std::function<void(size_t index, sidebar_overview::project_button button, core::recti window_bounds)> on_project;
	std::function<void()> on_toggle_projects;

	explicit file_list_view(app_events& events) : list_view(events)
	{
		_overview.on_invalidate = [this]
		{
			layout_list();
			invalidate();
		};
		_overview.on_open_file = [this](const core::file_path& path, const bool changed)
		{
			if (on_open_file_request) on_open_file_request(path, changed);
		};
		_overview.on_open_map = [this](const explore::color_mode color)
		{
			if (on_open_map) on_open_map(color);
		};
		_overview.on_open_review = [this]
		{
			if (on_open_review) on_open_review();
		};
		_overview.on_filter_day = [this](const uint32_t day)
		{
			if (on_filter_day_request) on_filter_day_request(day);
			else
			{
				_filter.day = day;
				_filter.git_day_paths.clear();
				populate();
			}
		};
		_overview.on_clear_filter = [this]
		{
			clear_filter();
		};
		_overview.on_project =
			[this](const size_t index, const sidebar_overview::project_button button, const core::recti prelude_bounds)
		{
			if (on_project)
				on_project(index, button,
				           prelude_bounds.offset(bounds.left, bounds.top + _header_height - scroll_offset().y));
		};
		_overview.on_toggle_projects = [this]
		{
			if (on_toggle_projects) on_toggle_projects();
		};
	}

	sidebar_overview& overview() noexcept { return _overview; }
	[[nodiscard]] const sidebar_overview& overview() const noexcept { return _overview; }
	[[nodiscard]] const code::sidebar_filter& filter() const noexcept { return _filter; }

	void set_overview_visible(const bool visible)
	{
		_overview.set_visible(visible);
		layout_list();
	}
	[[nodiscard]] bool overview_visible() const noexcept { return _overview.visible(); }

	void set_overview_data(sidebar_overview_data data)
	{
		_overview.set_data(std::move(data));
		layout_list();
	}

	void set_filter(code::sidebar_filter f)
	{
		_filter = std::move(f);
		populate();
	}

	void clear_filter()
	{
		if (!_filter.active()) return;
		_filter.clear();
		populate();
	}

	[[nodiscard]] bool is_renaming() const { return _renaming_item != nullptr; }
	[[nodiscard]] bool is_dragging() const { return _dragging; }
	[[nodiscard]] const index_item_ptr& drop_folder() const { return _drop_folder; }
	void begin_selected_rename() override
	{
		if (selected_item()) begin_rename(selected_item());
	}

	// The folder rows dropped on a row would go to: the folder it is, or the one holding the file it is - none where
	// that is where they are already, or one of them
	[[nodiscard]] index_item_ptr drop_folder_at(const list_view_item_ptr& row) const
	{
		const auto source = src_of(row);
		if (!source) return nullptr;
		auto folder = source->is_folder ? source : parent_of(source);
		if (!folder) return nullptr;
		for (const auto& dragged : dragged_sources())
		{
			if (dragged == folder || contains(dragged, folder)) return nullptr;
			if (parent_of(dragged) == folder) return nullptr;
		}
		return folder;
	}

	// What a drag carries: the selected rows where it started on one of them, else the row it started on
	[[nodiscard]] std::vector<index_item_ptr> dragged_sources() const
	{
		std::vector<index_item_ptr> sources;
		if (!_pressed) return sources;
		if (is_row_selected(_items, _pressed, this))
		{
			const auto [first, last] = selected_range();
			for (auto i = first; i >= 0 && i <= last; ++i)
				if (const auto source = src_of(_items[static_cast<size_t>(i)])) sources.push_back(source);
		}
		else if (const auto source = src_of(_pressed)) sources.push_back(source);
		return sources;
	}

	void collapse_all()
	{
		for (const auto& [path, item] : _path_to_item) item->expanded = false;
		populate();
	}

	core::file_path get_save_folder(const list_view_item_ptr& hit) const
	{
		core::file_path context;
		if (hit && src_of(hit))
			context = src_of(hit)->is_folder ? src_of(hit)->path : core::file_path{src_of(hit)->path.folder()};
		if (context.is_empty() || !platform::exists(context)) context = _events.save_folder();
		return context;
	}

	[[nodiscard]] bool is_single_row_selected() const
	{
		const auto [first, last] = selected_range();
		return first >= 0 && first == last;
	}

	static bool compare_items(const list_view_item_ptr& l, const list_view_item_ptr& r)
	{
		if (l->is_group != r->is_group) return l->is_group > r->is_group;
		return core::icmp(l->text, r->text) < 0;
	}

	list_view_item_ptr make_list_item(const index_item_ptr& src)
	{
		const auto found = _path_to_item.find(src->path);
		if (found != _path_to_item.end())
		{
			// Update the source to point to the new index_item tree to prevent leaking the old tree
			found->second->data = src;
			// A name being typed in a rename stays as typed, whatever refreshes the list meanwhile
			if (found->second != _renaming_item) found->second->text = src->name;
			found->second->trailing = _events.row_cells(src);
			found->second->is_group = src->is_folder;
			return found->second;
		}
		auto item = std::make_shared<list_view_item>();
		item->text = src->name;
		item->trailing = _events.row_cells(src);
		item->data = src;
		item->is_group = src->is_folder;
		return item;
	}

private:
	std::unordered_map<core::file_path, list_view_item_ptr, core::ihash> _path_to_item;

	[[nodiscard]] index_item_ptr parent_of(const index_item_ptr& item) const
	{
		const std::function<index_item_ptr(const index_item_ptr&)> find = [&](const index_item_ptr& node)
		{
			for (const auto& child : node->children)
			{
				if (child == item) return node;
				if (child->is_folder)
					if (auto parent = find(child)) return parent;
			}
			return index_item_ptr{};
		};
		const auto root = _events.root_item();
		return root ? find(root) : nullptr;
	}

	[[nodiscard]] static bool contains(const index_item_ptr& folder, const index_item_ptr& item)
	{
		return std::ranges::any_of(folder->children, [&](const index_item_ptr& child)
		{ return child == item || (child->is_folder && contains(child, item)); });
	}

	void map_index_items_recursive(const index_item_ptr& item)
	{
		_path_to_item[item->path] = make_list_item(item);
		for (const auto& child : item->children) map_index_items_recursive(child);
	}
	[[nodiscard]] bool matches_filter_file(const index_item& item) const
	{
		if (item.is_folder || item.is_deleted) return false;
		if (_filter.file_category && code::classify_file(item.name) != *_filter.file_category) return false;
		if (_filter.day != 0)
		{
			if (!_filter.git_day_paths.empty())
			{
				auto p = item.path.str();
				std::ranges::replace(p, '\\', '/');
				if (!_filter.git_day_paths.contains(p)) return false;
			}
			else if (code::ticks_to_day(item.modified_time) != _filter.day) return false;
		}
		return true;
	}

	// Collects matching files and their ancestor folders in one recursive pass while a sidebar filter is active.
	bool build_filtered_items(std::vector<list_view_item_ptr>& items, const std::vector<index_item_ptr>& children,
	                          const int depth)
	{
		bool any = false;
		for (const auto& child : children)
		{
			const auto found = _path_to_item.find(child->path);
			if (found == _path_to_item.end()) continue;
			if (child->is_folder)
			{
				const auto insert_at = items.size();
				found->second->depth = depth;
				items.push_back(found->second);
				if (build_filtered_items(items, child->children, depth + 1)) any = true;
				else items.resize(insert_at);
			}
			else if (matches_filter_file(*child))
			{
				found->second->depth = depth;
				items.push_back(found->second);
				++_matched_filter_files;
				any = true;
			}
		}
		return any;
	}

	void build_folder_items(std::vector<list_view_item_ptr>& items, const std::vector<index_item_ptr>& children,
	                        int depth)
	{
		for (const auto& child : children)
		{
			const auto found = _path_to_item.find(child->path);
			if (found == _path_to_item.end()) continue;
			found->second->depth = depth;
			items.push_back(found->second);
			if (found->second->expanded) build_folder_items(items, child->children, depth + 1);
		}
	}
	void update_selected()
	{
		for (int i = 0; i < static_cast<int>(_items.size()); ++i)
			if (src_of(_items[i]) == _events.active_item())
			{
				set_selected(i);
				ensure_visible(_items[i]);
				return;
			}
		set_selected(-1);
	}

public:
	void populate()
	{
		const auto root = _events.root_item();
		if (root) map_index_items_recursive(root);
		std::vector<list_view_item_ptr> items;
		_matched_filter_files = 0;
		if (root)
		{
			if (_filter.active()) build_filtered_items(items, root->children, 0);
			else build_folder_items(items, root->children, 0);
		}
		_overview.set_filter(_filter, _matched_filter_files);
		_items = std::move(items);
		update_selected();
		layout_list();
		_events.invalidate(invalid::files_layout);
	}

	bool expand_path_to(const index_item_ptr& node, const index_item_ptr& target)
	{
		for (const auto& child : node->children)
		{
			if (child == target) return true;
			if (child->is_folder && expand_path_to(child, target))
			{
				if (const auto found = _path_to_item.find(child->path); found != _path_to_item.end())
					found->second->expanded = true;
				return true;
			}
		}
		return false;
	}

	void select_index_item(const index_item_ptr& item)
	{
		for (int i = 0; i < static_cast<int>(_items.size()); ++i)
			if (src_of(_items[i]) == item)
			{
				set_selected(i);
				ensure_visible(_items[i]);
				return;
			}
		const auto root = _events.root_item();
		// Item not visible — expand ancestor folders to reveal it
		if (root && expand_path_to(root, item))
		{
			populate();
			for (int i = 0; i < static_cast<int>(_items.size()); ++i)
				if (src_of(_items[i]) == item)
				{
					set_selected(i);
					ensure_visible(_items[i]);
					return;
				}
		}
	}
};
using folder_view_ptr = std::unique_ptr<file_list_view>;
