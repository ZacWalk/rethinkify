// app.cpp — Application logic: main window, menus, splitter, file I/O commands

#include "pch.h"

#include "ui.h"
#include "app.h"
#include "document.h"
#include "commands.h"

#include "view_list_files.h"
#include "view_list_search.h"
#include "view_list_changes.h"
#include "view_doc.h"
#include "view_doc_edit.h"
#include "view_doc_markdown.h"
#include "view_doc_hex.h"
#include "view_doc_csv.h"

#include "app_state.h"
#include "test.h"

std::string g_app_name = "Rethinkify";

extern std::string run_all_tests();
extern tests::run_result run_all_tests_result();

static std::string make_about_text(const app_commands& cmds)
{
	std::string text = "# Rethinkify\n"
					   "\n"
					   "Version " RETHINKIFY_VERSION "\n\n"
					   "*Rethinkify — a fast native polyglot code navigator, Change Observatory, diff reviewer and "
					   "editor by Zac Walker ([rethinkify.com](https://rethinkify.com))*\n"
					   "\n"
					   "## Keyboard Shortcuts\n"
					   "\n";

	for (const auto& def : cmds.defs())
	{
		const auto& c = *def.command;
		if (c.accelerators.empty()) continue;

		// The first binding - a chord's two keys - and then any other
		auto key_text = c.chord.key != platform::key::none ? ui::format_chord(c.chord, c.accelerators.front())
		                                                   : rethinkify::format_accelerator(c.accelerators.front());
		for (size_t i = 1; i < c.accelerators.size(); ++i)
			key_text += " or " + rethinkify::format_accelerator(c.accelerators[i]);
		text += std::format("- **{}** {}\n", key_text, def.description);
	}

	text += "\n"
			"*Hold Shift with navigation keys to extend selection.*\n";

	return text;
}

namespace
{
	// What a document shows as: binary as hex either way; navigating, Markdown and CSV as they render; editing, the text
	view_content view_content_for(const index_item_ptr& item, const bool navigating)
	{
		if (!item || !item->doc) return view_content::edit_text;

		switch (item->doc->get_doc_type())
		{
		case doc_type::hex: return view_content::hex;
		case doc_type::markdown: return navigating ? view_content::markdown : view_content::edit_text;
		case doc_type::csv: return navigating ? view_content::csv : view_content::edit_text;
		case doc_type::text: break;
		}

		return view_content::edit_text;
	}

	// The line at a view's top, and a line put there: a Markdown preview's lines are as tall as they render and the
	// editor's as many rows as they wrap to, which counting rows of text does not say
	int top_line_of(const doc_view& view)
	{
		if (const auto* preview = dynamic_cast<const markdown_doc_view*>(&view))
			return preview->client_to_line({0, preview->text_top()});
		return view.first_visible_line();
	}

	void scroll_line_to_top(doc_view& view, const int line)
	{
		if (auto* preview = dynamic_cast<markdown_doc_view*>(&view))
			preview->set_scroll_pixel(preview->line_offset(line));
		else if (auto* code = dynamic_cast<code_edit_view*>(&view)) code->scroll_line_to_top(line);
		else view.scroll_to_line(line);
	}

	bool compare_index_items(const index_item_ptr& lhs, const index_item_ptr& rhs)
	{
		if (lhs->is_folder != rhs->is_folder) return lhs->is_folder > rhs->is_folder;
		return core::icmp(lhs->name, rhs->name) < 0;
	}

	void sort_index_children(const index_item_ptr& parent)
	{
		if (!parent) return;

		std::ranges::sort(parent->children, compare_index_items);
	}

	index_item_ptr find_parent_item(const index_item_ptr& root, const index_item_ptr& target)
	{
		if (!root || !target) return nullptr;

		for (const auto& child : root->children)
		{
			if (child == target) return root;
			if (child->is_folder)
			{
				if (auto parent = find_parent_item(child, target)) return parent;
			}
		}

		return nullptr;
	}

	void add_child_sorted(const index_item_ptr& parent, const index_item_ptr& child)
	{
		if (!parent || !child) return;

		parent->children.push_back(child);
		sort_index_children(parent);
	}

	// A rebuilt tree has a fresh item for every path, but the open document's item is held by
	// more than the tree — the folder browser's selection, Save, Rename, Delete, a load in
	// flight — so it takes its copy's place instead of being orphaned
	void keep_item_in_tree(const index_item_ptr& root, const index_item_ptr& item)
	{
		if (!root || !item || item->is_folder || item->path.is_empty()) return;

		const auto folder = item->path.folder();
		const auto parent_path = folder.is_root() ? core::file_path{folder}
		                                          : core::file_path{folder.parent(), folder.name()};
		const auto parent = find_item_recursively(root, parent_path);
		if (!parent) return;

		const auto found = std::ranges::find_if(parent->children, [&](const index_item_ptr& child)
		{ return !child->is_folder && child->path == item->path; });

		if (found != parent->children.end()) *found = item;
	}

	bool remove_child_recursive(const index_item_ptr& root, const index_item_ptr& target)
	{
		if (!root || !target) return false;

		auto& children = root->children;
		const auto it = std::ranges::find(children, target);
		if (it != children.end())
		{
			children.erase(it);
			return true;
		}

		for (const auto& child : children)
		{
			if (child->is_folder && remove_child_recursive(child, target)) return true;
		}

		return false;
	}

	core::file_path make_unique_child_path(const index_item_ptr& root, const core::file_path& requested_path,
	                                       const bool check_file_system)
	{
		auto is_taken = [&](const core::file_path& path)
		{
			if (root && find_item_recursively(root, path)) return true;
			if (!check_file_system) return false;
			return platform::exists(path) || platform::is_directory(path);
		};

		if (!is_taken(requested_path)) return requested_path;

		const auto parent = requested_path.folder();
		const auto stem = std::string(requested_path.file_name_without_extension());
		const auto extension = requested_path.extension();

		for (int suffix = 2; suffix <= 10000; ++suffix)
		{
			const auto candidate_name = std::format("{}-{}", stem, suffix);
			const auto candidate = extension.empty() ? parent.combine_file(candidate_name)
			                                         : parent.combine_file_ext(candidate_name, extension);
			if (!is_taken(candidate)) return candidate;
		}

		return requested_path;
	}

	doc_view_ptr create_doc_view_for_mode(app_state& app, const view_mode mode)
	{
		switch (view_content_of(mode))
		{
		case view_content::markdown:
		{
			auto view = make_markdown_doc_view(app);
			view->set_link_handler([&app](const std::string_view target) { app.follow_markdown_link(target); });
			return view;
		}
		case view_content::hex: return make_hex_doc_view(app);
		case view_content::csv: return make_csv_doc_view(app);
		case view_content::none:
		case view_content::edit_text: break;
		}

		auto view = make_edit_doc_view(app, app.make_view_hooks());
		view->navigating(app.navigating());
		return view;
	}

	std::string view_message_text(const document_ptr& doc)
	{
		if (doc && doc->is_truncated()) return "File exceeds 2 MB and has been truncated. Read-only.";
		return {};
	}

	spell_check_mode parse_spell_check_mode(const std::string_view value)
	{
		if (core::icmp(value, "1") == 0 || core::icmp(value, "on") == 0 || core::icmp(value, "enabled") == 0)
			return spell_check_mode::enabled;
		if (core::icmp(value, "0") == 0 || core::icmp(value, "off") == 0 || core::icmp(value, "disabled") == 0)
			return spell_check_mode::disabled;
		return spell_check_mode::auto_detect;
	}

	std::string_view spell_check_mode_config_value(const spell_check_mode mode)
	{
		switch (mode)
		{
		case spell_check_mode::enabled: return "1";
		case spell_check_mode::disabled: return "0";
		case spell_check_mode::auto_detect:
		default: return "auto";
		}
	}

	std::string recent_root_folder_config_key(const size_t index)
	{
		return std::format("Folder{}", index + 1);
	}

	std::string recent_root_document_config_key(const size_t index)
	{
		return std::format("Document{}", index + 1);
	}

	constexpr int recent_root_folder_menu_id_base = 20000;

	// A single line can be megabytes (minified JSON, log dumps), so a result keeps only a
	// window around its match. Bounds both the memory held by 5,000 results and the work
	// the panel does measuring the text on every paint.
	constexpr int max_result_context = 400;

	std::string clip_result_context(const std::string_view line, int& match_start)
	{
		if (std::ssize(line) <= max_result_context) return std::string(line);

		auto start = static_cast<size_t>(std::max(0, match_start - max_result_context / 4));
		while (start > 0 && core::is_utf8_continuation(line[start])) start--;

		auto end = std::min(line.size(), start + max_result_context);
		while (end < line.size() && core::is_utf8_continuation(line[end])) end++;

		match_start -= static_cast<int>(start);
		return std::string(line.substr(start, end - start));
	}

	void find_matches_in_line(std::vector<search_result>& results, const std::string_view line, const int line_number,
	                          const std::string_view text)
	{
		if (line.empty()) return;

		size_t trim = 0;
		while (trim < line.length() && (line[trim] == u8' ' || line[trim] == u8'\t')) trim++;

		const auto trimmed = line.substr(trim);

		auto pos = find_in_text(line, text);
		while (pos != std::string_view::npos)
		{
			search_result item;
			item.line_number = line_number;
			item.line_match_pos = static_cast<int>(pos);
			item.text_match_start = pos >= trim ? static_cast<int>(pos - trim) : 0;
			item.text_match_length = static_cast<int>(text.length());
			item.line_text = clip_result_context(trimmed, item.text_match_start);
			results.push_back(std::move(item));

			const auto next_start = pos + text.length();
			if (next_start >= line.length()) break;
			const auto next_pos = find_in_text(line.substr(next_start), text);
			if (next_pos == std::string_view::npos) break;
			pos = next_start + next_pos;
		}
	}

	std::vector<search_result> search_file_results(const app_state::search_input& input,
	                                               const std::string_view search_text)
	{
		if (search_text.empty()) return {};
		if (is_binary_extension(input.path)) return {};

		std::vector<search_result> results;

		if (input.has_snapshot)
		{
			int line_number = 0;
			for (const auto& line : input.lines)
			{
				find_matches_in_line(results, line, line_number, search_text);
				line_number++;
			}
			return results;
		}

		if (input.doc)
		{
			std::string line_text;
			for (int line_number = 0; line_number < static_cast<int>(input.doc->size()); line_number++)
			{
				(*input.doc)[line_number].render(line_text);
				find_matches_in_line(results, line_text, line_number, search_text);
			}
			return results;
		}

		const auto handle = platform::open_file(input.path, platform::file_open_mode::read);
		if (!handle) return {};

		const auto size = handle->size();
		if (size > app_state::max_search_file_size || size == 0) return {};

		const auto info = iterate_file_lines(handle, [&](const std::string& line, const int line_number)
		{ find_matches_in_line(results, line, line_number, search_text); });

		if (info.enc == file_encoding::binary) return {};

		return results;
	}

	bool is_reserved_device_name(const std::string_view name)
	{
		const auto stem = name.substr(0, name.find(u8'.'));

		for (const std::string_view reserved : {"CON", "PRN", "AUX", "NUL"})
			if (core::icmp(stem, reserved) == 0) return true;

		return stem.size() == 4 && stem[3] >= u8'1' && stem[3] <= u8'9' &&
		       (core::icmp(stem.substr(0, 3), "COM") == 0 || core::icmp(stem.substr(0, 3), "LPT") == 0);
	}

	// Rejects anything that could escape the containing folder or is illegal on Windows
	bool is_valid_item_name(const std::string_view name)
	{
		if (name.empty() || name.size() > 255) return false;
		if (name == "." || name == "..") return false;
		if (name.back() == u8'.' || name.back() == u8' ') return false;

		for (const auto c : name)
		{
			if (static_cast<unsigned char>(c) < 0x20) return false;
			if (c == u8'\\' || c == u8'/' || c == u8':' || c == u8'*' || c == u8'?' || c == u8'"' || c == u8'<' ||
			    c == u8'>' || c == u8'|')
				return false;
		}

		return !is_reserved_device_name(name);
	}
}

app_state::app_state(platform::executor executor) :
	_doc_view(make_edit_doc_view(*this)), _files_view(std::make_unique<file_list_view>(*this)),
	_search_view(std::make_unique<search_list_view>(*this)), _changes_view(std::make_unique<changes_list_view>(*this)),
	_executor(std::move(executor))
{
	_active_item = std::make_shared<index_item>();
	_active_item->doc = std::make_shared<document>(*this);
	_root_folder = std::make_shared<index_item>();
	if (auto* code_view = dynamic_cast<code_edit_view*>(_doc_view.get())) code_view->set_hooks(make_view_hooks());
	_doc_view->set_buffer(active_item()->doc, highlight_for(active_item()->doc));

	// The sidebar's overview: a file on the health map opens, its changes where it changed; the map, the review or a
	// day of activity open where they lead; and a project's buttons open its console
	_files_view->on_open_file_request = [this](const core::file_path& path, const bool changed)
	{
		const auto item = item_in_browser(path);
		if (!item) return;
		if (changed && shows_changes_of(item))
		{
			record_location();
			show_changes(item);
		}
		else open_location(path);
	};
	_files_view->on_open_map = [this](const explore::color_mode color)
	{
		if (!_explore_shown) record_location();
		make_explore_view();
		_explore_view->set_lens(explore::lens::map);
		_explore_view->set_color_mode(color);
		show_explore(true);
	};
	_files_view->on_filter_day_request = [this](const uint32_t day)
	{
		filter_sidebar_by_day(day);
	};
	_files_view->on_open_review = [this]
	{
		set_changes_panel(true);
	};
	_files_view->on_project =
		[this](const size_t index, const sidebar_overview::project_button button, const core::recti window_bounds)
	{
		if (button == sidebar_overview::project_button::run) run_project(index, project_action::run);
		else if (button == sidebar_overview::project_button::console) run_project(index, project_action::console);
		else if (_frame) track_menu(window(), window_bounds, project_menu(index));
	};
	_files_view->on_toggle_projects = [this]
	{
		_projects_expanded = !_projects_expanded;
		invalidate(invalid::sidebar_overview);
	};

	_changes_view->on_open_diff = [this](const core::file_path& path)
	{
		const auto item = item_in_browser(path);
		if (!item) return;
		if (!_changes_shown || _changes_item != item) record_location();
		show_changes(item);
	};
	_changes_view->on_open_editor = [this](const core::file_path& path)
	{
		close_changes();
		open_location(path);
	};
	_changes_view->on_open_finding = [this](const core::file_path& path, const int line_0based)
	{
		open_finding(path, line_0based);
	};
	_changes_view->on_open_line = [this](const core::file_path& path, const int line_0based)
	{
		close_changes();
		open_location(path, line_0based, 0);
	};
	_changes_view->on_toggle_reviewed = [this](const core::file_path& path)
	{
		const auto was = is_file_reviewed(path);
		toggle_file_reviewed(path);
		// Marking a file moves on to the next to review, as Space does in its changes
		if (!was) review_next_after(path);
	};
	_changes_view->on_remove_note = [this](const size_t index)
	{
		remove_note(index);
	};
	_changes_view->on_checkpoint = [this]
	{
		set_checkpoint();
	};
	_changes_view->on_copy_prompt = [this]
	{
		copy_prompt();
	};
	_changes_view->on_open_changes_map = [this]
	{
		if (!_explore_shown) record_location();
		make_explore_view();
		_explore_view->set_lens(explore::lens::changes);
		show_explore(true);
	};
	_changes_view->on_close_panel = [this]
	{
		set_changes_panel(false);
	};
	_changes_view->on_refresh_list = [this]
	{
		populate_changes_panel();
	};

	get_commands().set_commands(make_commands());

	// A chord's first key waits for the second, which the message bar says, as VS Code's does
	auto& chords = get_commands().set().chords();
	chords.waiting = [this](const std::string_view first)
	{
		if (first.empty()) update_info_message();
		else set_message(std::format("({}) was pressed. Waiting for the second key of the chord...", first));
	};
	chords.unknown = [this](const std::string_view first, const std::string_view second)
	{
		set_message(std::format("The key combination ({}, {}) is not a command.", first, second));
	};

	// The address box: breadcrumbs of where the document is, and quick open while it is typed in. Its matching runs
	// where the rest of Rethinkify's background work does, so a test drives it with the same executor. The keys it has no
	// use for reach key_down, and so the command table, as any other control's do
	_breadcrumbs = std::make_unique<ui::breadcrumbs>(ui::breadcrumbs::events{[this](const size_t index, core::recti)
	{ breadcrumb_pressed(index); }, [this] { open_address(nullptr, {}); }});
	_breadcrumbs->cue("Search files by name");
	_breadcrumbs->hint(
		rethinkify::format_accelerator(rethinkify::accelerator(platform::key::p, rethinkify::key_mod::ctrl)));

	ui::completion_box::options address;
	address.cue = "Search files by name; > for commands, : for a line, @ for a symbol, ? for help";
	address.rows_shown = 14;
	_address = ui::completion_box::make(address, {[this](const auto reason) { address_ended(reason); }}, _executor);
	_quick_open = quick_open::make_router(*this);
	_address->default_provider(_quick_open);
}

app_state::~app_state() = default;

void app_state::ensure_visible(const text_location& pt)
{
	_doc_view->ensure_visible(pt);
}

void app_state::open_path_and_select(const index_item_ptr& item, const int line, const int col, const int length)
{
	open_path_and_select(item, line, col, length, {});
}

void app_state::open_path_and_select(const index_item_ptr& item, const int line, const int col, const int length,
                                     std::string message)
{
	if (_explore_shown) show_explore(false);
	// A place in the text is shown in the editor, not in the changes
	if (line >= 0) close_changes();
	load_doc(item, [this, item, line, col, length, message = std::move(message)]
	{
		const auto& d = item->doc;
		if (!d || active_item() != item || d->empty() || line < 0) return;

		const auto row = std::min(line, static_cast<int>(d->size()) - 1);
		std::string text;
		(*d)[row].render(text);
		const auto line_len = static_cast<int>(text.size());
		auto start = std::clamp(col, 0, line_len);
		auto end = start + std::clamp(length, 0, line_len - start);
		if (start < line_len && core::is_utf8_continuation(text[start])) start = core::utf8_prev(text, start);
		if (end < line_len && core::is_utf8_continuation(text[end])) end = core::utf8_prev(text, end);

		// The message first, so the bar it shows in is there as the match is scrolled to
		if (!message.empty()) set_message(message);

		// Scrolling to the match needs metrics for the document just loaded, not the one it replaced
		_doc_view->layout();
		_doc_view->recalc_vert_scrollbar();

		// A jump lands in the middle of the view, unless it is in sight already: before the selection, which would
		// scroll only as far as it must
		_doc_view->reveal(text_location(end, row));
		d->select(text_selection(start, row, end, row));
		ensure_visible(text_location(end, row)); // select() is a no-op when re-opening the same match
		invalidate(invalid::doc | invalid::doc_caret);
	});
}

void app_state::invalidate_lines(const int start, const int end)
{
	_doc_view->invalidate_lines(start, end);
}

void app_state::lines_changed(const int start, const int end)
{
	if (_active_item && !_active_item->path.is_empty()) _reloaded_lines.erase(_active_item->path.str());
	note_content_changed();
	_doc_view->lines_changed(start, end);
}

void app_state::line_count_changed(const int at, const int delta)
{
	if (_active_item && !_active_item->path.is_empty()) _reloaded_lines.erase(_active_item->path.str());
	note_content_changed();
	_doc_view->line_count_changed(at, delta);
	invalidate(invalid::doc);
}

void app_state::on_navigate_next(const bool forward)
{
	const bool is_search_mode = is_search(get_mode());

	if (is_search_mode) _search_view->navigate_next(forward, true);
	else _files_view->navigate_next(forward);
}

void app_state::load_doc(const index_item_ptr& item, std::function<void()> on_loaded)
{
	auto d = item->doc;
	bool load_from_disk = true;
	// Where the editor was in a document read again because its file changed, put back once it is
	document_place place;

	if (d)
	{
		const uint64_t disk_modified_time = d->disk_modified_time();
		const auto attributes = platform::file_attributes(item->path);
		if (disk_modified_time > 1 && attributes.confirmed_missing())
		{
			// Its file went: the document is all there is of it, kept until it is saved again
			load_from_disk = false;
			if (!std::exchange(item->missing_on_disk, true)) invalidate(invalid::app_title | invalid::files_populate);
		}
		else
		{
			if (std::exchange(item->missing_on_disk, false)) invalidate(invalid::app_title | invalid::files_populate);
			const bool changed_on_disk = disk_modified_time > 1 && attributes.exists() &&
			                             attributes.modified != disk_modified_time;

			if (!changed_on_disk)
			{
				load_from_disk = disk_modified_time == 1 && !d->is_modified();
			}
			else if (d->is_modified())
			{
				// Edits are never thrown away for what is on disk: they are kept, and the message bar says how to
				// compare the two or take the disk's
				load_from_disk = false;
				item->disk_conflict = attributes.modified;
			}
			else
			{
				place = place_of(item);
			}
		}
	}
	else
	{
		auto encoding = is_binary_extension(item->path) ? file_encoding::binary : file_encoding::utf8;
		d = std::make_shared<document>(*this, item->path, 1, encoding);
		item->doc = d;
	}

	set_active_item(item);
	// Setting the document again scrolled its view to the top: it stays where it was until the text is read again
	restore_place(item, place);
	if (item->missing_on_disk || item->disk_conflict != 0) describe_disk_conflict(*item);

	if (!load_from_disk)
	{
		if (on_loaded) on_loaded();
		return;
	}

	const auto generation = ++item->load_generation;
	const auto was_modified = d->is_modified();
	const auto path = item->path;

	auto read = [path]
	{
		return load_lines(path);
	};
	in_background(std::move(read), [this, item, path, generation, was_modified, place,
	                                on_loaded = std::move(on_loaded)](loaded_file_data lines)
	{
		// Discard the read if a newer load started or the user edited while it was in flight
		if (item->load_generation != generation) return;
		if (!item->doc || (!was_modified && item->doc->is_modified())) return;

		item->doc->apply_loaded_data(path, std::move(lines));
		item->disk_conflict = 0;
		note_content_changed(); // a reload can introduce matches a narrowed search would miss
		apply_spell_check_mode(item->doc);

		// Only switch view if this item is still the active one,
		// otherwise we'd override the user's current selection
		if (active_item() == item)
		{
			set_active_item(item);
			restore_place(item, place);
		}

		if (on_loaded) on_loaded();
		// The changes shown of it are what was loaded against HEAD
		if (_changes_shown && _changes_item == item) refresh_changes();
	});
}

void app_state::load_doc(const core::file_path& path)
{
	if (const auto item = item_in_browser(path)) load_doc(item);
}

void app_state::set_active_item(const index_item_ptr& item)
{
	_active_item = item;
	_explore_focus_file = {};
	_hover_text.clear();
	if (item) item->last_used = ++_use_counter;
	evict_unused_documents();
	apply_spell_check_mode(item ? item->doc : nullptr);
	if (item && root_item() && !root_item()->path.is_empty() && item->path.is_save_valid())
		remember_root_document(root_item()->path, item->path);
	if (item && !item->is_folder && item->path.is_save_valid()) remember_file(item->path);

	const auto is_search = ::is_search(get_mode());
	const auto content = view_content_for(item, _navigating);

	set_mode(make_view_mode(content, is_search));

	update_info_message();
	update_breadcrumbs();
	// The status bar and the Projects list follow the repository the document is in
	if (const auto* r = target_repository(); r && r->git && !r->status_known) refresh_git(r->path);
	update_bars();
	if (_files_view) _files_view->invalidate();
	follow_changes(item);
	refresh_minimap_markers();
	annotate_document();
	if (auto* code_view = dynamic_cast<code_edit_view*>(_doc_view.get())) code_view->invalidate_sticky_scope();
	invalidate(invalid::app_title);
}

size_t app_state::resident_document_count() const
{
	std::function<size_t(const index_item_ptr&)> count = [&](const index_item_ptr& item) -> size_t
	{
		size_t total = item->doc ? 1 : 0;
		for (const auto& child : item->children) total += count(child);
		return total;
	};

	return _root_folder ? count(_root_folder) : 0;
}

// Documents are cheap to reload, so only the most recently opened stay resident
void app_state::evict_unused_documents()
{
	if (!_root_folder) return;

	std::vector<index_item_ptr> evictable;
	collect_evictable_documents(_root_folder, evictable);

	if (evictable.size() <= max_resident_documents) return;

	std::ranges::sort(evictable,
	                  [](const index_item_ptr& l, const index_item_ptr& r) { return l->last_used > r->last_used; });

	for (auto i = max_resident_documents; i < evictable.size(); ++i) evictable[i]->doc.reset();
}

void app_state::update_info_message()
{
	_message_bar_text = view_message_text(doc());

	// Where nothing is open, the ways to open something
	const auto item = active_item();
	const auto& d = doc();
	if (_message_bar_text.empty() && item && item->path.is_empty() && d && d->size() <= 1 && !d->is_modified() &&
	    d->str().empty())
	{
		const auto keys = [this](const command_id id)
		{
			const auto* def = get_commands().find(id);
			return def ? ui::accelerator_text(*def->command) : std::string{};
		};
		_message_bar_text = std::format("Open a file with {} or {}, a folder with {}.",
		                                keys(command_id::nav_quick_open), keys(command_id::file_open),
		                                keys(command_id::file_open_folder));
	}

	update_status();
	invalidate(invalid::doc);
}

void app_state::apply_spell_check_mode(const document_ptr& target_doc) const
{
	if (!target_doc) return;

	switch (_spell_check_mode)
	{
	case spell_check_mode::enabled: target_doc->set_spell_check(true); break;
	case spell_check_mode::disabled: target_doc->set_spell_check(false); break;
	case spell_check_mode::auto_detect:
	default: target_doc->set_spell_check(should_spell_check_path(target_doc->path())); break;
	}
}

void app_state::set_spell_check_mode(const spell_check_mode mode, const bool persist)
{
	_spell_check_mode = mode;
	apply_spell_check_mode(doc());
	if (mode == spell_check_mode::disabled) reset_spell_checker();
	if (persist && _settings) _settings->write("View", "SpellCheck", spell_check_mode_config_value(mode));
}

void app_state::set_focus(const view_focus requested)
{
	auto v = requested;
	// The document pane holds the changes while they show
	if (v == view_focus::text && _changes_shown && _diff_view) v = view_focus::diff;
	else if (v == view_focus::diff && !(_changes_shown && _diff_view)) v = view_focus::text;
	if (_explore_shown && _explore_view && v != view_focus::address) v = view_focus::explore;
	else if (v == view_focus::explore && !(_explore_shown && _explore_view)) v = view_focus::text;
	_focus = _last_focus = v;
	if (_setting_focus) return;
	_setting_focus = true;
	if (v == view_focus::explore && _explore_view) _explore_view->focus();
	else if (v == view_focus::text && _doc_view) _doc_view->focus();
	else if (v == view_focus::diff) _diff_view->focus();
	else if (v == view_focus::list)
	{
		if (is_search(get_mode()) && _search_view) _search_view->focus();
		else if (_changes_panel && _changes_view) _changes_view->focus();
		else if (_files_view) _files_view->focus();
	}
	else if (v == view_focus::address && _address && _address->active()) _address->edit()->focus();
	_setting_focus = false;
	sync_sidebar_nav();
	if (_frame) _frame->invalidate();
}

void app_state::note_focus()
{
	_last_focus = _focus;
}
void app_state::restore_focus() const
{
	const_cast<app_state*>(this)->set_focus(_last_focus);
}

void app_state::focus_changed(const bool has_focus, ui::control* const child)
{
	if (!has_focus)
	{
		note_focus();
		return;
	}
	ui::control* const address = _address ? _address->edit() : nullptr;
	if (_explore_view && child == _explore_view.get()) _focus = view_focus::explore;
	else if (child == _doc_view.get()) _focus = view_focus::text;
	else if (_diff_view && child == _diff_view.get()) _focus = view_focus::diff;
	else if (child == _files_view.get() || child == _search_view.get() ||
	         (_changes_view && child == _changes_view.get()))
		_focus = view_focus::list;
	else if (child && child == address) _focus = view_focus::address;
	else restore_focus();
	// The keyboard leaving the address box ends what was being typed there
	if (_focus != view_focus::address && _address && _address->active()) _address->focus_changed(false);
	_last_focus = _focus;
	sync_sidebar_nav();
}

ui::doc_view* app_state::focused_text_view() const
{
	return _focus == view_focus::text ? _doc_view.get() : nullptr;
}

bool app_state::list_has_focus() const
{
	return _focus == view_focus::list;
}
bool app_state::file_list_has_focus() const
{
	return list_has_focus() && !is_search(get_mode()) && !_changes_panel;
}
bool app_state::search_list_has_focus() const
{
	return list_has_focus() && is_search(get_mode());
}
// The search box, an inline rename box in the file list, or the address box
bool app_state::inline_edit_has_focus() const
{
	return list_has_focus() || _focus == view_focus::address;
}

bool app_state::can_edit_document() const
{
	return !_navigating && !inline_edit_has_focus() && !_changes_shown && is_edit_text(get_mode()) && _active_item &&
	       _active_item->doc && !_active_item->doc->is_read_only();
}

list_view_item_ptr app_state::selected_file_list_item() const
{
	return _files_view ? _files_view->selected_item() : nullptr;
}
list_view_item_ptr app_state::selected_search_list_item() const
{
	return _search_view ? _search_view->selected_item() : nullptr;
}

bool app_state::can_copy_current_focus() const
{
	if (const auto view = focused_text_view()) return view->can_copy_text();
	if (list_has_focus())
	{
		if (is_search(get_mode()))
		{
			const auto item = selected_search_list_item();
			return item && hit_src(item) != nullptr;
		}
		if (_changes_panel && _changes_view)
		{
			const auto item = _changes_view->selected_item();
			const auto row = item ? item->as<change_row>() : nullptr;
			return row && !row->path.is_empty();
		}
		const auto item = selected_file_list_item();
		return item && src_of(item) != nullptr;
	}
	return false;
}

bool app_state::can_delete_current_focus() const
{
	if (const auto view = focused_text_view()) return view->can_delete_text();
	if (file_list_has_focus())
	{
		const auto source = src_of(selected_file_list_item());
		return source && source != root_item() && _files_view && _files_view->is_single_row_selected();
	}
	return false;
}

bool app_state::copy_current_focus_to_clipboard() const
{
	if (const auto view = focused_text_view()) return view->copy_text_to_clipboard();
	// Every row a Shift-click or Shift+arrow selected, each as the path it stands for
	if (const auto* list = focused_list_view(); list && can_copy_current_focus())
	{
		const auto text = list->selected_rows_text();
		return !text.empty() && platform::set_clipboard(text);
	}
	return false;
}

bool app_state::delete_current_focus()
{
	if (const auto view = focused_text_view()) return view->delete_selected_text();
	if (file_list_has_focus())
	{
		const auto source = src_of(selected_file_list_item());
		if (!source || source == root_item()) return false;
		const bool was_deleted = source->is_deleted;
		delete_item(source);
		return !was_deleted && source->is_deleted;
	}
	return false;
}

index_item_ptr app_state::target_item() const
{
	if (file_list_has_focus() && _files_view && _files_view->is_single_row_selected())
		if (const auto source = src_of(selected_file_list_item()); source && !source->path.is_empty()) return source;
	const auto item = active_item();
	return item && !item->path.is_empty() && item->path.is_save_valid() ? item : nullptr;
}

core::file_path app_state::target_path() const
{
	const auto item = target_item();
	return item ? item->path : core::file_path{};
}

void app_state::copy_target_path(const bool relative)
{
	copy_item_path(target_item(), relative);
}

void app_state::copy_item_path(const index_item_ptr& item, const bool relative)
{
	if (!item) return;
	auto text = item->path.str();
	const auto& root = root_item() ? root_item()->path.str() : std::string{};
	if (relative && !root.empty() && workspace::contains(root_item()->path, item->path) && text.size() > root.size())
		text = text.substr(root.size() + (core::is_path_sep(root.back()) ? 0 : 1));
	if (!text.empty() && platform::set_clipboard(text)) set_message(std::format("Copied {}", text));
}

void app_state::reveal_item(const index_item_ptr& item)
{
	if (!item || item->path.is_empty()) return;
	if (item->is_folder) platform::show_in_file_browser(core::folder_path{item->path.str()});
	else platform::show_in_file_browser(item->path);
}

bool app_state::can_rename_target() const
{
	const auto item = target_item();
	return item && item != root_item() && !(_files_view && _files_view->is_renaming());
}

void app_state::rename_target()
{
	const auto item = target_item();
	if (!item || !_files_view) return;
	// The browser renames in place, so it shows the files, with the row in view
	if (is_search(get_mode())) set_mode(with_search(get_mode(), false));
	_files_view->select_index_item(item);
	set_focus(view_focus::list);
	_files_view->begin_selected_rename();
}

void app_state::new_folder_here()
{
	const auto item = target_item();
	auto folder = item ? (item->is_folder ? item->path : core::file_path{item->path.folder()}) : save_folder();
	if (folder.is_empty() || !platform::is_directory(folder)) folder = save_folder();
	const auto made = create_new_folder(folder);
	if (!made)
	{
		set_message(std::format("A folder could not be made in {}.", folder.str()));
		return;
	}

	// Named in place, as soon as the index holds it
	refresh_index(root_item()->path, [this, path = made.path]
	{
		const auto created = find_item_recursively(root_item(), path);
		if (!created || !_files_view) return;
		if (is_search(get_mode())) set_mode(with_search(get_mode(), false));
		_files_view->populate();
		_files_view->select_index_item(created);
		set_focus(view_focus::list);
		_files_view->begin_selected_rename();
	});
}

void app_state::update_styles()
{
	_styles.list_font.family = "Calibri";
	_styles.list_font.size = static_cast<int>(_styles.list_font_height);
	_styles.text_font.family = "Consolas";
	_styles.text_font.size = static_cast<int>(_styles.text_font_height);
	_styles.padding_x = static_cast<int>(5 * _styles.dpi_scale);
	_styles.padding_y = static_cast<int>(5 * _styles.dpi_scale);
	_styles.indent = static_cast<int>(16 * _styles.dpi_scale);
	_styles.edit_box_margin = static_cast<int>(6 * _styles.dpi_scale);
	_styles.edit_box_inner_pad = static_cast<int>(4 * _styles.dpi_scale);
	_styles.list_top_pad = static_cast<int>(4 * _styles.dpi_scale);
	_styles.list_scroll_pad = static_cast<int>(64 * _styles.dpi_scale);
	invalidate(invalid::doc | invalid::files_layout);
}

void app_state::on_zoom(const int delta, const zoom_target target)
{
	const auto zoom = [delta](int& height)
	{
		height = std::clamp(height + delta, min_font_height, max_font_height);
	};
	switch (target)
	{
	case zoom_target::text: zoom(_styles.text_font_height); break;
	case zoom_target::list: zoom(_styles.list_font_height); break;
	}
	update_styles();
	if (_doc_view) _doc_view->send_event(ui::scale_changed_event{});
	if (_diff_view) _diff_view->send_event(ui::scale_changed_event{});
	if (_files_view) _files_view->send_event(ui::scale_changed_event{});
	if (_search_view) _search_view->send_event(ui::scale_changed_event{});
	if (_changes_view) _changes_view->send_event(ui::scale_changed_event{});
	if (_frame) _frame->layout();
}

core::file_path app_state::save_folder() const
{
	if (_active_item && !_active_item->path.is_empty()) return core::file_path{_active_item->path.folder()};
	if (_root_folder && !_root_folder->path.is_empty()) return _root_folder->path;
	return core::file_path{platform::current_directory()};
}

void app_state::set_word_wrap(const bool enabled)
{
	_word_wrap = enabled;
	if (_doc_view) _doc_view->set_word_wrap(enabled);
}

void app_state::set_message(std::string text)
{
	_message_bar_text = std::move(text);
	update_status();
	invalidate(invalid::doc);
}

list_view* app_state::focused_list_view() const
{
	if (!list_has_focus()) return nullptr;
	if (is_search(get_mode())) return _search_view.get();
	if (_changes_panel && _changes_view) return _changes_view.get();
	return _files_view.get();
}

list_view* app_state::focused_edit_box_owner() const
{
	auto* const view = focused_list_view();
	return view && view->has_active_edit_box() ? view : nullptr;
}

void app_state::refresh_index(const core::file_path& root_path, std::function<void()> on_complete,
                              const bool preserve_in_memory_documents)
{
	index_snapshot_map existing;
	if (_root_folder) snapshot_index_items_recursive(existing, _root_folder);

	const bool same_root = !_root_folder || _root_folder->path == root_path;
	const bool preserve = preserve_in_memory_documents && same_root;

	// Taken before any .gitignore is read, so one changed while the tree is read is seen as changed after it
	_indexed_at = core::utc_now().to_int64();
	++_indexing;
	in_background([root_path, existing = std::move(existing)] { return load_index(root_path, existing); },
	              [this, preserve, on_complete = std::move(on_complete)](const index_item_ptr& new_root)
	{
		--_indexing;
		// Re-attach in-memory documents that are not on disk. Done on the UI thread
		// because it walks and mutates live index items.
		if (preserve && _root_folder)
		{
			std::unordered_map<core::file_path, index_item_ptr, core::ihash> old_items;
			map_index_items_recursive(old_items, _root_folder);

			std::unordered_map<core::file_path, index_item_ptr, core::ihash> new_paths;
			map_index_items_recursive(new_paths, new_root);

			for (const auto& [path, item] : old_items)
			{
				if (!item->doc || item->is_folder || item->is_deleted || new_paths.contains(path)) continue;

				const auto folder = path.folder();
				const auto parent_path = folder.is_root() ? core::file_path{folder}
				                                          : core::file_path{folder.parent(), folder.name()};
				auto parent = find_item_recursively(new_root, parent_path);
				if (!parent) parent = new_root;
				add_child_sorted(parent, item);
			}

			// A workspace's folder listed as it was opened is listed again, and so is each opened inside it: the
			// folder browser still shows them open
			const auto relist = [&](const auto& self, const index_item_ptr& folder) -> void
			{
				for (const auto& child : folder->children)
				{
					if (!child->is_folder) continue;
					if (child->lazy)
					{
						const auto old = old_items.find(child->path);
						if (old == old_items.end() || old->second->lazy) continue;
						list_folder(child);
					}
					self(self, child);
				}
			};
			relist(relist, new_root);
		}

		keep_item_in_tree(new_root, _active_item);
		set_root(new_root);
		note_content_changed();
		remember_root_folder(root_item()->path);
		refresh_git();
		rebuild_cpp_index();
		detect_projects();
		update_breadcrumbs();
		invalidate(invalid::files_layout | invalid::files_populate | invalid::changes_populate |
		           invalid::sidebar_overview | invalid::explore_model);

		// The new tree carries no results, so the search being shown would empty
		if (!_pending_search_text.empty()) run_pending_search();

		if (on_complete) on_complete();
	});
}

void app_state::execute_search(const std::string& text, std::function<void()> on_complete)
{
	// A longer query can only match where the previous one did, so while the tree is
	// unchanged each extra keystroke rescans the previous hits instead of the folder
	const bool narrow = !_searched_text.empty() && _searched_generation == _content_generation &&
	                    text.size() > _searched_text.size() && text.starts_with(_searched_text);

	std::vector<search_input> inputs;

	if (narrow)
	{
		const path_set previous_matches(_searched_matches.begin(), _searched_matches.end());
		collect_search_inputs(_root_folder->children, inputs, &previous_matches);
	}
	else
	{
		collect_search_inputs(_root_folder->children, inputs);
	}

	const auto generation = _search_generation->fetch_add(1) + 1;
	const auto content_generation = _content_generation;
	auto reverse = narrow ? idx::reverse_index_ptr{} : _reverse_index;
	// A file changed since the index was built may now match where its trigrams say it cannot
	std::vector<core::file_path> live_edit_paths;
	if (reverse && text.size() >= 3) live_edit_paths = all_changed_files();

	// The worker reads the latest search through the block it shares, so a newer one stops it;
	// trigram pruning runs off the UI thread so huge multi-repo workspaces stay instant on keystrokes.
	auto search = [inputs = std::move(inputs), text, generation, latest = _search_generation,
	               reverse = std::move(reverse), live_edit_paths = std::move(live_edit_paths)]() mutable
	{
		if (reverse && text.size() >= 3)
		{
			if (const auto candidates = reverse->candidate_files_for_substring(text))
			{
				std::unordered_set<std::string, core::ihash, core::ieq> allowed;
				allowed.reserve(candidates->size() + live_edit_paths.size());
				for (const uint32_t fid : *candidates)
					if (fid < reverse->files.size()) allowed.insert(reverse->files[fid].str());
				for (const auto& p : live_edit_paths) allowed.insert(p.str());

				std::erase_if(inputs, [&](const search_input& in)
				{
					if (!in.lines.empty()) return false;
					if (code::language_of(in.path.str()) == code::source_lang::none) return false;
					if (!reverse->contains_file(in.path)) return false;
					return !allowed.contains(in.path.str());
				});
			}
		}
		return perform_search(inputs, text, [&latest, generation] { return latest->load() != generation; });
	};
	in_background(std::move(search), [this, generation, content_generation, text,
	                                  on_complete = std::move(on_complete)](const search_results_map& results)
	{
		if (_search_generation->load() != generation) return; // a newer search has superseded this one

		apply_search_results(_root_folder->children, results);

		_search_shown = generation;
		_searched_text = text;
		_searched_generation = content_generation;
		_searched_matches.clear();
		_searched_matches.reserve(results.size());
		for (const auto& entry : results) _searched_matches.push_back(entry.first);

		if (on_complete) on_complete();
	});
}

void app_state::on_search(const std::string& text)
{
	_pending_search_text = text;

	// Coalesce keystrokes so a full-tree scan is not queued per character
	if (_frame)
	{
		_search_due_ms = core::now_ms() + search_debounce_ms;
		platform::set_frame_delay(search_tick);
		return;
	}

	run_pending_search();
}

void app_state::run_pending_search()
{
	execute_search(_pending_search_text, [this]() { _search_view->populate(); });
}

void app_state::set_mode(const view_mode m)
{
	const auto previous_focus = _focus;
	doc_view_ptr new_view;
	if (get_mode() != m && view_content_of(get_mode()) != view_content_of(m))
		new_view = create_doc_view_for_mode(*this, m);
	_mode = m;
	if (new_view)
	{
		new_view->set_buffer(active_item()->doc, highlight_for(active_item()->doc));
		if (view_content_of(m) == view_content::edit_text) new_view->set_word_wrap(_word_wrap);
		_doc_view = std::move(new_view);
		_doc_view->scroll_to_top();
	}
	else if (_doc_view)
	{
		_doc_view->set_buffer(active_item()->doc, highlight_for(active_item()->doc));
	}
	place_panes();
	if (_files_view && active_item() &&
	    (!src_of(_files_view->selected_item()) || src_of(_files_view->selected_item()) != active_item()))
		_files_view->select_index_item(active_item());
	invalidate(invalid::doc | invalid::windows);
	if (_frame)
	{
		_frame->layout();
		set_focus(previous_focus);
	}
}

void app_state::toggle_search_mode()
{
	const auto entering = !is_search(get_mode());
	if (entering) _changes_panel = false;
	set_mode(with_search(get_mode(), entering));
	if (entering) set_focus(view_focus::list);
}

app_state::search_results_map app_state::perform_search(const std::vector<search_input>& inputs,
                                                        const std::string& text,
                                                        const std::function<bool()>& is_cancelled)
{
	search_results_map results;
	if (inputs.empty() || text.empty()) return results;

	const auto hw = std::thread::hardware_concurrency();
	const size_t workers = inputs.size() < 64 ? 1u : std::clamp<size_t>(hw ? hw : 4u, 2u, 8u);

	if (workers == 1)
	{
		int total = 0;
		for (const auto& input : inputs)
		{
			if (total >= max_search_results) break;
			if (is_cancelled && is_cancelled()) break;

			auto file_results = search_file_results(input, text);
			if (total + static_cast<int>(file_results.size()) > max_search_results)
				file_results.resize(max_search_results - total);
			total += static_cast<int>(file_results.size());
			if (!file_results.empty()) results[input.path] = std::move(file_results);
		}
		return results;
	}

	struct file_hit
	{
		size_t index = 0;
		std::vector<search_result> hits;
	};
	std::vector<std::vector<file_hit>> per_worker(workers);
	std::atomic<size_t> cursor{0};
	std::atomic<int> approx_total{0};
	std::vector<std::thread> threads;
	threads.reserve(workers);

	for (size_t w = 0; w < workers; ++w)
	{
		threads.emplace_back([&, w]
		{
			for (;;)
			{
				if (approx_total.load(std::memory_order_relaxed) >= max_search_results) break;
				if (is_cancelled && is_cancelled()) break;
				const size_t start = cursor.fetch_add(8, std::memory_order_relaxed);
				if (start >= inputs.size()) break;
				const size_t end = std::min(start + 8, inputs.size());
				for (size_t i = start; i < end; ++i)
				{
					if (approx_total.load(std::memory_order_relaxed) >= max_search_results) break;
					if (is_cancelled && is_cancelled()) break;
					auto hits = search_file_results(inputs[i], text);
					if (!hits.empty())
					{
						approx_total.fetch_add(static_cast<int>(hits.size()), std::memory_order_relaxed);
						per_worker[w].push_back({i, std::move(hits)});
					}
				}
			}
		});
	}
	for (auto& t : threads) t.join();

	std::vector<file_hit> all;
	for (auto& b : per_worker)
		for (auto& fh : b) all.push_back(std::move(fh));
	std::ranges::sort(all, [](const file_hit& a, const file_hit& b) { return a.index < b.index; });

	int total = 0;
	for (auto& fh : all)
	{
		if (total >= max_search_results) break;
		if (total + static_cast<int>(fh.hits.size()) > max_search_results) fh.hits.resize(max_search_results - total);
		total += static_cast<int>(fh.hits.size());
		results[inputs[fh.index].path] = std::move(fh.hits);
	}
	return results;
}

void app_state::copy_files_to_folder(const std::vector<core::file_path>& sources, const core::file_path& dest_folder)
{
	if (sources.empty() || dest_folder.is_empty()) return;
	core::file_path first_copied;
	for (const auto& src : sources)
	{
		if (platform::is_directory(src)) continue;
		const auto dest = core::folder_path{dest_folder.str()}.combine_file(src.name());
		if (platform::exists(dest))
		{
			const auto id = ask(std::format("'{}' already exists. Overwrite?", std::string(dest.name().sv())), 2);
			if (id != static_cast<int>(platform::message_box_result::yes)) continue;
		}
		if (!platform::copy_file(src, dest, false, true).success()) continue;
		if (first_copied.is_empty()) first_copied = dest;
	}
	refresh_index(root_item()->path, [this, first_copied]
	{
		invalidate(invalid::files_populate);
		if (!first_copied.is_empty()) load_doc(first_copied);
	});
}

namespace
{
	// Whether item is target or holds it, however deep
	bool holds_item(const index_item_ptr& item, const index_item_ptr& target)
	{
		if (!item || !target) return false;
		if (item == target) return true;
		return std::ranges::any_of(item->children,
		                           [&](const index_item_ptr& child) { return holds_item(child, target); });
	}

	void count_unsaved(const index_item_ptr& item, int& count)
	{
		if (item->doc && item->doc->is_modified()) ++count;
		for (const auto& child : item->children) count_unsaved(child, count);
	}

	void mark_deleted(const index_item_ptr& item)
	{
		item->is_deleted = true;
		for (const auto& child : item->children) mark_deleted(child);
	}

	// A file or folder that moved: its own path, everything below it, and the documents open there
	void retarget_item(const index_item_ptr& item, const core::file_path& path)
	{
		item->path = path;
		item->name = std::string(path.name().sv());
		if (item->doc) item->doc->path(path);
		for (const auto& child : item->children)
			retarget_item(child, core::folder_path{path.str()}.combine_file(child->name));
	}
}

void app_state::delete_item(const index_item_ptr& item)
{
	if (!item || item->path.is_empty() || item == root_item()) return;
	const auto wastebasket = platform::wastebasket_name();
	const auto removed = [&]
	{
		// In-memory or unsaved documents have no disk file to recycle
		if (remove_child_recursive(root_item(), item))
		{
			mark_deleted(item);
			invalidate(invalid::files_populate);
		}
	};

	if (item->is_folder)
	{
		const auto folder = core::folder_path{item->path.str()};
		const bool permanent = !platform::can_recycle({}, {folder});
		auto unsaved = 0;
		count_unsaved(item, unsaved);
		const auto lost = unsaved == 0 ? std::string{}
		                               : std::format("\n\n{} unsaved document{} in it will be lost.", unsaved,
		                                             unsaved == 1 ? "" : "s");
		const auto question = permanent ? std::format("'{}' cannot be moved to the {}. Delete the folder and "
		                                              "everything in it permanently?{}",
		                                              item->name, wastebasket, lost)
		                                : std::format("Move the folder '{}' and everything in it to the {}?{}",
		                                              item->name, wastebasket, lost);
		if (ask(question, 2) != static_cast<int>(platform::message_box_result::yes)) return;
		if (holds_item(item, active_item())) select_alternative();
		const auto mode = permanent ? platform::delete_mode::recycle_where_possible
		                            : platform::delete_mode::recycle_only;
		if (!platform::delete_items({}, {folder}, mode).success())
		{
			set_message(std::format("The folder '{}' could not be deleted.", item->name));
			return;
		}
		removed();
		return;
	}

	const bool exists_on_disk = item->path.is_save_valid() && platform::exists(item->path);
	// What the wastebasket cannot take is destroyed only once that has been agreed to here, as nothing else asks
	const bool permanent = exists_on_disk && !platform::can_recycle({item->path}, {});
	std::string question;
	if (!exists_on_disk) question = std::format("Delete unsaved document '{}' ?", item->name);
	else if (permanent)
		question = std::format("'{}' cannot be moved to the {}. Delete it permanently?", item->name, wastebasket);
	else question = std::format("Move '{}' to the {}?", item->name, wastebasket);
	const auto id = ask(question, 2);
	if (id != static_cast<int>(platform::message_box_result::yes)) return;
	// If deleting the active document, switch away first
	if (active_item() == item) select_alternative();
	// A file that was to go to the wastebasket is left where it is when it cannot, never destroyed instead
	const auto mode = permanent ? platform::delete_mode::recycle_where_possible : platform::delete_mode::recycle_only;
	if (exists_on_disk && !platform::delete_items({item->path}, {}, mode).success())
	{
		set_message(std::format("'{}' could not be deleted.", item->name));
		return;
	}
	removed();
}

create_path_result app_state::create_new_file(const core::file_path& new_path, std::string content)
{
	if (new_path.is_empty()) return {};
	const auto unique_path = make_unique_child_path(root_item(), new_path, true);
	auto d = std::make_shared<document>(*this, content, true);
	d->path(unique_path);
	apply_spell_check_mode(d);
	auto item = std::make_shared<index_item>(unique_path, std::string(unique_path.name().sv()), false, d);
	const auto parent_folder = unique_path.folder();
	const auto parent_path = parent_folder.is_root() ? core::file_path{parent_folder}
	                                                 : core::file_path{parent_folder.parent(), parent_folder.name()};
	auto parent = find_item_recursively(root_item(), parent_path);
	if (!parent) parent = _root_folder;
	add_child_sorted(parent, item);
	// A new file is made to be written in
	if (_navigating) set_navigating(false);
	set_active_item(item);
	invalidate(invalid::files_populate);
	return {true, unique_path, std::string(unique_path.name().sv())};
}

void app_state::rename_item(const index_item_ptr& item, const std::string& new_name)
{
	if (!item || new_name.empty() || item == root_item()) return;
	if (!is_valid_item_name(new_name))
	{
		platform::message_box(nullptr, std::format("'{}' is not a valid name.", new_name), g_app_name,
		                      {platform::message_box_buttons::ok, platform::message_box_icon::warning});
		return;
	}
	const auto old_path = item->path;
	const auto new_path = old_path.folder().combine_file(new_name);
	if (old_path == new_path) return;
	const auto conflicting_item = find_item_recursively(root_item(), new_path);
	// A change of case alone is the same name to Windows, and still a rename
	const auto same_name = core::icmp(old_path.str(), new_path.str()) == 0;
	if (!same_name && ((conflicting_item && conflicting_item != item) || platform::exists(new_path) ||
	                   platform::is_directory(new_path)))
	{
		platform::message_box(nullptr, std::format("A file or folder named '{}' already exists.", new_name), g_app_name,
		                      {platform::message_box_buttons::ok, platform::message_box_icon::warning});
		return;
	}
	// A document never saved has no file to move: it takes the new name, and is saved under it
	const auto on_disk = item->is_folder || platform::exists(old_path);
	if (!on_disk && !item->doc)
	{
		set_message(std::format("'{}' is no longer on disk.", item->name));
		return;
	}
	const auto moved = !on_disk ? platform::file_op_result{}
	                   : item->is_folder
	                       ? platform::move_file(core::folder_path{old_path.str()}, core::folder_path{new_path.str()})
	                       : platform::move_file(old_path, new_path, false);
	if (on_disk && !moved.success())
	{
		platform::message_box(nullptr, std::format("Failed to rename '{}'.", item->name), g_app_name,
		                      {platform::message_box_buttons::ok, platform::message_box_icon::warning});
		return;
	}
	// The item, what it holds and the documents open there all keep their place in the tree
	retarget_item(item, new_path);
	sort_index_children(find_parent_item(root_item(), item));
	invalidate(invalid::files_populate | invalid::app_title);
	update_breadcrumbs();
	if (const auto repo = workspace::repository_of(_repos, new_path); repo >= 0)
		refresh_git(_repos[static_cast<size_t>(repo)].path);
}

bool app_state::move_items(const std::vector<index_item_ptr>& items, const index_item_ptr& folder)
{
	if (!folder || !folder->is_folder || items.empty()) return false;

	auto moved_any = false;
	index_item_ptr last;
	for (const auto& item : items)
	{
		// Nowhere it is already, and never into itself or below it
		if (!item || item == root_item() || holds_item(item, folder) || find_parent_item(root_item(), item) == folder)
			continue;
		const auto destination = core::folder_path{folder->path.str()}.combine_file(item->name);
		if (platform::exists(destination) || platform::is_directory(destination))
		{
			set_message(std::format("'{}' already holds something named '{}'.", folder->name, item->name));
			continue;
		}
		// A document never saved moves as the unsaved document it is
		const auto on_disk = item->is_folder || platform::exists(item->path);
		if (on_disk)
		{
			const auto result = item->is_folder ? platform::move_file(core::folder_path{item->path.str()},
			                                                          core::folder_path{destination.str()})
			                                    : platform::move_file(item->path, destination, true);
			if (!result.success())
			{
				set_message(std::format("'{}' could not be moved.", item->name));
				continue;
			}
		}
		remove_child_recursive(root_item(), item);
		retarget_item(item, destination);
		// A folder listed a level at a time finds the item when it is next opened
		if (!folder->lazy) add_child_sorted(folder, item);
		last = item;
		moved_any = true;
	}

	if (!moved_any) return false;
	invalidate(invalid::files_populate | invalid::app_title);
	// What moved shows where it went, its folder opened
	if (_files_view && last && !folder->lazy)
	{
		_files_view->populate();
		_files_view->select_index_item(last);
	}
	update_breadcrumbs();
	refresh_git();
	return true;
}

create_path_result app_state::create_new_folder(const core::file_path& folder)
{
	if (folder.is_empty()) return {};
	const auto new_path = make_unique_child_path(root_item(),
	                                             core::folder_path{folder.str()}.combine_file("new-folder"), true);
	if (!platform::create_folder(core::folder_path{new_path.str()}).success()) return {};
	invalidate(invalid::index);
	return {true, new_path, std::string(new_path.name().sv())};
}

void app_state::on_window_paint(render::draw_context& dc)
{
	if (_root_element) _root_element->render(dc, {});
}

void app_state::visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit)
{
	if (_root_element) visit(*_root_element, {});
}

void app_state::on_window_destroy()
{
	_frame.reset();
}

platform::drop_effect app_state::drag_over(const platform::clipboard_data& data, platform::key_state,
                                           core::pointi /*loc*/)
{
	if (data.drop_paths().empty()) return platform::drop_effect::none;
	return platform::drop_effect::copy;
}

platform::drop_effect app_state::drag_drop(platform::clipboard_data& data, platform::key_state, core::pointi loc)
{
	const auto paths = data.drop_paths();
	if (paths.empty()) return platform::drop_effect::none;
	if (_files_view && _files_view->bounds.contains(loc))
	{
		copy_files_to_folder(paths, _files_view->get_save_folder(_files_view->selected_item()));
		return platform::drop_effect::copy;
	}
	load_doc(paths.front());
	return platform::drop_effect::copy;
}

app_state::pane_bounds app_state::layout_bounds(const core::recti& bounds) const
{
	pane_bounds result;
	// The divider is the sidebar's scrollbar column, half each side of the split, and the sidebar holds all of it
	const auto column = core::round(render::measure_context::base_scroll_width * _styles.dpi_scale);
	const auto panel_split = bounds.left + static_cast<int>(bounds.width() * _panel_splitter._ratio);
	const auto column_right = std::clamp(panel_split + column - column / 2, bounds.left,
	                                     std::max(bounds.left, bounds.right));
	result.panel = {bounds.left, bounds.top, column_right, bounds.bottom};
	result.document = {column_right, bounds.top, bounds.right, bounds.bottom};
	return result;
}

void app_state::save_config() const
{
	if (!_settings) return;
	if (_frame)
	{
		auto settings = _settings;
		// Save window position
		_frame->save_placement(settings);
	}
	// Save font sizes
	_settings->write("Font", "TextSize", _styles.text_font_height);
	_settings->write("Font", "ListSize", _styles.list_font_height);
	// The splitter's place for each panel, the one shown as it is dragged now
	auto panel_ratio = _panel_splitter._ratio;
	auto review_ratio = _review_splitter._ratio;
	if (_panel_element) (_changes_panel ? review_ratio : panel_ratio) = _panel_element->ratio();
	_settings->write("Splitter", "PanelRatio", panel_ratio);
	_settings->write("Splitter", "ReviewRatio", review_ratio);
	_settings->write("View", "SidebarOverview", _sidebar_overview_visible);
	_settings->write("View", "ProjectsExpanded", _projects_expanded);
	_settings->write("Review", "CheckDependenciesOnline", _check_dependencies_online);
	_settings->write("Help", "SendCrashReports", _send_crash_reports);
	// A project's own run command, where the user changed the one Rethinkify worked out
	{
		size_t idx = 0;
		for (const auto& [folder, command] : _run_overrides)
		{
			if (idx >= 32) break;
			++idx;
			_settings->write("Projects", std::format("Folder{}", idx), folder);
			_settings->write("Projects", std::format("Run{}", idx), command);
		}
		_settings->write("Projects", "Count", static_cast<int>(idx));
	}
	_settings->write("View", "WordWrap", _word_wrap);
	_settings->write("View", "Navigate", _navigating);
	_settings->write("View", "SpellCheck", spell_check_mode_config_value(_spell_check_mode));
	// Save current root folder and document
	if (root_item() && !root_item()->path.is_empty()) _settings->write("Recent", "Folder", root_item()->path.str());
	for (size_t i = 0; i < max_recent_root_folders; ++i)
	{
		_settings->write("RecentFolders", recent_root_folder_config_key(i),
		                 i < _recent_root_folders.size() ? _recent_root_folders[i].str() : std::string{});
		_settings->write("RecentFolders", recent_root_document_config_key(i),
		                 i < _recent_root_documents.size() ? _recent_root_documents[i].str() : std::string{});
	}
	// Quick open lists what was opened recently, before anything is typed
	for (size_t i = 0; i < saved_recent_files; ++i)
		_settings->write("RecentFiles", std::format("File{}", i + 1),
		                 i < _recent_files.size() ? _recent_files[i].str() : std::string{});
	const auto active = active_item();
	if (active && !active->path.is_empty() && active->path.is_save_valid())
		_settings->write("Recent", "Document", active->path.str());
}

void app_state::remember_root_folder(const core::file_path& folder, const core::file_path& document)
{
	if (folder.is_empty()) return;

	core::file_path remembered_document = document;
	for (size_t i = 0; i < _recent_root_folders.size(); ++i)
	{
		if (_recent_root_folders[i] == folder)
		{
			if (remembered_document.is_empty() && i < _recent_root_documents.size())
				remembered_document = _recent_root_documents[i];
			_recent_root_folders.erase(_recent_root_folders.begin() + static_cast<ptrdiff_t>(i));
			if (i < _recent_root_documents.size())
				_recent_root_documents.erase(_recent_root_documents.begin() + static_cast<ptrdiff_t>(i));
			break;
		}
	}

	_recent_root_folders.insert(_recent_root_folders.begin(), folder);
	_recent_root_documents.insert(_recent_root_documents.begin(), remembered_document);
	if (_recent_root_folders.size() > max_recent_root_folders) _recent_root_folders.resize(max_recent_root_folders);
	if (_recent_root_documents.size() > max_recent_root_folders) _recent_root_documents.resize(max_recent_root_folders);
}

void app_state::remember_root_document(const core::file_path& folder, const core::file_path& document)
{
	if (folder.is_empty() || document.is_empty()) return;

	for (size_t i = 0; i < _recent_root_folders.size(); ++i)
	{
		if (_recent_root_folders[i] == folder)
		{
			if (i >= _recent_root_documents.size()) _recent_root_documents.resize(i + 1);
			_recent_root_documents[i] = document;
			return;
		}
	}

	remember_root_folder(folder, document);
}

void app_state::restore_recent_root_folders(const std::span<const recent_root_entry> entries)
{
	// Each entry is pushed to the front, so replay oldest first to end up most-recent-first
	for (auto i = entries.size(); i > 0; --i)
	{
		const auto& entry = entries[i - 1];
		if (!entry.folder.is_empty()) remember_root_folder(entry.folder, entry.document);
	}
}

//
// The workspace
//

void app_state::set_root(const index_item_ptr& root)
{
	if (!_root_folder || !root || _root_folder->path != root->path)
	{
		_back.clear();
		_forward.clear();
		_indexed_external_headers.clear();
		_changed_file_symbols.clear();
		clear_review_state();
		_projects.clear();
		if (_files_view) _files_view->clear_filter();
		if (_git) _git->cancel_all();
		if (_git_history) _git_history->cancel_all();
	}

	++_cpp_index_generation;
	_cpp_index.reset();
	_reverse_index.reset();
	_symbols.reset();
	_goto_word.clear();
	_root_folder = root;

	// What git and CMake said of a repository it held before is kept until they are asked again
	auto repos = root ? workspace::find_repositories(root->path) : std::vector<repository>{};
	for (auto& r : repos)
	{
		if (const auto* old = find_repository(r.path))
		{
			r.status = old->status;
			r.status_known = old->status_known;
			r.history = old->history;
			r.history_known = old->history_known;
			r.cmake_loaded = old->cmake_loaded;
			r.presets_time = old->presets_time;
			r.cmake_project = old->cmake_project;
		}
	}
	_repos = std::move(repos);
	++_tree_generation;
	// The status bar names the folder
	update_bars();
	watch_root();
	invalidate(invalid::sidebar_overview | invalid::explore_model);
}

repository* app_state::find_repository(const core::file_path& path)
{
	const auto found = std::ranges::find_if(_repos, [&](const repository& r) { return r.path == path; });
	return found == _repos.end() ? nullptr : &*found;
}

const repository* app_state::target_repository() const
{
	if (_repos.size() == 1) return &_repos.front();
	const auto item = active_item();
	if (!item || item->path.is_empty()) return nullptr;
	const auto i = workspace::repository_of(_repos, item->path);
	return i < 0 ? nullptr : &_repos[static_cast<size_t>(i)];
}

const repository* app_state::repository_of(const core::file_path& path) const
{
	const auto i = workspace::repository_of(_repos, path);
	return i < 0 ? nullptr : &_repos[static_cast<size_t>(i)];
}

void app_state::refresh_git(const core::file_path& repo)
{
	const auto any = std::ranges::any_of(_repos, [](const repository& r) { return r.git; });
	if (!any) return;

	// On mega-workspaces (> 20 repos, e.g. C:\code containing huge monorepos), avoid launching `git status`
	// across dozens of repos at startup; only query the active repository on demand (or explicit repo refreshes).
	core::file_path target = repo;
	if (target.is_empty() && _repos.size() > 20)
	{
		if (const auto* active = target_repository(); active && active->git) target = active->path;
		else return;
	}

	if (!_git)
	{
		if (!_git_searched)
		{
			_git_searched = true;
			_git_path = platform::find_executable("git");
		}
		if (_git_path.is_empty()) return;

		_git = std::make_unique<git::status_runner>();
		_git->spawn = spawn_git;
		_git->git = _git_path;
		_git->on_status = [this](const core::file_path& path, const std::optional<git::status>& status)
		{
			on_git_status(path, status);
		};
	}

	_git_refreshed_ms = core::now_ms();

	for (const auto& r : _repos)
		if (r.git && (target.is_empty() || r.path == target)) _git->queue(r.path);
}

void app_state::on_git_status(const core::file_path& repo, const std::optional<git::status>& status)
{
	auto* r = find_repository(repo);
	if (!r) return;

	const auto previous_head = r->status.head_oid;
	r->status_known = status.has_value();
	if (status) r->status = *status;

	// Once git status confirms the repository is readable, load bounded read-only commit history eagerly for
	// ordinary workspaces (<= 20 repos) and lazily on Explore open for mega-workspaces (e.g. C:\code). A commit made
	// since moves HEAD, so the history the timeline, trends and a checkpoint read is read again.
	if (status && !r->history_known && _repos.size() <= 20) refresh_git_history(repo);
	else if (status && r->history_known && !previous_head.empty() && previous_head != status->head_oid)
		refresh_git_history(repo);

	// HEAD may have moved, by a commit made elsewhere: the changes shown are read again
	if (_changes_shown && !_changes_against_disk && _changes_item && workspace::contains(repo, _changes_item->path))
		refresh_changes();

	// Asked for at once rather than at the next idle, so whoever waits on git sees the review due as git finishes
	if (status) request_review();
	invalidate(invalid::files_populate | invalid::changes_populate | invalid::sidebar_overview |
	           invalid::explore_model);
	update_bars();
}

std::vector<ui::list_cell> app_state::row_cells(const index_item_ptr& item) const
{
	if (!item || item->path.is_empty()) return {};
	// A document kept open after its file went from the disk is marked as git marks a file deleted, tracked or not
	const auto deleted = [&]
	{
		return item->missing_on_disk ? std::vector{ui::list_cell{"D", git_colors::of('D')}}
		                             : std::vector<ui::list_cell>{};
	};
	const auto index = workspace::repository_of(_repos, item->path);
	if (index < 0) return deleted();
	const auto& repo = _repos[static_cast<size_t>(index)];
	if (!repo.status_known) return deleted();

	const auto& status = repo.status;
	const auto lines = [](const int added, const int removed)
	{
		return std::pair{added > 0 ? ui::list_cell{std::format("+{}", added), git_colors::added} : ui::list_cell{},
		                 removed > 0 ? ui::list_cell{std::format("\xE2\x88\x92{}", removed), git_colors::removed}
		                             : ui::list_cell{}};
	};

	// A repository's row: its branch, and what changed in it
	if (item->path == repo.path)
	{
		const auto* total = status.folder({});
		const auto [added, removed] = total ? lines(total->added, total->removed) : lines(0, 0);
		return {ui::list_cell{status.branch, git_colors::branch}, added, removed,
		        status.changes() > 0 ? ui::list_cell{std::to_string(status.changes()), git_colors::modified}
		                             : ui::list_cell{}};
	}

	auto relative = item->path.str().substr(std::min(item->path.str().size(), repo.path.str().size() + 1));
	std::ranges::replace(relative, '\\', '/');

	if (item->is_folder)
	{
		// An untracked folder is one change, which git names with the folder alone
		if (const auto* untracked = status.find(relative + "/"); untracked && untracked->code == 'U')
			return {ui::list_cell{}, ui::list_cell{}, ui::list_cell{"U", git_colors::of('U')}};
		if (const auto* folder = status.folder(relative))
		{
			const auto [added, removed] = lines(folder->added, folder->removed);
			// The counts say something below changed; where there are none - files new to git - a dot says so, as
			// VS Code's explorer marks a folder
			const auto counted = folder->added + folder->removed > 0;
			return {added, removed, counted ? ui::list_cell{} : ui::list_cell{"\xE2\x80\xA2", git_colors::modified}};
		}
		return {};
	}

	const auto* file = status.find(relative);
	if (!file) return deleted();
	const auto [added, removed] = lines(file->added, file->removed);
	// A file's counts say it was modified, so only another change - new, renamed, untracked - is spelled out
	const auto counted = file->added + file->removed > 0;
	return {added, removed,
	        file->code == 'M' && counted ? ui::list_cell{}
	                                     : ui::list_cell{std::string(1, file->code), git_colors::of(file->code)}};
}

void app_state::list_folder(const index_item_ptr& folder)
{
	if (!folder || !folder->is_folder || !folder->lazy) return;

	folder->lazy = false;
	// A document already open in it - opened before the folder was, or kept as the tree was read again - stays the
	// item it is, and one whose file has gone stays too
	auto open = std::exchange(folder->children, {});
	std::erase_if(open, [](const index_item_ptr& item) { return item->is_folder || !item->doc; });
	const auto contents = platform::iterate_file_items(core::folder_path{folder->path.str()}, false);

	for (const auto& f : contents.folders)
	{
		if (core::icmp(f.name.sv(), ".git") == 0) continue;
		auto item = std::make_shared<index_item>(core::folder_path{folder->path.str()}.combine_file(f.name.sv()),
		                                         std::string(f.name.sv()), true);
		// Listed a level at a time, as each is opened
		item->lazy = true;
		folder->children.push_back(std::move(item));
	}

	for (const auto& f : contents.files)
	{
		const auto path = core::file_path{f.folder, f.name};
		if (std::ranges::any_of(open, [&](const index_item_ptr& item) { return item->path == path; })) continue;
		auto item = std::make_shared<index_item>(path, std::string(f.name.sv()), false);
		item->file_size = f.attributes.size;
		item->modified_time = f.attributes.modified;
		folder->children.push_back(std::move(item));
	}
	folder->children.insert(folder->children.end(), open.begin(), open.end());

	sort_children(folder);
	invalidate(invalid::files_populate);
}

//
// Quick open
//

quick_open::file_catalog_ptr app_state::file_catalog()
{
	if (!_catalog || _catalog_generation != _tree_generation)
	{
		_catalog = quick_open::make_catalog(_root_folder, _repos);
		_catalog_generation = _tree_generation;
	}

	return _catalog;
}

void app_state::remember_file(const core::file_path& path)
{
	std::erase(_recent_files, path);
	_recent_files.insert(_recent_files.begin(), path);
	if (_recent_files.size() > max_recent_files) _recent_files.resize(max_recent_files);
}

void app_state::remember_command(const std::string& title)
{
	std::erase(_recent_commands, title);
	_recent_commands.insert(_recent_commands.begin(), title);
	if (_recent_commands.size() > max_recent_commands) _recent_commands.resize(max_recent_commands);
}

std::vector<quick_open::symbol_entry> app_state::document_symbols()
{
	const auto item = active_item();
	if (!item || item->is_folder || !item->doc) return {};

	// Typing in '@' asks again at every keystroke; the document is read only when it changed
	if (_symbols_cache.doc.lock() == item->doc && _symbols_cache.generation == _content_generation)
		return _symbols_cache.symbols;

	std::vector<quick_open::symbol_entry> result;

	if (is_markdown_path(item->path))
	{
		result = quick_open::markdown_headings(snapshot_document_lines(*item->doc));
	}
	else if (_cpp_index && is_indexable_source(item->path.str()))
	{
		reindex_open_documents();
		for (const auto& s : _cpp_index->in_file(_cpp_index->find_file(item->path.str())))
		{
			const auto name = _cpp_index->name_of(s);
			result.push_back({std::string(name), std::string(_cpp_index->scope_of(s)), cpp::to_string(s.kind),
			                  static_cast<int>(s.line), static_cast<int>(s.column), static_cast<int>(name.size()),
			                  static_cast<int>(std::max(s.line, s.end_line)), s.complexity, s.max_nesting});
		}
		std::ranges::stable_sort(result, [](const auto& l, const auto& r) { return l.line < r.line; });
	}

	_symbols_cache = {item->doc, _content_generation, result};
	return result;
}

void app_state::open_location(const core::file_path& path, const int line, const int column, const int length)
{
	if (path.is_empty()) return;

	const auto known = find_item_recursively(root_item(), path);
	if (!known && !platform::exists(path))
	{
		set_message(std::format("'{}' was not found.", path.str()));
		return;
	}

	record_location();
	const auto item = known ? known : item_in_browser(path);
	set_focus(view_focus::text);

	if (line >= 0) open_path_and_select(item, line, std::max(column, 0), std::max(length, 0));
	else load_doc(item);
}

void app_state::go_to_line(const int line, const int column)
{
	const auto item = active_item();
	if (!item || item->is_folder || !item->doc) return;

	record_location();
	set_focus(view_focus::text);
	open_path_and_select(item, line, column, 0);
}

bool app_state::can_find_in_document() const
{
	const auto item = active_item();
	return item && !item->is_folder && item->doc && is_edit_text(get_mode()) && !_changes_shown;
}

void app_state::open_find()
{
	// The selection, where it is on one line, else what was looked for last
	auto text = _find_text;
	if (can_find_in_document() && doc()->has_selection())
	{
		const auto s = doc()->selection().normalize();
		if (s.start.y == s.end.y) text = doc()->copy();
	}
	open_address(nullptr, "/" + text);
}

void app_state::select_match(const std::string& text, const quick_open::text_match& m, const int index, const int count,
                             const std::string_view more)
{
	_find_text = text;
	const auto* next = get_commands().find(command_id::view_next_result);
	const auto keys = next ? ui::accelerator_text(*next->command) : std::string{};
	open_path_and_select(active_item(), m.line, m.column, m.length,
	                     std::format("Match {} of {}{} for '{}'{}", index + 1, count, more, text,
	                                 keys.empty() ? std::string{} : std::format("; {} finds the next", keys)));
	set_focus(view_focus::text);
}

bool app_state::find_next(const bool forward)
{
	if (_find_text.empty() || !can_find_in_document()) return false;
	const auto lines = snapshot_document_lines(*doc());
	const auto matches = quick_open::find_text(lines, _find_text);
	const auto index = quick_open::next_match(matches, doc()->selection(), forward);
	if (index < 0)
	{
		set_message(std::format("No match for '{}'{}", _find_text,
		                        quick_open::matches_case(_find_text) ? " (case counts: the text has a capital)" : ""));
		return false;
	}

	const auto& m = matches[static_cast<size_t>(index)];
	const auto s = doc()->selection().normalize();
	const auto wrapped = forward ? m.line < s.end.y || (m.line == s.end.y && m.column < s.end.x)
	                             : m.line > s.start.y || (m.line == s.start.y && m.column >= s.start.x);
	open_path_and_select(active_item(), m.line, m.column, m.length,
	                     std::format("Match {} of {} for '{}'{}", index + 1, matches.size(), _find_text,
	                                 wrapped ? (forward ? ", from the top" : ", from the bottom") : ""));
	return true;
}

void app_state::open_root_folder(const core::file_path& folder)
{
	if (folder.is_empty() || (root_item() && folder == root_item()->path)) return;
	// A recent folder can be out of reach - an offline drive, a folder since deleted, another system's path - and keeps
	// its place in the list
	if (!platform::is_directory(folder))
	{
		set_message(std::format("'{}' is not a folder.", folder.str()));
		return;
	}
	if (!prompt_save_all_modified()) return;

	// Resolved now rather than captured, so the folder reopens on the document last open in it
	const auto doc_path = recent_root_document(folder);
	refresh_index(folder, [this, doc_path]
	{
		invalidate(invalid::files_populate | invalid::files_layout | invalid::search_populate | invalid::app_title);
		if (!doc_path.is_empty())
			if (const auto item = find_item_recursively(root_item(), doc_path)) load_doc(item);
	}, false);
}

bool app_state::open_folder(const core::file_path& folder)
{
	if (folder.is_empty() || !platform::is_directory(folder))
	{
		set_message(std::format("'{}' is not a folder.", folder.str()));
		return false;
	}

	if (root_item() && folder == root_item()->path)
	{
		remember_root_folder(folder);
		set_message(std::format("{} is open.", folder.str()));
		return true;
	}

	open_root_folder(folder);
	return true;
}

void app_state::on_open_folder()
{
	// The picker starts at the folder open now
	const auto root = root_item() ? root_item()->path : core::file_path{};
	auto folder = root.is_empty() ? platform::current_directory() : core::folder_path{root.str()};
	if (pick_folder && pick_folder(folder)) (void)open_folder(core::file_path{folder.text().sv()});
}

void app_state::search_in_files(const std::string_view text)
{
	if (!is_search(get_mode())) set_mode(with_search(get_mode(), true));
	if (_search_view) _search_view->search_for(text);
	set_focus(view_focus::list);
}

//
// Pure CMake build, test, run, debug and formatting integration
//

int app_state::ask(const std::string_view text, const uint32_t style) const
{
	if (ask_user) return ask_user(text, style);

	const auto dialog = style == 3   ? platform::message_box_style{platform::message_box_buttons::yes_no_cancel,
	                                                               platform::message_box_icon::question}
	                    : style == 2 ? platform::message_box_style{platform::message_box_buttons::yes_no,
	                                                               platform::message_box_icon::question}
	                                 : platform::message_box_style{platform::message_box_buttons::ok,
	                                                               platform::message_box_icon::none};
	return static_cast<int>(platform::message_box(nullptr, text, g_app_name, dialog));
}

bool app_state::is_reloaded_changed_line(const core::file_path& path, const int line_0based) const
{
	if (path.is_empty()) return false;
	const auto it = _reloaded_lines.find(path.str());
	return it != _reloaded_lines.end() && it->second.contains(line_0based);
}

code_view_hooks app_state::make_view_hooks()
{
	code_view_hooks hooks;
	hooks.is_changed_line = [this](const int line_0based)
	{
		const auto item = active_item();
		return item && !item->is_folder &&
		       (is_reloaded_changed_line(item->path, line_0based) || is_review_changed_line(item->path, line_0based));
	};
	hooks.finding_on_line = [this](const int line_0based)
	{
		const auto item = active_item();
		const auto* entry = item && !item->is_folder ? review_entry(item->path) : nullptr;
		if (!entry) return 0;
		int worst = 0;
		for (const auto& s : entry->report.signals)
			if (s.line == line_0based) worst = std::max(worst, 1 + static_cast<int>(s.severity));
		return worst;
	};
	hooks.on_finding_click = [this](const int line_0based)
	{
		const auto item = active_item();
		if (!item || item->is_folder || !review_entry(item->path)) return;
		// Pressed again, the message goes
		if (_chosen_finding.path == item->path && _chosen_finding.line == line_0based) clear_chosen_finding();
		else choose_finding(item->path, line_0based);
	};
	hooks.sticky_scope_at = [this](const int top_line_0based)
	{
		return sticky_scope_at(top_line_0based);
	};
	hooks.on_jump_to_line = [this](const int line_0based)
	{
		if (const auto item = active_item(); item && !item->is_folder)
		{
			record_location();
			open_path_and_select(item, line_0based, 0, 0);
		}
	};
	hooks.link_at = [this](const text_location at)
	{
		return link_at(at);
	};
	hooks.on_follow_link = [this](const text_location at)
	{
		follow_link(at);
	};
	hooks.on_link_hover = [this](const std::optional<ui::text_selection>& link)
	{
		hover_link(link);
	};
	hooks.on_edit_refused = [this]
	{
		say_edit_refused();
	};
	return hooks;
}

void app_state::say_edit_refused()
{
	const auto* def = get_commands().find(command_id::view_navigate_mode);
	const auto keys = def ? ui::accelerator_text(*def->command) : std::string{};
	set_message(std::format("Navigating, so the text does not change: choose Edit in the status bar{} to edit.",
	                        keys.empty() ? std::string{} : std::format(" or press {}", keys)));
}

void app_state::format_active_document()
{
	const auto item = active_item();
	if (!can_edit_document() || !item || item->is_folder ||
	    code::language_of(item->path.str()) != code::source_lang::cpp)
	{
		set_message("Format Document works in an editable C or C++ file.");
		return;
	}
	if (!std::exchange(_clang_format_searched, true)) _clang_format_exe = cmake::find_tool("clang-format");
	if (_clang_format_exe.is_empty())
	{
		set_message("clang-format was not found on PATH or in Visual Studio.");
		return;
	}

	const auto exe = _clang_format_exe;
	const auto path = item->path;
	// clang-format finds the .clang-format that applies by walking up from the file, so it runs in the repository
	const auto* repo = repository_of(path);
	const auto cwd = repo ? repo->path : core::file_path{path.folder()};
	auto source = doc()->str();
	const auto gen = _content_generation;

	in_background(
		[exe, path, cwd, source = std::move(source)]() -> std::pair<bool, std::string>
	{
		platform::process_options opts;
		opts.exe = exe.str();
		opts.cwd = cwd.str();
		opts.args = {"--assume-filename=" + path.str()};
		const auto proc = platform::process_spawn(opts);
		if (!proc) return {false, {}};
		if (!source.empty()) (void)platform::process_write(proc, source);
		platform::process_close_input(proc);
		std::string out;
		char buf[8192];
		while (const auto n = platform::process_read(proc, buf, sizeof(buf))) out.append(buf, n);
		// Wait briefly for exit; if clang-format wrote nothing for non-empty input, treat as failure
		return {!out.empty() || source.empty(), std::move(out)};
	}, [this, item, gen](std::pair<bool, std::string> formatted)
	{
		if (active_item() != item || !item->doc || _content_generation != gen) return;
		if (!formatted.first)
		{
			set_message("clang-format failed.");
			return;
		}
		if (formatted.second == item->doc->str())
		{
			set_message("Document is already formatted.");
			return;
		}
		const auto pos = item->doc->cursor_pos();
		{
			undo_group ug(item->doc);
			item->doc->replace_text(ug, item->doc->all(), formatted.second);
		}
		const auto row = std::clamp(pos.y, 0, std::max(0, static_cast<int>(item->doc->size()) - 1));
		const auto col = std::clamp(pos.x, 0, static_cast<int>((*item->doc)[row].size()));
		item->doc->select(text_location{col, row});
		invalidate(invalid::doc | invalid::app_title | invalid::files_layout);
		set_message("Formatted document with clang-format.");
	});
}

index_item_ptr app_state::item_in_browser(const core::file_path& path)
{
	auto item = find_item_recursively(root_item(), path);

	// A file in a workspace folder not listed yet is listed into its place, a level at a time
	while (!item)
	{
		index_item_ptr lazy;
		for (auto folder = root_item(); folder && !lazy;)
		{
			const auto next = std::ranges::find_if(folder->children, [&](const index_item_ptr& child)
			{ return child->is_folder && workspace::contains(child->path, path); });
			if (next == folder->children.end()) break;
			if ((*next)->lazy) lazy = *next;
			folder = *next;
		}
		if (!lazy) break;
		list_folder(lazy);
		item = find_item_recursively(root_item(), path);
	}

	if (!item)
	{
		item = std::make_shared<index_item>(path, std::string(path.name().sv()), false);
		add_child_sorted(root_item(), item);
		invalidate(invalid::files_populate);
	}

	return item;
}

//
// C++ navigation
//

bool app_state::is_indexable_source(const std::string_view path)
{
	return code::language_of(path) != code::source_lang::none;
}

static void collect_source_paths(const index_item_ptr& item, std::vector<core::file_path>& out)
{
	if (!item) return;

	if (!item->is_folder && !item->is_deleted && app_state::is_indexable_source(item->path.str()))
		out.push_back(item->path);

	for (const auto& child : item->children) collect_source_paths(child, out);
}

void app_state::rebuild_cpp_index()
{
	const auto generation = ++_cpp_index_generation;
	std::vector<core::file_path> paths;
	collect_source_paths(root_item(), paths);

	if (paths.empty())
	{
		_cpp_index.reset();
		_reverse_index.reset();
		_cpp_index_building = false;
		return;
	}

	_cpp_index_building = true;

	// What the worker hands back: the C/C++ index, the compressed reverse index, '#' catalog, and source mtimes
	struct built_index
	{
		std::shared_ptr<cpp::index> index;
		idx::reverse_index_ptr reverse;
		quick_open::symbol_catalog_ptr symbols;
		std::shared_ptr<const source_times> times;
	};

	auto build = [paths = std::move(paths)]
	{
		// Each source's time as it was read, so a change on disk since is known for one the index read before it
		auto times = std::make_shared<source_times>();
		auto res = cpp::index::build_parallel(paths, max_indexed_source_size, times.get(), true);

		// '#' reads a copy taken now, while the worker still holds the only reference to the index
		auto symbols = quick_open::make_symbol_catalog(*res.cpp);
		return built_index{std::move(res.cpp), std::move(res.reverse), std::move(symbols), std::move(times)};
	};
	in_background(std::move(build), [this, generation](built_index made)
	{
		if (generation != _cpp_index_generation) return;
		_cpp_index_building = false;
		_cpp_index = std::move(made.index);
		_reverse_index = std::move(made.reverse);
		_symbols = std::move(made.symbols);
		_source_times = std::move(made.times);
		_goto_word.clear();
		reindex_open_documents();
		if (auto* code_view = dynamic_cast<code_edit_view*>(_doc_view.get())) code_view->invalidate_sticky_scope();
		update_breadcrumbs();
		invalidate(invalid::explore_model);
		// Build the Explore quality model quietly for normal-sized repos so Sidebar & Status Bar Health badges populate.
		if (!_latest_explore_model && !_explore_building && _source_times && _source_times->size() <= 4000)
			rebuild_explore_model();
	});
}

void app_state::reindex_open_documents()
{
	if (!_cpp_index) return;

	const auto update = [&](const auto& self, const index_item_ptr& item) -> void
	{
		if (!item || item->is_deleted) return;
		if (!item->is_folder && item->doc && !item->doc->is_truncated() &&
		    (item->doc->disk_modified_time() != 1 || item->doc->is_modified()) && is_indexable_source(item->path.str()))
		{
			const auto source = item->doc->str();
			if (source.size() <= max_indexed_source_size)
				_cpp_index->update_file(_cpp_index->add_file(item->path.str()), source);
		}
		for (const auto& child : item->children) self(self, child);
	};
	update(update, root_item());
}

void app_state::ensure_open_documents_indexed()
{
	if (!_cpp_index || (_indexed_content == _content_generation && _indexed_index == _cpp_index.get())) return;
	reindex_open_documents();
	_indexed_content = _content_generation;
	_indexed_index = _cpp_index.get();
}

cpp::resolver& app_state::resolver()
{
	if (!_resolver || _resolver_index != _cpp_index.get() || _resolver_index_generation != _cpp_index_generation ||
	    _resolver_content != _content_generation)
	{
		_resolver.reset();
		_resolver_texts.clear();
		_resolver_documents.clear();
		// The documents open in the editor, which the index read as they are rather than from their files
		const auto collect = [this](const auto& self, const index_item_ptr& item) -> void
		{
			if (!item || item->is_deleted) return;
			if (!item->is_folder && item->doc && !item->doc->is_truncated() &&
			    (item->doc->disk_modified_time() != 1 || item->doc->is_modified()))
				_resolver_documents.emplace(item->path.str(), item->doc);
			for (const auto& child : item->children) self(self, child);
		};
		collect(collect, root_item());
		_resolver_index = _cpp_index.get();
		_resolver_index_generation = _cpp_index_generation;
		_resolver_content = _content_generation;
		_resolver = std::make_unique<cpp::resolver>(*_cpp_index,
		                                            [this](const uint32_t file) { return indexed_text(file); });
	}
	return *_resolver;
}

std::string_view app_state::indexed_text(const uint32_t file)
{
	if (const auto found = _resolver_texts.find(file); found != _resolver_texts.end()) return found->second;
	auto& text = _resolver_texts[file];
	const auto path = std::string(_cpp_index->file_path(file));
	if (const auto open = _resolver_documents.find(path); open != _resolver_documents.end())
	{
		text = open->second->str();
		return text;
	}
	const auto handle = platform::open_file(core::file_path{path}, platform::file_open_mode::read);
	if (!handle || handle->size() > max_indexed_source_size) return text;
	text.resize(static_cast<size_t>(handle->size()));
	size_t total = 0;
	while (total < text.size())
	{
		const auto read = handle->read(reinterpret_cast<uint8_t*>(text.data()) + total,
		                               static_cast<uint32_t>(text.size() - total));
		if (read == 0) break;
		total += read;
	}
	text.resize(total);
	return text;
}

std::optional<cpp::resolution> app_state::resolve_at(const text_location& word_start)
{
	const auto item = active_item();
	if (!_cpp_index || !item || item->is_folder || !doc() || item->path.is_empty() ||
	    code::language_of(item->path.str()) != code::source_lang::cpp)
		return std::nullopt;
	ensure_open_documents_indexed();
	const auto file = _cpp_index->find_file(item->path.str());
	if (file == 0) return std::nullopt;
	// A guess stays in the document's repository, or the folder open where it is in none
	auto& r = resolver();
	const auto repo = workspace::repository_of(_repos, item->path);
	r.guess_within(repo >= 0 ? _repos[static_cast<size_t>(repo)].path.str() : root_item()->path.str());
	return r.resolve(file, static_cast<uint32_t>(word_start.y), static_cast<uint32_t>(word_start.x));
}

bool app_state::can_navigate_cpp() const
{
	return _focus == view_focus::text && is_edit_text(get_mode()) && _active_item && !_active_item->is_folder &&
	       !_active_item->is_deleted && doc() && doc()->encoding() != file_encoding::binary &&
	       is_indexable_source(_active_item->path.str());
}

app_state::caret_name app_state::name_at_caret() const
{
	const auto d = doc();
	return d ? name_at(d->cursor_pos()) : caret_name{};
}

app_state::caret_name app_state::name_at(const text_location& pos) const
{
	const auto d = doc();

	if (!d || d->size() == 0) return {};

	if (pos.y < 0 || pos.y >= static_cast<int>(d->size())) return {};

	const auto sel = d->word_selection(pos, false);

	if (sel.start.y != sel.end.y || sel.end.x <= sel.start.x) return {};

	std::string line;
	(*d)[pos.y].render(line);

	if (sel.end.x > static_cast<int>(line.size())) return {};

	caret_name result;
	result.word = line.substr(sel.start.x, static_cast<size_t>(sel.end.x - sel.start.x));
	const auto first = static_cast<unsigned char>(result.word.empty() ? 0 : result.word.front());

	// Punctuation and whitespace are words to the editor but not to the index
	if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_' || first >= 0x80)) return {};

	result.qualifier = cpp::qualifier_before(line, static_cast<size_t>(sel.start.x), result.member);
	return result;
}

std::vector<cpp::symbol> app_state::filter_candidates(std::vector<cpp::symbol> found, const caret_name& name) const
{
	if (!_cpp_index) return found;

	if (!name.qualifier.empty())
	{
		// std::string means std's string, not every string in the folder
		std::erase_if(found, [&](const cpp::symbol& s)
		{ return !cpp::scope_matches(_cpp_index->scope_of(s), name.qualifier); });
		return found;
	}

	if (name.member)
	{
		// After . or -> a member is meant, so a class's members go first when the folder has any
		std::vector<cpp::symbol> members;
		for (const auto& s : found)
			if (_cpp_index->is_class_scope(_cpp_index->scope_of(s))) members.push_back(s);
		if (!members.empty()) return members;
	}

	return found;
}

std::vector<cpp::symbol> app_state::rank_candidates(std::vector<cpp::symbol> found,
                                                    const core::file_path& preferred_file) const
{
	const auto item = active_item();
	const auto path = preferred_file.is_empty() && item ? item->path : preferred_file;
	const auto current_file = _cpp_index ? _cpp_index->find_file(path.str()) : 0;
	const auto current_lang = code::language_of(path.str());
	const auto current_repo = workspace::repository_of(_repos, path);

	const auto score = [&](const cpp::symbol& s)
	{
		auto value = 0;

		if (current_lang != code::source_lang::none && _cpp_index && _cpp_index->file_language(s.file) == current_lang)
			value += 16;

		if (current_repo >= 0 && _cpp_index &&
		    workspace::contains(_repos[static_cast<size_t>(current_repo)].path,
		                        core::file_path{_cpp_index->file_path(s.file)}))
			value += 6;

		if ((s.flags & cpp::symbol_flag::definition) != 0) value += 8;

		if (current_file != 0 && s.file == current_file) value += 4;

		if ((s.flags & cpp::symbol_flag::alternative_branch) != 0) value -= 2;

		// A type or a namespace is a more useful destination than a local variable
		if (s.kind == cpp::symbol_kind::variable) value -= 1;

		return value;
	};

	std::ranges::stable_sort(found, [&](const cpp::symbol& a, const cpp::symbol& b)
	{
		if (score(a) != score(b)) return score(a) > score(b);
		const auto order = core::icmp(_cpp_index->file_path(a.file), _cpp_index->file_path(b.file));
		if (order != 0) return order < 0;
		if (a.line != b.line) return a.line < b.line;
		return a.column < b.column;
	});

	return found;
}

std::string app_state::describe_symbol(const cpp::symbol& s) const
{
	const auto path = core::file_path{_cpp_index->file_path(s.file)};
	return std::format("{} {} — {}({})", cpp::to_string(s.kind), _cpp_index->qualified_name(s),
	                   std::string(path.name().sv()), s.line + 1);
}

std::span<const core::file_path> app_state::active_include_dirs() const
{
	const auto* repo = target_repository();
	if (!repo) return {};
	// The include folders are read once and kept with the repository, as a cache
	auto& r = const_cast<repository&>(*repo);
	workspace::load_cmake(r);
	return r.cmake_project.include_dirs;
}

bool app_state::try_open_include_at_caret()
{
	const auto d = doc();
	const auto item = active_item();
	if (!d || !item || d->empty()) return false;
	const auto pos = d->cursor_pos();
	if (pos.y < 0 || pos.y >= static_cast<int>(d->size())) return false;

	std::string line;
	(*d)[pos.y].render(line);
	const auto inc = cmake::parse_include_directive(line);
	if (!inc) return false;

	const auto resolved = cmake::resolve_include_path(item->path, inc->name, inc->angled, active_include_dirs());
	if (resolved.is_empty())
	{
		set_message(std::format("Include '{}' was not found in project or compile_commands.json.", inc->name));
		return true;
	}
	record_location();
	open_location(resolved, 0, 0);
	set_message(std::format("Opened include {}", resolved.name().sv()));
	return true;
}

bool app_state::index_included_external_headers(const core::file_path& source_path, const std::string_view text)
{
	if (!_cpp_index) return false;
	const auto inc_dirs = active_include_dirs();
	if (inc_dirs.empty()) return false;

	bool indexed_any = false;
	size_t pos = 0;
	while (pos < text.size())
	{
		auto end = text.find('\n', pos);
		if (end == std::string_view::npos) end = text.size();
		const auto line = text.substr(pos, end - pos);
		pos = end + 1;

		const auto inc = cmake::parse_include_directive(line);
		if (!inc) continue;
		const auto resolved = cmake::resolve_include_path(source_path, inc->name, inc->angled, inc_dirs);
		if (resolved.is_empty() || _indexed_external_headers.contains(resolved.str())) continue;
		if (_cpp_index->find_file(resolved.str()) != 0) continue;

		_indexed_external_headers.insert(resolved.str());
		const auto handle = platform::open_file(resolved, platform::file_open_mode::read);
		if (!handle || handle->size() > max_indexed_source_size) continue;
		std::string header_src;
		iterate_file_lines(handle, [&header_src](const std::string& l, int)
		{
			header_src += l;
			header_src += '\n';
		});
		if (header_src.size() <= max_indexed_source_size)
		{
			_cpp_index->update_file(_cpp_index->add_file(resolved.str()), header_src);
			indexed_any = true;
		}
	}
	return indexed_any;
}

void app_state::go_to_definition()
{
	if (!can_navigate_cpp()) return;

	if (try_open_include_at_caret()) return;

	if (!_cpp_index)
	{
		set_message("No C++ index for this folder yet.");
		return;
	}

	const auto name = name_at_caret();
	const auto& word = name.word;

	if (word.empty())
	{
		set_message("Put the caret on a name first.");
		return;
	}

	const auto pos = doc()->cursor_pos();
	const bool continuing = word == _goto_word && active_item()->path == _goto_destination.path &&
	                        pos == text_location{_goto_destination.column, _goto_destination.line};
	// Pressed again where it went, it goes on to the next of what it found
	if (continuing && _goto_candidates.size() > 1)
	{
		go_to_candidate(_goto_candidates, _goto_next % _goto_candidates.size(), word,
		                _goto_basis == cpp::resolution::basis::guessed);
		return;
	}
	_goto_origin = active_item()->path;
	_goto_next = 0;

	// C and C++: what the name means where it is written
	const auto start = doc()->word_selection(pos, false).start;
	if (auto res = resolve_at({start.x, pos.y}))
	{
		// Not in the folder, perhaps in a header compile_commands.json reaches, indexed as it is asked for
		if (res->found != cpp::resolution::basis::local && res->candidates.empty() && !res->at_declaration &&
		    !active_include_dirs().empty() && index_included_external_headers(active_item()->path, doc()->str()))
		{
			_resolver.reset();
			res = resolve_at({start.x, pos.y});
		}
		if (res) go_to_resolution(*res, word, 0, name.qualifier);
		return;
	}

	_goto_candidates.clear();
	reindex_open_documents();
	const auto spelled = name.qualifier.empty() ? word : std::format("{}::{}", name.qualifier, word);
	auto found = rank_candidates(filter_candidates(_cpp_index->find(word), name), _goto_origin);

	// If not found in the open folder, lazily index #included external headers from compile_commands.json
	if (found.empty() && !active_include_dirs().empty() && doc())
	{
		if (index_included_external_headers(active_item()->path, doc()->str()))
			found = rank_candidates(filter_candidates(_cpp_index->find(word), name), _goto_origin);
	}

	if (found.empty())
	{
		// The standard library is not in the folder, so nothing in it is the place to go
		const auto standard = name.qualifier == "std" || name.qualifier.starts_with("std::");
		set_message(standard ? std::format("{} is in the C++ standard library, outside this folder.", spelled)
		                     : std::format("No declaration of '{}' in this folder.", spelled));
		return;
	}

	_goto_word = word;
	_goto_candidates = found;
	_goto_basis = cpp::resolution::basis::visible;
	go_to_candidate(found, _goto_next % found.size(), word);
}

void app_state::go_to_resolution(const cpp::resolution& res, const std::string& word, const size_t which,
                                 const std::string_view qualifier)
{
	const auto item = active_item();
	if (!item) return;
	if (res.found == cpp::resolution::basis::local)
	{
		if (res.at_declaration)
		{
			set_message(std::format("'{}' is declared here, in the function it belongs to.", word));
			return;
		}
		record_location();
		open_path_and_select(item, static_cast<int>(res.local_line), static_cast<int>(res.local_column),
		                     static_cast<int>(word.size()),
		                     std::format("'{}' is declared here, on line {} of its function.", word,
		                                 res.local_line + 1));
		return;
	}
	if (res.candidates.empty())
	{
		// A name declared once has nowhere else to go but where it is used
		if (res.at_declaration) find_references_for(word);
		else if (qualifier == "std" || qualifier.starts_with("std::"))
			set_message(std::format("{}::{} is in the C++ standard library, outside this folder.", qualifier, word));
		else set_message(std::format("Nothing this file can see declares '{}'.", word));
		return;
	}
	_goto_origin = item->path;
	_goto_candidates = res.candidates;
	_goto_basis = res.found;
	go_to_candidate(res.candidates, which % res.candidates.size(), word, res.found == cpp::resolution::basis::guessed);
}

void app_state::go_to_candidate(const std::vector<cpp::symbol>& found, const size_t which, const std::string& word,
                                const bool guessed)
{
	if (which >= found.size()) return;
	_goto_word = word;
	_goto_next = which + 1;
	const auto& target = found[which];
	_goto_destination = {core::file_path{_cpp_index->file_path(target.file)}, static_cast<int>(target.line),
	                     static_cast<int>(target.column + _cpp_index->name_of(target).size())};

	record_location();
	auto message = describe_symbol(found[which]);
	if (found.size() > 1)
	{
		// Reached from a menu as often as from its key, so the message names the key rather than "again"
		const auto* def = get_commands().find(command_id::nav_go_to_definition);
		const auto next = def && !def->command->accelerators.empty()
		                      ? std::format("press {} for the next",
		                                    rethinkify::format_accelerator(def->command->accelerators.front()))
		                      : std::string("Go to Definition again for the next");
		message = std::format("{} of {}: {} \xE2\x80\x94 {}", which + 1, found.size(), message, next);
	}
	if (guessed) message += " \xC2\xB7 a guess: nothing this file includes declares it";
	go_to_symbol(found[which], std::move(message));
}

void app_state::set_navigating(const bool on)
{
	_navigating = on;
	_link_answer = {};
	if (auto* code_view = dynamic_cast<code_edit_view*>(_doc_view.get())) code_view->navigating(on);

	// The text is edited in the editor, so a file's changes give way to it at the line they showed
	if (!on && _changes_shown && _diff_view && _diff_view->on_open_line && !_changes_against_disk)
		_diff_view->on_open_line(std::max(0, _diff_view->line_in_view()));

	// Markdown and CSV read as they render while navigating and as their text while editing, at the same place
	if (const auto item = active_item(); item && !item->is_folder)
	{
		const auto content = view_content_for(item, on);
		if (content != view_content_of(get_mode()))
		{
			const auto top = _doc_view ? top_line_of(*_doc_view) : 0;
			set_mode(make_view_mode(content, is_search(get_mode())));
			if (_doc_view && top > 0) scroll_line_to_top(*_doc_view, top);
		}
	}

	const auto content = view_content_of(get_mode());
	set_message(!on                                 ? std::string("Editing: Navigate makes the names links again.")
	            : content == view_content::markdown ? std::string("Navigating: the Markdown reads as it renders and "
	                                                              "its links open; Edit shows its text.")
	            : content == view_content::csv      ? std::string("Navigating: the CSV reads as a table; Edit shows "
	                                                              "its text.")
	                                                : std::string("Navigating: a name that leads somewhere is a link "
	                                                              "to click; Edit changes the text."));
	refresh_bar_states();
	invalidate(invalid::doc);
}

bool app_state::is_code_at(const text_location& at) const
{
	// As the code view draws it, so a word coloured as a comment or a string is never a link
	const auto* view = dynamic_cast<const code_edit_view*>(_doc_view.get());
	if (!view || view->buffer() != doc()) return true;
	const auto style = view->style_at(at);
	return style != ui::text_style::code_comment && style != ui::text_style::code_string &&
	       style != ui::text_style::code_escape;
}

void app_state::hover_link(const std::optional<ui::text_selection>& link)
{
	auto text = link && _link_answer.link && _link_answer.range == *link ? describe_link(_link_answer) : std::string{};
	if (text == _hover_text) return;
	_hover_text = std::move(text);
	update_status();
}

std::string app_state::describe_link(const link_answer& link) const
{
	if (!link.include.is_empty()) return std::format("Open {}", relative_name(link.include));
	const auto& d = doc();
	if (!link.resolution || !d || link.doc != d.get() || link.range.start.y >= static_cast<int>(d->size())) return {};
	std::string line;
	(*d)[link.range.start.y].render(line);
	const auto word = std::string_view(line).substr(static_cast<size_t>(link.range.start.x),
	                                                static_cast<size_t>(link.range.end.x - link.range.start.x));

	const auto& r = *link.resolution;
	if (r.found == cpp::resolution::basis::local)
		return std::format("Go to local {} \xC2\xB7 line {}", word, r.local_line + 1);
	if (r.candidates.empty() || !_cpp_index) return std::format("Find references to {}", word);
	const auto& s = r.candidates.front();
	const auto path = core::file_path{_cpp_index->file_path(s.file)};
	const auto* go = !r.at_declaration                               ? "Go to"
	                 : (s.flags & cpp::symbol_flag::definition) != 0 ? "Go to its definition,"
	                                                                 : "Go to its declaration,";
	auto text = std::format("{} {} {} \xC2\xB7 {}:{}", go, cpp::to_string(s.kind), _cpp_index->qualified_name(s),
	                        path.name().sv(), s.line + 1);
	if (r.candidates.size() > 1) text += std::format(" (1 of {})", r.candidates.size());
	if (r.found == cpp::resolution::basis::guessed) text += " \xC2\xB7 a guess: nothing this file includes declares it";
	return text;
}

std::optional<ui::text_selection> app_state::link_at(const text_location& at)
{
	const auto item = active_item();
	const auto& d = doc();
	if (!_navigating || !_cpp_index || !item || item->is_folder || !d || at.y < 0 ||
	    at.y >= static_cast<int>(d->size()) || !is_indexable_source(item->path.str()))
		return {};

	// The pointer asks as it moves: the line and word last asked about answer again until the text or index changes
	auto& last = _link_answer;
	if (last.doc == d.get() && last.content == _content_generation && last.index == _cpp_index_generation &&
	    last.range.start.y == at.y && at.x >= last.range.start.x && at.x < last.range.end.x)
		return last.link ? std::optional(last.range) : std::nullopt;

	std::string line;
	(*d)[at.y].render(line);
	last = {d.get(), _content_generation, _cpp_index_generation, {}, false, std::nullopt, {}};

	// An include's name leads to the file it names
	if (const auto inc = cmake::parse_include_directive(line))
	{
		const auto start = static_cast<int>(line.find(inc->name));
		if (start >= 0)
		{
			last.range = ui::text_selection(start, at.y, start + static_cast<int>(inc->name.size()), at.y);
			last.include = cmake::resolve_include_path(item->path, inc->name, inc->angled, active_include_dirs());
			last.link = !last.include.is_empty();
			if (at.x >= start && at.x < last.range.end.x) return last.link ? std::optional(last.range) : std::nullopt;
			last.include = {};
			last.link = false;
		}
	}

	const auto word = d->word_selection(at, false);
	if (word.start.y != word.end.y || word.end.x <= word.start.x || word.end.x > static_cast<int>(line.size()))
	{
		last.range = ui::text_selection(at.x, at.y, at.x + 1, at.y);
		return {};
	}
	last.range = word;
	const auto first = static_cast<unsigned char>(line[static_cast<size_t>(word.start.x)]);
	const auto is_name = (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_' ||
	                     first >= 0x80;
	if (!is_name || !is_code_at(at)) return {};

	// C and C++: a link only where the name means something - a local where it is used, what the file sees, a
	// declaration's other half or its references - and not a guess among several classes, which F12 still offers
	if (code::language_of(item->path.str()) == code::source_lang::cpp)
	{
		last.resolution = resolve_at(word.start);
		const auto& r = last.resolution;
		last.link = r && r->found != cpp::resolution::basis::none && !r->ambiguous &&
		            (r->found == cpp::resolution::basis::local ? !r->at_declaration
		                                                       : r->at_declaration || !r->candidates.empty());
		return last.link ? std::optional(last.range) : std::nullopt;
	}
	const auto text = std::string_view(line).substr(static_cast<size_t>(word.start.x),
	                                                static_cast<size_t>(word.end.x - word.start.x));
	last.link = !_cpp_index->find(text).empty();
	return last.link ? std::optional(last.range) : std::nullopt;
}

void app_state::follow_link(const text_location& at)
{
	const auto item = active_item();
	const auto d = doc();
	if (!_cpp_index || !item || item->is_folder || !d || at.y < 0 || at.y >= static_cast<int>(d->size())) return;
	hover_link(std::nullopt);

	// An include opens the file it names
	std::string line;
	(*d)[at.y].render(line);
	if (const auto inc = cmake::parse_include_directive(line))
	{
		const auto start = static_cast<int>(line.find(inc->name));
		if (start >= 0 && at.x >= start && at.x <= start + static_cast<int>(inc->name.size()))
		{
			d->select(text_selection(at, at));
			(void)try_open_include_at_caret();
			return;
		}
	}

	const auto name = name_at(at);
	if (name.word.empty()) return;

	// C and C++ go where the pointer was told a click goes
	const auto word = d->word_selection(at, false);
	const auto& last = _link_answer;
	const auto told = last.doc == d.get() && last.content == _content_generation &&
	                  last.index == _cpp_index_generation && last.range == word && last.resolution;
	if (const auto res = told ? last.resolution : resolve_at(word.start))
	{
		go_to_resolution(*res, name.word, 0, name.qualifier);
		return;
	}

	reindex_open_documents();
	auto found = rank_candidates(filter_candidates(_cpp_index->find(name.word), name));
	if (found.empty() && !active_include_dirs().empty() && index_included_external_headers(item->path, d->str()))
		found = rank_candidates(filter_candidates(_cpp_index->find(name.word), name));
	if (found.empty())
	{
		set_message(std::format("No declaration of '{}' in this folder.", name.word));
		return;
	}

	// Pressed where the name is declared: to its other declaration - a definition's declaration, a declaration's
	// definition - or where it is used, where it has none
	const auto here_file = _cpp_index->find_file(item->path.str());
	const auto is_here = [&](const cpp::symbol& s)
	{
		return s.file == here_file && static_cast<int>(s.line) == at.y;
	};
	const auto here = std::ranges::find_if(found, is_here);
	_goto_origin = item->path;
	if (here == found.end())
	{
		go_to_candidate(found, 0, name.word);
		return;
	}
	const auto defined_here = (here->flags & cpp::symbol_flag::definition) != 0;
	const auto other = std::ranges::find_if(found, [&](const cpp::symbol& s)
	{ return !is_here(s) && ((s.flags & cpp::symbol_flag::definition) != 0) != defined_here; });
	if (other != found.end())
	{
		go_to_candidate(found, static_cast<size_t>(other - found.begin()), name.word);
		return;
	}
	find_references_for(name.word);
}

void app_state::go_to_counterpart_at(const text_location& at, const bool declaration)
{
	const auto item = active_item();
	const auto d = doc();
	if (!_cpp_index || !item || !d) return;
	const auto name = name_at(at);
	if (name.word.empty()) return;
	std::vector<cpp::symbol> found;
	if (const auto res = resolve_at(d->word_selection(at, false).start))
	{
		if (res->found == cpp::resolution::basis::local)
		{
			go_to_resolution(*res, name.word, 0);
			return;
		}
		found = res->candidates;
	}
	else
	{
		reindex_open_documents();
		found = rank_candidates(filter_candidates(_cpp_index->find(name.word), name));
	}
	const auto wanted = std::ranges::find_if(found, [declaration](const cpp::symbol& s)
	{ return ((s.flags & cpp::symbol_flag::definition) != 0) != declaration; });
	if (wanted == found.end())
	{
		set_message(std::format("'{}' has no {} in this folder.", name.word,
		                        declaration ? "declaration apart from its definition" : "definition"));
		return;
	}
	_goto_origin = item->path;
	go_to_candidate(found, static_cast<size_t>(wanted - found.begin()), name.word);
}

void app_state::go_to_symbol(const cpp::symbol& s, std::string message)
{
	const auto path = core::file_path{_cpp_index->file_path(s.file)};

	if (path.is_empty()) return;

	const auto length = static_cast<int>(_cpp_index->name_of(s).size());

	if (const auto item = find_item_recursively(root_item(), path))
		open_path_and_select(item, static_cast<int>(s.line), static_cast<int>(s.column), length, std::move(message));
	else if (platform::exists(path))
		open_path_and_select(item_in_browser(path), static_cast<int>(s.line), static_cast<int>(s.column), length,
		                     std::move(message));
}

std::vector<std::string> app_state::counterpart_names(const std::string_view name)
{
	const auto dot = name.find_last_of('.');

	if (dot == std::string_view::npos || code::language_of(name) != code::source_lang::cpp) return {};

	const auto stem = std::string(name.substr(0, dot));
	const auto extension = name.substr(dot);

	static const std::set<std::string_view, core::iless> headers = {".h", ".hpp", ".hh", ".hxx"};
	static constexpr std::string_view source_extensions[] = {".cpp", ".cc", ".cxx", ".c", ".inl", ".ixx"};
	static constexpr std::string_view header_extensions[] = {".h", ".hpp", ".hh", ".hxx"};

	const auto wanted = headers.contains(extension) ? std::span<const std::string_view>(source_extensions)
	                                                : std::span<const std::string_view>(header_extensions);

	std::vector<std::string> out;

	for (const auto candidate : wanted) out.push_back(stem + std::string(candidate));

	return out;
}

static index_item_ptr find_item_by_name(const index_item_ptr& item, const std::string_view name)
{
	if (!item) return {};

	if (!item->is_folder && !item->is_deleted && core::icmp(item->name, name) == 0) return item;

	for (const auto& child : item->children)
		if (auto found = find_item_by_name(child, name)) return found;

	return {};
}

void app_state::switch_header_source()
{
	if (!can_navigate_cpp()) return;

	const auto item = active_item();

	if (!item || item->path.is_empty()) return;

	for (const auto& name : counterpart_names(std::string(item->path.name().sv())))
	{
		// The sibling first, since that is nearly always the right one
		if (const auto sibling = find_item_recursively(root_item(), item->path.folder().combine_file(name));
		    sibling && !sibling->is_folder && !sibling->is_deleted)
		{
			record_location();
			load_doc(sibling);
			return;
		}
	}

	for (const auto& name : counterpart_names(std::string(item->path.name().sv())))
	{
		if (const auto elsewhere = find_item_by_name(root_item(), name))
		{
			record_location();
			load_doc(elsewhere);
			return;
		}
	}

	set_message(std::format("No counterpart for '{}'.", std::string(item->path.name().sv())));
}

namespace
{
	// A link's address as it is written, %20 and all, as the name of the file it stands for
	std::string percent_decoded(const std::string_view text)
	{
		const auto hex = [](const char c)
		{
			if (c >= '0' && c <= '9') return c - '0';
			if (c >= 'a' && c <= 'f') return c - 'a' + 10;
			if (c >= 'A' && c <= 'F') return c - 'A' + 10;
			return -1;
		};
		std::string out;
		out.reserve(text.size());
		for (size_t i = 0; i < text.size(); ++i)
		{
			if (text[i] == '%' && i + 2 < text.size() && hex(text[i + 1]) >= 0 && hex(text[i + 2]) >= 0)
			{
				out += static_cast<char>(hex(text[i + 1]) * 16 + hex(text[i + 2]));
				i += 2;
			}
			else out += text[i];
		}
		return out;
	}
}

std::string app_state::heading_anchor(const std::string_view heading)
{
	// As GitHub makes them: lower case, a hyphen for each space, and no other punctuation
	std::string out;
	for (const auto c : heading)
	{
		const auto u = static_cast<unsigned char>(c);
		if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '_' || u >= 0x80) out += c;
		else if (u >= 'A' && u <= 'Z') out += static_cast<char>(u - 'A' + 'a');
		else if (u == ' ') out += '-';
	}
	return out;
}

void app_state::follow_markdown_link(const std::string_view target)
{
	const auto link = core::trim(target);
	if (link.empty()) return;

	// A page on the web is the browser's; an agent's session opens nothing outside the window
	if (link.starts_with("http://") || link.starts_with("https://") || link.starts_with("mailto:"))
	{
		if (_agent) set_message(std::format("{} opens in the browser outside an agent's session.", link));
		else if (!platform::open(link)) set_message(std::format("Could not open {}.", link));
		return;
	}

	const auto item = active_item();
	if (!item || item->path.is_empty()) return;
	const auto hash = link.find('#');
	const auto anchor = hash == std::string_view::npos ? std::string_view{} : link.substr(hash + 1);
	auto address = percent_decoded(link.substr(0, hash));
	while (!address.empty() && (address.back() == '/' || address.back() == '\\')) address.pop_back();

	auto path = item->path;
	if (!address.empty())
	{
		// From the repository's top where it starts with /, as GitHub reads it; else from the document's folder, as a
		// quoted #include is found, with .. and . taken out
		const auto repo = workspace::repository_of(_repos, item->path);
		const auto rooted = address.starts_with('/') && repo >= 0;
		const auto relative = std::string_view(address).substr(address.starts_with('/') ? 1 : 0);
		const auto top = rooted ? std::span<const core::file_path>(&_repos[static_cast<size_t>(repo)].path, 1)
		                        : std::span<const core::file_path>{};
		path = cmake::resolve_include_path(item->path, relative, rooted, top);
		if (path.is_empty())
		{
			const auto base = rooted ? core::folder_path{top.front().str()} : item->path.folder();
			const auto folder = base.combine_file(relative);
			if (platform::is_directory(folder) && find_item_recursively(root_item(), folder))
				show_folder_in_files(folder);
			else set_message(std::format("'{}' was not found.", address));
			return;
		}
	}

	const auto target_item = item_in_browser(path);
	if (!target_item) return;
	record_location();
	load_doc(target_item, [this, target_item, anchor = std::string(anchor)]
	{
		if (anchor.empty() || active_item() != target_item || !target_item->doc) return;
		for (const auto& heading : quick_open::markdown_headings(snapshot_document_lines(*target_item->doc)))
		{
			if (heading_anchor(heading.name) != anchor) continue;
			open_path_and_select(target_item, heading.line, heading.column, heading.length);
			return;
		}
		set_message(std::format("No heading '#{}' in {}.", anchor, target_item->path.name().sv()));
	});
}

void app_state::record_location()
{
	const auto here = current_location();
	if (here.empty()) return;

	// Remembered twice without going anywhere between is one place: a document's line, or Explore's folder and file -
	// a lens shown in between is not somewhere else
	const auto same = [&here](const visited_location& last)
	{
		if (last.explore || here.explore)
			return last.explore == here.explore && last.zoom == here.zoom && last.focus_file == here.focus_file &&
			       last.panel == here.panel;
		return last.path == here.path && last.changes == here.changes && last.line == here.line &&
		       last.panel == here.panel;
	};
	if (!_back.empty() && same(_back.back())) _back.back() = here;
	else _back.push_back(here);
	_forward.clear();

	if (_back.size() > max_history) _back.erase(_back.begin());
}

app_state::visited_location app_state::current_location() const
{
	const auto panel = is_search(get_mode()) ? sidebar_panel_kind::search
	                   : _changes_panel      ? sidebar_panel_kind::review
	                                         : sidebar_panel_kind::files;
	if (_explore_shown && _explore_view)
	{
		visited_location here;
		here.explore = true;
		here.lens = _explore_view->active_lens();
		here.color = _explore_view->active_color_mode();
		here.dep_scope = _explore_view->active_dep_scope();
		here.changes_as_map = _explore_view->changes_as_map();
		here.zoom = _explore_view->zoom_folder();
		here.focus_file = _explore_focus_file;
		here.panel = panel;
		return here;
	}

	const auto item = _changes_shown && _changes_item ? _changes_item : active_item();
	if (!item || item->is_folder || item->path.is_empty()) return {};

	visited_location here{item->path};
	if (_changes_shown && _diff_view)
	{
		here.changes = true;
		here.line = std::max(0, _diff_view->line_in_view());
	}
	else if (const auto& d = doc())
	{
		const auto pos = d->cursor_pos();
		here.line = pos.y;
		here.column = pos.x;
	}
	here.panel = panel;
	here.finding = _chosen_finding.path == item->path ? _chosen_finding.line : -1;
	return here;
}

void app_state::go_to_location(const visited_location& place)
{
	const auto item = place.explore ? index_item_ptr{} : find_item_recursively(root_item(), place.path);
	if (!place.explore && !item) return;

	// The sidebar as it was, so what was chosen in it shows chosen again
	const auto panel = is_search(get_mode()) ? sidebar_panel_kind::search
	                   : _changes_panel      ? sidebar_panel_kind::review
	                                         : sidebar_panel_kind::files;
	if (place.panel != panel)
	{
		if (place.panel == sidebar_panel_kind::review) set_changes_panel(true);
		else if (place.panel == sidebar_panel_kind::search)
		{
			if (_changes_panel) set_changes_panel(false);
			if (!is_search(get_mode())) set_mode(with_search(get_mode(), true));
		}
		else
		{
			if (is_search(get_mode())) set_mode(with_search(get_mode(), false));
			if (_changes_panel) set_changes_panel(false);
		}
	}

	if (place.explore)
	{
		show_explore_at(place);
		return;
	}

	_chosen_finding = place.finding >= 0 ? chosen_finding{place.path, place.finding} : chosen_finding{};
	if (_changes_view)
	{
		if (place.finding >= 0) _changes_view->select_finding(place.path, place.finding);
		else _changes_view->select_path(place.path);
	}
	if (place.changes && shows_changes_of(item))
	{
		show_changes(item);
		if (_diff_view) _diff_view->reveal_line(place.path, place.line);
		return;
	}
	set_focus(view_focus::text);
	open_path_and_select(item, place.line, place.column, 0);
}

// Explore as a place left it, its model built again for the file it showed the neighbourhood of if that changed, and
// the folder zoomed into once a model has it
void app_state::show_explore_at(const visited_location& place)
{
	make_explore_view();
	const bool refocus = place.focus_file != _explore_focus_file;
	_explore_focus_file = place.focus_file;
	_explore_view->set_lens(place.lens);
	_explore_view->set_color_mode(place.color);
	_explore_view->set_dep_scope(place.dep_scope);
	_explore_view->set_changes_as_map(place.changes_as_map);
	_explore_view->zoom_to_folder(place.zoom);
	if (!_explore_shown) show_explore(true);
	else if (refocus) rebuild_explore_model();
}

bool app_state::can_return_to(const visited_location& place) const
{
	if (place.explore) return root_item() && !root_item()->path.is_empty();
	const auto item = find_item_recursively(root_item(), place.path);
	return item && !item->is_deleted && !item->is_folder;
}

void app_state::go_back()
{
	while (!_back.empty() && !can_return_to(_back.back())) _back.pop_back();
	if (_back.empty())
	{
		set_message("Nowhere to go back to.");
		return;
	}

	if (const auto here = current_location(); !here.empty()) _forward.push_back(here);
	const auto entry = _back.back();
	_back.pop_back();
	go_to_location(entry);
}

void app_state::go_forward()
{
	while (!_forward.empty() && !can_return_to(_forward.back())) _forward.pop_back();
	if (_forward.empty())
	{
		set_message("Nowhere to go forward to.");
		return;
	}

	if (const auto here = current_location(); !here.empty()) _back.push_back(here);
	const auto entry = _forward.back();
	_forward.pop_back();
	go_to_location(entry);
}

// About and test output are generated, not authored: read-only and never dirty
void app_state::show_generated_document(const core::file_path& path, const std::string& content)
{
	const auto unique_path = make_unique_child_path(root_item(), path, false);
	const auto d = std::make_shared<document>(*this, content, false);
	d->path(unique_path);
	d->read_only(true);

	const auto item = std::make_shared<index_item>(unique_path, std::string(unique_path.name().sv()), false, d);

	const auto parent_folder = unique_path.folder();
	const auto parent_path = parent_folder.is_root() ? core::file_path{parent_folder}
	                                                 : core::file_path{parent_folder.parent(), parent_folder.name()};
	auto parent = find_item_recursively(root_item(), parent_path);
	if (!parent) parent = _root_folder;
	add_child_sorted(parent, item);

	set_active_item(item);
	invalidate(invalid::files_populate);
}

uint32_t app_state::on_about()
{
	show_generated_document(core::folder_path{save_folder().str()}.combine_file_ext("about", "md"),
	                        make_about_text(get_commands()));
	return 0;
}

void app_state::select_alternative()
{
	const auto current = active_item();

	// Try list navigation first
	on_navigate_next(true);
	if (active_item() != current) return;

	// Search the entire tree for any file that isn't the current item
	std::function<index_item_ptr(const index_item_ptr&)> find_file = [&](const index_item_ptr& node) -> index_item_ptr
	{
		if (!node->is_folder && node != current) return node;
		for (const auto& child : node->children)
		{
			if (auto found = find_file(child)) return found;
		}
		return nullptr;
	};

	if (const auto alt = find_file(root_item())) load_doc(alt);
	else create_new_file(core::folder_path{save_folder().str()}.combine_file_ext("new-file", "md"), "");
}

uint32_t app_state::on_run_tests()
{
	const auto results = run_all_tests();
	show_generated_document(core::folder_path{save_folder().str()}.combine_file_ext("tests", "md"), results);
	return 0;
}

void app_state::on_idle()
{
	const auto invalids = validate();
	if (invalids & invalid::index) refresh_index(root_item()->path);
	if (invalids & invalid::app_title) update_title();
	if (invalids & invalid::doc_layout)
	{
		if (_doc_view) _doc_view->layout();
	}
	if (invalids & invalid::doc_scrollbar)
	{
		if (_doc_view)
		{
			_doc_view->recalc_horz_scrollbar();
			_doc_view->recalc_vert_scrollbar();
		}
	}
	if (invalids & invalid::files_populate) _files_view->populate();
	if (invalids & invalid::search_populate) _search_view->populate();
	if (invalids & invalid::review_model) request_review();
	if (invalids & invalid::projects) detect_projects();
	if (invalids & invalid::changes_populate) populate_changes_panel();
	if (invalids & invalid::sidebar_overview) refresh_sidebar_overview();
	if ((invalids & invalid::explore_model) && (_explore_shown || _sidebar_overview_visible)) rebuild_explore_model();
	if (invalids & invalid::files_layout) _files_view->layout_list();
	if (invalids & invalid::search_layout) _search_view->layout_list();
	// Keep Navigation Address Bar symbol crumb and Status Bar Ln/Col synced cleanly when the caret moves.
	if (!_explore_shown && !_changes_shown && doc())
	{
		const auto pos = doc()->cursor_pos();
		if (pos.y != _last_caret_line || pos.x != _last_caret_col)
		{
			_last_caret_line = pos.y;
			_last_caret_col = pos.x;
			const auto sym = active_symbol_at_caret();
			if (sym != _last_crumb_symbol) update_breadcrumbs();
			refresh_bar_states();
		}
	}
	if (invalids)
	{
		sync_sidebar_nav();
		refresh_bar_states();
	}
	if (invalids && _frame) _frame->invalidate();
}

namespace
{
	std::vector<std::string> command_line_words(std::string_view command_line)
	{
		std::vector<std::string> words;
		std::string word;
		bool quoted = false;
		for (const char c : command_line)
		{
			if (c == '"')
			{
				quoted = !quoted;
				continue;
			}
			if (!quoted && (c == ' ' || c == '\t'))
			{
				if (!word.empty())
				{
					words.push_back(std::move(word));
					word.clear();
				}
			}
			else word += c;
		}
		if (!word.empty()) words.push_back(std::move(word));
		return words;
	}

	// A path on the command line: whole, or the current folder's. A relative one is split at its own last separator,
	// so a file named with its folders is the path the folder's index holds; "." is the current folder itself
	core::file_path command_line_path(const std::string_view text)
	{
		if (text == ".") return core::file_path{platform::current_directory().text().sv()};
		return core::is_path(text) ? core::file_path{text}
		                           : core::file_path{platform::current_directory().combine_file(text).str()};
	}

	std::string spell_check_diagnostics(const std::string_view word)
	{
		auto checker = platform::create_spell_checker();
		std::string out = std::format("Word: {}\n", word);
		const bool available = checker && checker->available();
		out += std::format("Available: {}\n", available ? "yes" : "no");
		out += std::format("Diagnostics: {}\n", checker ? checker->diagnostics() : "No checker instance.");
		if (available)
		{
			out += std::format("Valid: {}\n", checker->check_word(word) ? "yes" : "no");
			const auto suggestions = checker->suggest(word);
			out += "Suggestions:";
			if (suggestions.empty()) out += " (none)\n";
			else
			{
				out += '\n';
				for (const auto& suggestion : suggestions) out += std::format("- {}\n", suggestion);
			}
		}
		return out;
	}
}

// Handles the non-GUI command-line modes; also reports any file argument to open.
bool app_state::parse_command_line(const std::string_view command_line)
{
	_command_line = std::string(command_line);
	_command_line_file.clear();
	_console_mode = false;
	_self_test = false;
	// An agent's session, or a single call of one of its tools, which the console answers
	_agent = ui::agent_host::from_command_line(*this, command_line);
	if (_agent) add_agent_tools(*_agent);
	if (_agent && _agent->is_console()) return true;
	for (const auto& param : command_line_words(command_line))
	{
		if (core::icmp(param, "/test") == 0 || core::icmp(param, "--test") == 0) _console_mode = _self_test = true;
		else if (core::icmp(param, "/projects") == 0 || core::icmp(param, "--projects") == 0) _console_mode = true;
		else if (core::icmp(param, "/index") == 0 || core::icmp(param, "--index") == 0) _console_mode = true;
		else if (core::icmp(param, "/audit") == 0 || core::icmp(param, "--audit") == 0 ||
		         core::icmp(param, "/audit-json") == 0 || core::icmp(param, "--audit-json") == 0)
			_console_mode = true;
		else if (param.starts_with("/projects:") || param.starts_with("--projects:") || param.starts_with("/spell:") ||
		         param.starts_with("--spell:") || param.starts_with("/index:") || param.starts_with("--index:") ||
		         param.starts_with("/audit:") || param.starts_with("--audit:") || param.starts_with("/audit-json:") ||
		         param.starts_with("--audit-json:"))
			_console_mode = true;
		// How many commits /audit reads in each repository, and from what date
		else if (param.starts_with("/commits:") || param.starts_with("--commits:") || param.starts_with("/since:") ||
		         param.starts_with("--since:"))
			continue;
		// A leading slash is a switch on Windows, and the root of a path everywhere else
		else if (!param.starts_with('-') && (!param.starts_with('/') || !core::windows_path_semantics))
			_command_line_file = command_line_path(param);
	}
	return _console_mode;
}

int app_state::run_console_mode()
{
	// What a crash report says of this run, in case it is the one a crash ends: set here and in init, which the tests'
	// own app_state objects never reach, so none of theirs is taken for the process's
	platform::set_crash_report_text(crash_report_text());
	if (_agent && _agent->is_console()) return _agent->run_tool_once();
	size_t commits = 30;
	std::string since;
	for (const auto& param : command_line_words(_command_line))
	{
		if (param.starts_with("/commits:") || param.starts_with("--commits:"))
			if (const auto n = core::to_int(std::string_view(param).substr(param.find(':') + 1)); n > 0)
				commits = static_cast<size_t>(n);
		if (param.starts_with("/since:") || param.starts_with("--since:")) since = param.substr(param.find(':') + 1);
	}
	for (const auto& param : command_line_words(_command_line))
	{
		const auto audit = param.starts_with("/audit") || param.starts_with("--audit");
		if (audit)
		{
			const auto json = param.find("audit-json") != std::string::npos;
			const auto colon = param.find(':');
			return print_review_audit(colon == std::string::npos ? std::string_view{}
			                                                     : std::string_view(param).substr(colon + 1),
			                          commits, since, json);
		}
		if (core::icmp(param, "/test") == 0 || core::icmp(param, "--test") == 0)
		{
			const auto result = run_all_tests_result();
			platform::write_stdout(result.output);
			return result.fail_count == 0 ? 0 : 1;
		}
		if (core::icmp(param, "/projects") == 0 || core::icmp(param, "--projects") == 0) return print_projects({});
		if (core::icmp(param, "/index") == 0 || core::icmp(param, "--index") == 0) return quick_open::run_benchmark({});
		if (param.starts_with("/index:") || param.starts_with("--index:"))
			return quick_open::run_benchmark(std::string_view(param).substr(param.find(':') + 1));
		if (param.starts_with("/spell:") || param.starts_with("--spell:"))
		{
			const auto colon = param.find(':');
			platform::write_stdout(spell_check_diagnostics(std::string_view(param).substr(colon + 1)));
			return 0;
		}
		if (param.starts_with("/projects:") || param.starts_with("--projects:"))
			return print_projects(std::string_view(param).substr(param.find(':') + 1));
	}
	return _console_exit_code;
}

// rethinkify.ini lives beside the executable, or in the temp folder where that cannot be written: the process's one settings
// store, which load_settings is given, and libdesktop keeps the window's place and its crash guard in it too
bool app_state::pre_init()
{
	auto folder = platform::known_path(platform::known_folder::running_app_folder);
	if (!platform::is_writable(folder)) folder = platform::temp_folder();
	platform::use_settings_folder(folder);
	return true;
}

bool app_state::load_settings(const platform::setting_file_ptr& store)
{
	_settings = store;
	if (!_settings) return false;
	const auto text = [this](const std::string_view section, const std::string_view name)
	{
		return _settings->get(section, name, std::string{});
	};
	// Text edited by hand, or written on another system, may name no path, which is taken as none
	const auto path = [&text](const std::string_view section, const std::string_view name)
	{
		return core::file_path::parse(text(section, name)).value_or(core::file_path{});
	};
	const auto folder = path("Recent", "Folder");
	const auto document = path("Recent", "Document");
	if (platform::is_directory(folder)) _startup_folder = folder;
	if (!document.is_empty() && platform::exists(document)) _startup_document = document;
	std::vector<recent_root_entry> recent;
	recent.reserve(max_recent_root_folders);
	for (size_t i = 0; i < max_recent_root_folders; ++i)
	{
		// Kept even when currently unreachable, so an offline drive is not forgotten
		recent.push_back({path("RecentFolders", recent_root_folder_config_key(i)),
		                  path("RecentFolders", recent_root_document_config_key(i))});
	}
	restore_recent_root_folders(recent);
	for (size_t i = 0; i < saved_recent_files; ++i)
		if (const auto file = path("RecentFiles", std::format("File{}", i + 1)); !file.is_empty())
			_recent_files.push_back(file);
	// Restore font sizes from config
	if (const auto size = _settings->get<int>("Font", "ListSize")) _styles.list_font_height = std::clamp(*size, 8, 72);
	if (const auto size = _settings->get<int>("Font", "TextSize")) _styles.text_font_height = std::clamp(*size, 8, 72);
	// Restore splitter positions from config
	if (const auto ratio = _settings->get<double>("Splitter", "PanelRatio"))
		_panel_splitter._ratio = std::clamp(*ratio, split_state::min_ratio, split_state::max_ratio);
	if (const auto ratio = _settings->get<double>("Splitter", "ReviewRatio"))
		_review_splitter._ratio = std::clamp(*ratio, split_state::min_ratio, split_state::max_ratio);
	if (const auto count = _settings->get<int>("Projects", "Count"))
	{
		const auto limit = std::clamp(*count, 0, 32);
		for (int i = 1; i <= limit; ++i)
		{
			auto project = text("Projects", std::format("Folder{}", i));
			auto command = text("Projects", std::format("Run{}", i));
			if (!project.empty() && !command.empty()) _run_overrides[std::move(project)] = std::move(command);
		}
	}
	_projects_expanded = _settings->get("View", "ProjectsExpanded", true);
	_check_dependencies_online = _settings->get("Review", "CheckDependenciesOnline", false);
	_send_crash_reports = _settings->get("Help", "SendCrashReports", true);
	_word_wrap = _settings->get("View", "WordWrap", _word_wrap);
	// A session starts navigating the code the agent wrote, until Edit is chosen
	_navigating = _settings->get("View", "Navigate", true);
	if (auto* code_view = dynamic_cast<code_edit_view*>(_doc_view.get())) code_view->navigating(_navigating);
	_spell_check_mode = parse_spell_check_mode(text("View", "SpellCheck"));
	_sidebar_overview_visible = _settings->get("View", "SidebarOverview", true);
	if (_files_view) _files_view->set_overview_visible(_sidebar_overview_visible);
	update_styles();
	return true;
}

bool app_state::init(const std::string_view)
{
	// What a crash report says of this run, in case it is the one a crash ends
	platform::set_crash_report_text(crash_report_text());
	update_styles();
	install_icons();
	// An agent's window is out of sight unless the session asks to see it, and the same size each time
	const auto unseen = _agent && _agent->options().presence != ui::agent_presence::visible;
	// The window draws its own caption: the title bar's name, address box, menu and buttons in place of the system's
	ui::frame_style style;
	style.drawn_caption = true;
	style.client_size = {1280, 800};
	style.minimum_client = {640, 400};
	style.resizable = true;
	style.can_drop = true;
	style.hardware_accelerated = !unseen;
	style.offscreen = unseen;
	// Create the main window, restoring its placement from config
	const auto placement = _agent ? platform::setting_file_ptr{} : _settings;
	_frame = ui::create_app_frame(*this, placement, *this, style);
	build_window_content();
	if (_frame) _frame->layout();
	// After a command has run - from a key, a menu, a button or an agent - the bars show what it changed; the hook is
	// the process's, so it reaches Rethinkify through its scope
	ui::on_command_run(_scope.guard([this](const ui::command&) { update_bars(); }));
	apply_spell_check_mode(doc());
	// The folder open is watched once there is a window for what changes in it to show in; a test watches nothing
	watch_folders = [](const std::vector<platform::watched_folder>& folders)
	{
		platform::monitor_folders(folders);
	};
	const auto root = startup_root();
	const auto folder_given = root == _command_line_file;
	remember_root_folder(root);
	refresh_index(root, [this, folder_given, root]
	{
		invalidate(invalid::files_populate);
		if (folder_given)
		{
			// A folder named is opened as Open Folder opens it, on the document last open in it
			if (const auto last = recent_root_document(root); !last.is_empty() && !_agent)
				if (const auto item = find_item_recursively(root_item(), last)) load_doc(item);
		}
		else if (!_command_line_file.is_empty()) load_doc(_command_line_file);
		else if (!_startup_document.is_empty() && !_agent) load_doc(_startup_document);
		// Nothing to show says how to open something
		update_info_message();
	});
	set_focus(view_focus::text);
	// From here on the session's tiers hold however a command is reached
	if (_agent) _agent->started();
	else
	{
		check_updates(false);
		send_crash_reports_left();
	}
	return true;
}

core::file_path app_state::startup_root() const
{
	// A folder on the command line, as `code <folder>`; else the folder open last time, or the current directory, which
	// an agent's session opens
	if (!_command_line_file.is_empty() && platform::is_directory(_command_line_file)) return _command_line_file;
	return _startup_folder.is_empty() || _agent ? core::file_path{platform::current_directory().text().sv()}
	                                            : _startup_folder;
}

view_styles::view_styles()
{
	const auto& s = palette::current();
	window_background = s.canvas;
	tool_background = s.panel;
	header_background = s.frame;
	text = s.text;
	dim_text = s.text_dim;
	group_text = s.text_dim;
	line = s.hairline;
	handle = s.selected;
	handle_hover = s.thumb;
	handle_tracking = s.accent;
	focus_handle = s.accent;
	row_hover = s.hover;
	row_selected = s.selected;
	row_selected_focus = s.selected_focus;
	current_line = s.current_line;
}

core::color32 view_styles::style_color(const ui::text_style s) const
{
	const auto& colors = palette::current();
	switch (s)
	{
	case ui::text_style::main_wnd_clr:
	case ui::text_style::normal_bkgnd:
	case ui::text_style::sel_margin: return colors.canvas;
	case ui::text_style::tool_wnd_clr: return colors.panel;
	case ui::text_style::sel_bkgnd: return colors.text_selection;
	default: return ui::view_theme::style_color(s);
	}
}

// The icons are glyphs of the font Rethinkify embeds, and every bar, panel and field is the palette's grey
void app_state::install_icons()
{
	if (const auto font = platform::embedded_resource_data("icons.ttf"); !font.empty())
		render::set_icon_font({font.data(), font.size()});

	ui::set_chrome_icons({.check = icon_index::check,
	                      .checkbox_off = icon_index::checkbox_off,
	                      .checkbox_on = icon_index::checkbox_on,
	                      .radio_off = icon_index::radio_off,
	                      .radio_on = icon_index::radio_on,
	                      .close = icon_index::close,
	                      .maximize = icon_index::maximize,
	                      .minimize = icon_index::minimize,
	                      .restore = icon_index::restore,
	                      .chevron = icon_index::chevron_right,
	                      .more = icon_index::more,
	                      .search = icon_index::search});

	const auto& s = palette::current();
	auto colors = ui::style::colors;
	colors.toolbar_background = s.frame;
	colors.sidebar_background = s.panel;
	colors.menu_background = s.menu;
	colors.menu_text = s.text;
	colors.menu_shortcut_text = s.text_dim;
	colors.bubble_background = s.menu;
	colors.group_background = s.hover;
	colors.button_background = s.hover;
	colors.edit_background = s.field;
	colors.edit_text = s.text;
	colors.view_background = s.canvas;
	colors.view_text = s.text;
	colors.view_selected_background = s.selected_focus;
	colors.dialog_background = s.frame;
	colors.dialog_text = s.text;
	colors.dialog_selected_background = s.selected_focus;
	colors.dialog_selected_text = core::rgba(255, 255, 255);
	ui::style::set_palette(colors);
}

void app_state::idle()
{
	on_idle();
}

// The frame ticks only while something waits on time: a search, for typing to pause; what changed on disk, for its
// burst of changes to settle; and the review, for git's answers about a burst to arrive.
void app_state::frame_tick()
{
	const auto now = core::now_ms();
	if (_search_due_ms != 0 && now >= _search_due_ms)
	{
		_search_due_ms = 0;
		run_pending_search();
	}
	if (disk_changes_pending() && now - _disk_change_ms >= disk_settle_ms) apply_disk_changes();
	if (_review_due_ms != 0 && now >= _review_due_ms)
	{
		_review_due_ms = 0;
		rebuild_review();
	}

	if (_search_due_ms != 0) platform::set_frame_delay(search_tick);
	else if (disk_changes_pending()) platform::set_frame_delay(disk_tick);
	else if (_review_due_ms != 0) platform::set_frame_delay(disk_tick);
	else platform::set_frame_delay(std::chrono::milliseconds::zero());
}
bool app_state::can_exit()
{
	// user cancelled
	if (!prompt_save_all_modified()) return false;
	// The window's place is the one it has out of full screen
	set_full_screen(false);
	if (_frame && _settings) _frame->save_placement(_settings);
	return true;
}
void app_state::exit()
{
	// An agent's session keeps what this writes in memory, over the user's store, so it leaves the configuration as it
	// found it
	save_config();
}
// Before COM and the renderer go: the spell checker, then the window's graphics and the window, which must not outlive
// the renderer.
void app_state::final_exit()
{
	reset_spell_checker();
	if (_doc_view) _doc_view->dispatch_event({ui::element_event_type::free_graphics_resources, {}});
	_tooltips.hide();
	_frame.reset();
}

bool app_state::text_input(const std::string_view text)
{
	// Typing into a preview while navigating is told how to edit, as typing into the code is
	if (_navigating && _focus == view_focus::text && !_changes_shown && !_explore_shown &&
	    (is_markdown(get_mode()) || is_csv(get_mode())) && text.find_first_not_of("\r\n") != std::string_view::npos)
	{
		say_edit_refused();
		return true;
	}
	return false;
}
ui::focus_mode app_state::focus_mode() const
{
	return _focus == view_focus::text || _focus == view_focus::address ? ui::focus_mode::text_edit
	                                                                   : ui::focus_mode::view;
}
void app_state::track_menu(ui::frame& parent, const core::recti bounds, const std::vector<ui::command_ptr>& commands)
{
	parent.track_menu(bounds, commands);
}

int main(const int argc, char* argv[])
{
	core::set_app_name("rethinkify");
	app_state app(platform::executor::process());
	return platform::run(app, argc, argv);
}
