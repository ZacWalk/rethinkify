// app.cpp — Application logic: main window, menus, splitter, file I/O commands

#include "pch.h"

#include "ui.h"
#include "app.h"
#include "document.h"
#include "commands.h"

#include "view_list_files.h"
#include "view_list_search.h"
#include "view_text.h"
#include "view_doc_edit.h"
#include "view_doc_markdown.h"
#include "view_doc_hex.h"
#include "view_doc_csv.h"
#include "view_output.h"

#include "app_state.h"
#include "test.h"

std::string g_app_name = "dde";

extern std::string run_all_tests();
extern tests::run_result run_all_tests_result();

static std::string make_about_text(const app_commands& cmds)
{
	std::string text = "# dde\n"
					   "\n"
					   "*dde, the editor for dd, written in C++ by Zac Walker*\n"
					   "\n"
					   "## Keyboard Shortcuts\n"
					   "\n";

	for (const auto& def : cmds.defs())
	{
		const auto& c = *def.command;
		if (c.accelerators.empty()) continue;

		// The first binding - a chord's two keys - and then any other
		auto key_text = c.chord.key != 0 ? ui::format_chord(c.chord, c.accelerators.front())
		                                 : dde::format_accelerator(c.accelerators.front());
		for (size_t i = 1; i < c.accelerators.size(); ++i)
			key_text += " or " + dde::format_accelerator(c.accelerators[i]);
		text += std::format("- **{}** {}\n", key_text, def.description);
	}

	text += "\n"
			"*Hold Shift with navigation keys to extend selection.*\n";

	return text;
}

namespace
{
	view_content view_content_for_doc_type(const doc_type type)
	{
		switch (type)
		{
		case doc_type::hex: return view_content::hex;
		case doc_type::markdown: return view_content::markdown;
		case doc_type::csv: return view_content::csv;
		case doc_type::text: return view_content::edit_text;
		}

		return view_content::edit_text;
	}

	bool is_view_content_supported(const doc_type type, const view_content content)
	{
		switch (type)
		{
		case doc_type::hex: return content == view_content::hex;
		case doc_type::markdown: return content == view_content::edit_text || content == view_content::markdown;
		case doc_type::csv: return content == view_content::edit_text || content == view_content::csv;
		case doc_type::text: return content == view_content::edit_text || content == view_content::markdown;
		}

		return content == view_content::edit_text;
	}

	view_content saved_view_content_for_item(const index_item_ptr& item)
	{
		if (!item || !item->doc) return view_content::edit_text;

		const auto type = item->doc->get_doc_type();
		if (item->saved_view_content != view_content::none && is_view_content_supported(type, item->saved_view_content))
			return item->saved_view_content;

		return view_content_for_doc_type(type);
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
		case view_content::markdown: return make_markdown_doc_view(app);
		case view_content::hex: return make_hex_doc_view(app);
		case view_content::csv: return make_csv_doc_view(app);
		case view_content::none:
		case view_content::edit_text: break;
		}

		return make_edit_doc_view(app);
	}

	std::string view_message_text(const view_mode mode, const document_ptr& doc)
	{
		if (is_markdown(mode)) return "Preview mode. Press Escape to edit.";
		if (is_csv(mode)) return "CSV table view. Press Escape to edit.";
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

	// Rebuilt with the dd menu whenever dd.psd1 is read
	constexpr int dd_menu_id_base = 21000;

	// '1 error', '2 errors'
	std::string counted(const std::ptrdiff_t n, const std::string_view noun)
	{
		return std::format("{} {}{}", n, noun, n == 1 ? "" : "s");
	}

	// What a probe printed to stdout; anything it said on stderr is not the reply
	std::string stdout_of(const tools::result& r)
	{
		std::string text;

		for (const auto& line : r.output)
		{
			if (!line.from_stderr)
			{
				text += line.text;
				text += '\n';
			}
		}

		return text;
	}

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

// output_doc_events — Routes the Output document's events to the Output pane.
// Sharing app_state would send them to the document pane and corrupt its wrap cache.
class output_doc_events final : public document_events
{
public:
	app_state& _app;

	explicit output_doc_events(app_state& app) : _app(app) {}

	// Whatever the view asks to repaint is in its own window
	void invalidate(uint32_t) override { _app.invalidate(invalid::output_layout); }

	void invalidate_lines(const int /*start*/, const int /*end*/) override { _app.invalidate(invalid::output_layout); }

	void lines_changed(const int /*start*/, const int /*end*/) override { _app.invalidate(invalid::output_layout); }

	void line_count_changed(const int /*at*/, const int /*delta*/) override { _app.invalidate(invalid::output_layout); }

	void ensure_visible(const text_location& pt) override
	{
		if (_app._output_view) _app._output_view->ensure_visible(pt);
	}
};

app_state::app_state(platform::executor executor) :
	_doc_view(make_edit_doc_view(*this)), _files_view(std::make_shared<file_list_view>(*this)),
	_search_view(std::make_shared<search_list_view>(*this)), _executor(std::move(executor))
{
	_active_item = std::make_shared<index_item>();
	_active_item->doc = std::make_shared<document>(*this);
	_root_folder = std::make_shared<index_item>();
	_doc_view->set_buffer(active_item()->doc, highlight_for(active_item()->doc));

	_output_doc_events = std::make_shared<output_doc_events>(*this);
	_output_doc = std::make_shared<document>(*_output_doc_events);
	_output_view = std::make_shared<output_view>(*this, *_output_doc_events);
	_output_view->set_buffer(_output_doc, highlight_output_line);
	_output_view->on_open_line = [this](const int line)
	{
		return open_output_line(line);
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
	// where the rest of dde's background work does, so a test drives it with the same executor. The keys it has no
	// use for reach key_down, and so the command table, as any other control's do
	_breadcrumbs = std::make_shared<ui::breadcrumbs>(ui::breadcrumbs::events{[this](const size_t index, core::recti)
	{ breadcrumb_pressed(index); }, [this] { open_address(nullptr, {}); }});
	_breadcrumbs->cue("Search files by name");
	_breadcrumbs->hint(dde::format_accelerator(dde::accelerator('P', dde::key_mod::ctrl)));

	ui::completion_box::options address;
	address.cue = "Search files by name; > for commands, : for a line, @ for a symbol, ? for help";
	address.rows_shown = 14;
	_address = ui::completion_box::make(address, {[this](const auto reason) { address_ended(reason); }}, _executor);
	_quick_open = quick_open::make_router(*this);
	_address->default_provider(_quick_open);
}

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
	note_content_changed();
	_doc_view->lines_changed(start, end);
}

void app_state::line_count_changed(const int at, const int delta)
{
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

	_executor.background([t = shared_from_this(), item, path, generation, was_modified, place,
	                      on_loaded = std::move(on_loaded)]() mutable
	{
		auto lines = load_lines(path);

		t->_executor.foreground([t, item, path, generation, was_modified, place, lines = std::move(lines),
		                         on_loaded = std::move(on_loaded)]() mutable
		{
			// Discard the read if a newer load started or the user edited while it was in flight
			if (item->load_generation != generation) return;
			if (!item->doc || (!was_modified && item->doc->is_modified())) return;

			item->doc->apply_loaded_data(path, std::move(lines));
			item->disk_conflict = 0;
			t->note_content_changed(); // a reload can introduce matches a narrowed search would miss
			t->apply_spell_check_mode(item->doc);

			// Only switch view if this item is still the active one,
			// otherwise we'd override the user's current selection
			if (t->active_item() == item)
			{
				t->set_active_item(item);
				t->restore_place(item, place);
			}

			if (on_loaded) on_loaded();
			// The changes shown of it are what was loaded against HEAD
			if (t->_changes_shown && t->_changes_item == item) t->refresh_changes();
		});
	});
}

void app_state::load_doc(const core::file_path& path)
{
	if (const auto item = item_in_browser(path)) load_doc(item);
}

void app_state::set_active_item(const index_item_ptr& item)
{
	_active_item = item;
	if (item) item->last_used = ++_use_counter;
	evict_unused_documents();
	apply_spell_check_mode(item ? item->doc : nullptr);
	if (item && root_item() && !root_item()->path.is_empty() && item->path.is_save_valid())
		remember_root_document(root_item()->path, item->path);
	if (item && !item->is_folder && item->path.is_save_valid()) remember_file(item->path);

	const auto is_search = ::is_search(get_mode());
	const auto content = saved_view_content_for_item(item);

	set_mode(make_view_mode(content, is_search));

	update_info_message();
	update_breadcrumbs();
	follow_document();
	follow_changes(item);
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
	_message_bar_text = view_message_text(get_mode(), doc());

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
	auto v = requested == view_focus::output && !_output_visible ? view_focus::text : requested;
	// The document pane holds the changes while they show
	if (v == view_focus::text && _changes_shown && _diff_view) v = view_focus::diff;
	else if (v == view_focus::diff && !(_changes_shown && _diff_view)) v = view_focus::text;
	_focus = _last_focus = v;
	if (_setting_focus) return;
	_setting_focus = true;
	if (v == view_focus::text && _doc_view) _doc_view->focus();
	else if (v == view_focus::diff) _diff_view->focus();
	else if (v == view_focus::list)
	{
		if (is_search(get_mode()) && _search_view) _search_view->focus();
		else if (_files_view) _files_view->focus();
	}
	else if (v == view_focus::output && _output_visible && _output_view) _output_view->focus();
	else if (v == view_focus::address && _address && _address->active()) _address->edit()->focus();
	_setting_focus = false;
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

void app_state::focus_changed(const bool has_focus, const ui::control_ptr& child)
{
	if (!has_focus)
	{
		note_focus();
		return;
	}
	const auto address = _address ? std::static_pointer_cast<ui::control>(_address->edit()) : ui::control_ptr{};
	if (child == std::static_pointer_cast<ui::control>(_doc_view)) _focus = view_focus::text;
	else if (_diff_view && child == std::static_pointer_cast<ui::control>(_diff_view)) _focus = view_focus::diff;
	else if (child == std::static_pointer_cast<ui::control>(_output_view)) _focus = view_focus::output;
	else if (child == std::static_pointer_cast<ui::control>(_files_view) ||
	         child == std::static_pointer_cast<ui::control>(_search_view))
		_focus = view_focus::list;
	else if (child && child == address) _focus = view_focus::address;
	else restore_focus();
	// The keyboard leaving the address box ends what was being typed there
	if (_focus != view_focus::address && _address && _address->active()) _address->focus_changed(false);
	_last_focus = _focus;
}

bool app_state::output_has_focus() const
{
	return _focus == view_focus::output && _output_visible;
}

text_view_ptr app_state::focused_text_view() const
{
	if (_focus == view_focus::text) return std::static_pointer_cast<text_view>(_doc_view);
	// Read-only, but reading an error includes copying it
	if (_focus == view_focus::output && _output_visible) return std::static_pointer_cast<text_view>(_output_view);
	return {};
}

bool app_state::list_has_focus() const
{
	return _focus == view_focus::list;
}
bool app_state::file_list_has_focus() const
{
	return list_has_focus() && !is_search(get_mode());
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
	return !inline_edit_has_focus() && !_changes_shown && is_edit_text(get_mode()) && _active_item &&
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
		const auto item = is_search(get_mode()) ? selected_search_list_item() : selected_file_list_item();
		return item && (is_search(get_mode()) ? hit_src(item) != nullptr : src_of(item) != nullptr);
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
	_styles.edit_font.family = "Calibri";
	_styles.edit_font.size = static_cast<int>((_styles.list_font_height * 3) / 2);
	_styles.text_font.family = "Consolas";
	_styles.text_font.size = static_cast<int>(_styles.text_font_height);
	_styles.output_font.family = "Consolas";
	_styles.output_font.size = static_cast<int>(_styles.output_font_height);
	_styles.padding_x = static_cast<int>(5 * _styles.dpi_scale);
	_styles.padding_y = static_cast<int>(5 * _styles.dpi_scale);
	_styles.indent = static_cast<int>(16 * _styles.dpi_scale);
	_styles.edit_box_margin = static_cast<int>(6 * _styles.dpi_scale);
	_styles.edit_box_inner_pad = static_cast<int>(4 * _styles.dpi_scale);
	_styles.list_top_pad = static_cast<int>(4 * _styles.dpi_scale);
	_styles.list_scroll_pad = static_cast<int>(64 * _styles.dpi_scale);
	invalidate(invalid::doc | invalid::files_layout | invalid::output_layout);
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
	case zoom_target::output: zoom(_styles.output_font_height); break;
	}
	update_styles();
	if (_doc_view) _doc_view->scale_changed();
	if (_diff_view) _diff_view->scale_changed();
	if (_files_view) _files_view->scale_changed();
	if (_search_view) _search_view->scale_changed();
	if (_output_view) _output_view->scale_changed();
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
	invalidate(invalid::doc);
}

list_view* app_state::focused_list_view() const
{
	if (!list_has_focus()) return nullptr;
	if (is_search(get_mode())) return _search_view.get();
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
	_executor.background([t = shared_from_this(), root_path, existing = std::move(existing), preserve,
	                      on_complete = std::move(on_complete)]() mutable
	{
		auto new_root = load_index(root_path, existing);

		t->_executor.foreground(
			[t, new_root = std::move(new_root), preserve, on_complete = std::move(on_complete)]() mutable
		{
			--t->_indexing;
			// Re-attach in-memory documents that are not on disk. Done on the UI thread
			// because it walks and mutates live index items.
			if (preserve && t->_root_folder)
			{
				std::unordered_map<core::file_path, index_item_ptr, core::ihash> old_items;
				map_index_items_recursive(old_items, t->_root_folder);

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
							t->list_folder(child);
						}
						self(self, child);
					}
				};
				relist(relist, new_root);
			}

			keep_item_in_tree(new_root, t->_active_item);
			t->set_root(new_root);
			t->note_content_changed();
			t->remember_root_folder(t->root_item()->path);
			t->discover_dd();
			t->refresh_git();
			t->rebuild_cpp_index();
			t->update_breadcrumbs();
			t->invalidate(invalid::files_layout | invalid::files_populate);

			// The new tree carries no results, so the search being shown would empty
			if (!t->_pending_search_text.empty()) t->run_pending_search();

			if (on_complete) on_complete();
		});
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

	const auto generation = _search_generation.fetch_add(1) + 1;
	const auto content_generation = _content_generation;

	_executor.background([t = shared_from_this(), inputs = std::move(inputs), text, generation, content_generation,
	                      on_complete = std::move(on_complete)]() mutable
	{
		const auto is_cancelled = [t, generation]
		{
			return t->_search_generation.load() != generation;
		};

		auto results = perform_search(inputs, text, is_cancelled);

		if (is_cancelled()) return;

		t->_executor.foreground([t, results = std::move(results), generation, content_generation, text,
		                         on_complete = std::move(on_complete)]()
		{
			if (t->_search_generation.load() != generation) return; // a newer search has superseded this one

			apply_search_results(t->_root_folder->children, results);

			t->_search_shown = generation;
			t->_searched_text = text;
			t->_searched_generation = content_generation;
			t->_searched_matches.clear();
			t->_searched_matches.reserve(results.size());
			for (const auto& entry : results) t->_searched_matches.push_back(entry.first);

			if (on_complete) on_complete();
		});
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
	if (active_item()) active_item()->saved_view_content = view_content_of(m);
	_mode = m;
	if (new_view)
	{
		new_view->set_buffer(active_item()->doc, highlight_for(active_item()->doc));
		if (view_content_of(m) == view_content::edit_text) new_view->set_word_wrap(_word_wrap);
		_doc_view = new_view;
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
	const auto next_mode = with_search(get_mode(), !is_search(get_mode()));
	const auto focus_list = !is_search(get_mode());
	set_mode(next_mode);
	if (focus_list) set_focus(view_focus::list);
}

app_state::search_results_map app_state::perform_search(const std::vector<search_input>& inputs,
                                                        const std::string& text,
                                                        const std::function<bool()>& is_cancelled)
{
	search_results_map results;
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
		return std::ranges::any_of(item->children, [&](const index_item_ptr& child) { return holds_item(child, target); });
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
	item->saved_view_content = view_content::edit_text;
	const auto parent_folder = unique_path.folder();
	const auto parent_path = parent_folder.is_root() ? core::file_path{parent_folder}
	                                                 : core::file_path{parent_folder.parent(), parent_folder.name()};
	auto parent = find_item_recursively(root_item(), parent_path);
	if (!parent) parent = _root_folder;
	add_child_sorted(parent, item);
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
		platform::message_box(nullptr, std::format("A file or folder named '{}' already exists.", new_name),
		                      g_app_name, {platform::message_box_buttons::ok, platform::message_box_icon::warning});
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
	                   : item->is_folder ? platform::move_file(core::folder_path{old_path.str()},
	                                                           core::folder_path{new_path.str()})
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

void app_state::visit_elements(const std::function<void(const ui::element_ptr&, core::pointi)>& visit)
{
	if (_root_element) visit(_root_element, {});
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

// The Output splitter divides only what is left of the document pane, so the two cannot cross.
// With no room left it collapses against the right edge rather than leaving the window.
core::recti app_state::output_splitter_bounds(const core::recti& bounds) const
{
	auto rest = bounds;
	const auto panel_split = bounds.left + static_cast<int>(bounds.width() * _panel_splitter._ratio);
	const auto earliest = std::min(panel_split + 5 + min_pane_width(), bounds.right);
	rest.left = earliest;
	rest.right = std::max(rest.left, bounds.right);
	return rest;
}

app_state::pane_bounds app_state::layout_bounds(const core::recti& bounds) const
{
	pane_bounds result;
	const auto bar = 5;
	const auto panel_split = bounds.left + static_cast<int>(bounds.width() * _panel_splitter._ratio);
	auto text_bounds = bounds;
	text_bounds.left = std::min(panel_split + bar, bounds.right);
	if (_output_visible)
	{
		const auto output_area = output_splitter_bounds(bounds);
		const auto output_split = output_area.left + static_cast<int>(output_area.width() * _output_splitter._ratio);
		text_bounds.right = std::max(text_bounds.left, output_split - bar);
		result.output = {std::min(output_split + bar, bounds.right), bounds.top, bounds.right, bounds.bottom};
	}
	result.document = text_bounds;
	result.panel = {bounds.left, bounds.top, std::max(bounds.left, panel_split - bar), bounds.bottom};
	return result;
}

void app_state::show_output_panel(const bool visible)
{
	const auto had_output_focus = output_has_focus();
	_output_visible = visible;
	place_panes();
	if (_frame)
	{
		_frame->layout();
		if (had_output_focus) set_focus(visible ? view_focus::output : view_focus::text);
	}
	invalidate(invalid::windows | invalid::output_layout);
}

void app_state::toggle_output_panel()
{
	const auto had_output_focus = output_has_focus();
	show_output_panel(!_output_visible);
	if (had_output_focus && !_output_visible) set_focus(view_focus::text);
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
	// Save splitter positions as ratios
	_settings->write("Splitter", "PanelRatio", _panel_element ? _panel_element->ratio() : _panel_splitter._ratio);
	_settings->write("Output", "SplitterRatio", _output_element ? _output_element->ratio() : _output_splitter._ratio);
	_settings->write("Output", "FontSize", _styles.output_font_height);
	_settings->write("Output", "Visible", _output_visible);
	_settings->write("dd", "Configuration", _dd_config);
	_settings->write("View", "WordWrap", _word_wrap);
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
		_dd_pick.clear();
		_dd_follow.clear();
		if (_git) _git->cancel_all();
	}

	++_cpp_index_generation;
	_cpp_index.reset();
	_symbols.reset();
	_goto_word.clear();
	_root_folder = root;

	// What git and dd.psd1 said of a repository it held before is kept until they are asked again
	auto repos = root ? workspace::find_repositories(root->path) : std::vector<repository>{};
	for (auto& r : repos)
	{
		if (const auto* old = find_repository(r.path))
		{
			r.status = old->status;
			r.status_known = old->status_known;
			r.manifest_read = old->manifest_read;
			r.manifest_time = old->manifest_time;
			r.project = old->project;
		}
	}
	_repos = std::move(repos);
	++_tree_generation;
	// The status bar names the folder
	update_bars();
	watch_root();
}

repository* app_state::find_repository(const core::file_path& path)
{
	const auto found = std::ranges::find_if(_repos, [&](const repository& r) { return r.path == path; });
	return found == _repos.end() ? nullptr : &*found;
}

const repository* app_state::target_repository() const
{
	const auto find = [&](const core::file_path& path) -> const repository*
	{
		const auto found = std::ranges::find_if(_repos, [&](const repository& r) { return r.path == path; });
		return found == _repos.end() ? nullptr : &*found;
	};

	if (!_dd_pick.is_empty())
		if (const auto* r = find(_dd_pick)) return r;
	if (_repos.size() == 1) return &_repos.front();
	return _dd_follow.is_empty() ? nullptr : find(_dd_follow);
}

void app_state::choose_repository(const core::file_path& repo)
{
	_dd_pick = repo;
	discover_dd();
	update_bars();
	if (const auto* r = target_repository())
		set_message(std::format("dd runs in {}{}.", r->name, repo.is_empty() ? ", the document's repository" : ""));
}

void app_state::follow_document()
{
	const auto item = active_item();
	if (!item || item->path.is_empty()) return;

	// A document outside every repository - the workspace's own AGENTS.md - leaves dd where it was
	if (const auto i = workspace::repository_of(_repos, item->path); i >= 0)
	{
		const auto& path = _repos[static_cast<size_t>(i)].path;
		if (_dd_follow == path) return;
		_dd_follow = path;
		discover_dd();
		update_bars();
	}
}

void app_state::refresh_git(const core::file_path& repo)
{
	const auto any = std::ranges::any_of(_repos, [](const repository& r) { return r.git; });
	if (!any) return;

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
		if (r.git && (repo.is_empty() || r.path == repo)) _git->queue(r.path);
}

void app_state::on_git_status(const core::file_path& repo, const std::optional<git::status>& status)
{
	auto* r = find_repository(repo);
	if (!r) return;

	r->status_known = status.has_value();
	if (status) r->status = *status;

	// HEAD may have moved, by a commit made elsewhere: the changes shown are read again
	if (_changes_shown && !_changes_against_disk && _changes_item && workspace::contains(repo, _changes_item->path))
		refresh_changes();

	invalidate(invalid::files_populate);
	update_bars();
}

std::string app_state::dd_unavailable_reason() const
{
	if (!_dd_root.is_empty()) return _pwsh.is_empty() ? "pwsh was not found on PATH" : std::string{};

	const auto* repo = target_repository();
	if (!repo)
		return _repos.empty() ? "No dd.ps1 in this folder" : "No repository chosen: choose one in the status bar";
	if (!_dd_foreign.is_empty()) return std::format("dd.ps1 in {} is its own script, not dd", repo->name);
	return _repos.size() == 1 && repo->path == root_item()->path ? "No dd.ps1 in this folder"
	                                                             : std::format("No dd.ps1 in {}", repo->name);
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
			return {added, removed,
			        counted ? ui::list_cell{} : ui::list_cell{"\xE2\x80\xA2", git_colors::modified}};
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
		folder->children.push_back(std::make_shared<index_item>(path, std::string(f.name.sv()), false));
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
			                  static_cast<int>(s.line), static_cast<int>(s.column), static_cast<int>(name.size())});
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

void app_state::select_match(const std::string& text, const quick_open::text_match& m, const int index,
                             const int count, const std::string_view more)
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
// dd integration
//

bool app_state::tools_busy() const
{
	return _tools && _tools->busy();
}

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

void app_state::discover_dd(const bool force)
{
	// The Output pane and F8 belong to the open folder. A run still going keeps its output, and its diagnostics stay
	// rooted where it ran.
	if (const auto folder = root_item() ? root_item()->path : core::file_path{}; folder != _output_folder)
	{
		_output_folder = folder;
		if (!tools_busy()) clear_output();
	}

	auto* repo = const_cast<repository*>(target_repository());
	if (repo) workspace::read_dd(*repo);

	const auto has_dd = repo && repo->dd;
	const auto dd_root = has_dd ? repo->path : core::file_path{};
	const auto foreign = repo && repo->dd_script && !repo->dd ? repo->path : core::file_path{};
	const auto manifest_time =
		has_dd ? platform::file_attributes(core::folder_path{dd_root.str()}.combine_file("dd.psd1")).modified : 0;
	const auto root_changed = dd_root != _dd_root || foreign != _dd_foreign;

	// Coming back to the same repository costs three existence checks and a timestamp
	if (!force && !root_changed && manifest_time == _dd_manifest_time) return;

	if (root_changed) _dd_label.clear();

	_dd = {};
	_dd_root = dd_root;
	_dd_foreign = foreign;
	_dd_manifest_time = manifest_time;
	_dd_reading = false;

	if (has_dd && _pwsh.is_empty()) _pwsh = platform::find_executable("pwsh");

	if (dd_available() && manifest_time != 0)
	{
		// A repository whose dd.psd1 has not changed since it was read needs no probe
		if (!force && repo->manifest_read && repo->manifest_time == manifest_time)
		{
			_dd = repo->project;
		}
		else
		{
			if (!_dd_probe)
			{
				_dd_probe = std::make_unique<tools::runner>();
				_dd_probe->spawn = spawn;
				_dd_probe->on_finished = [this](const tools::result& r)
				{
					on_manifest_read(r);
				};
			}

			_dd_reading = true;
			_dd_probe->queue(dd::manifest_probe(_pwsh, _dd_root));
		}
	}

	update_bars();
}

void app_state::on_manifest_read(const tools::result& result)
{
	const auto folder = core::file_path{result.working_dir};
	auto project = dd::parse_manifest(stdout_of(result), _dd_host);

	// Kept with its repository, so coming back to it needs no probe
	if (auto* repo = find_repository(folder))
	{
		repo->manifest_read = true;
		repo->manifest_time = platform::file_attributes(core::folder_path{folder.str()}.combine_file("dd.psd1"))
		                          .modified;
		repo->project = project;
	}

	// A reply about a repository dd has moved away from says nothing about this one
	if (folder != _dd_root) return;

	_dd_reading = _dd_probe && _dd_probe->queued() > 0;
	_dd = std::move(project);

	if (const auto labels = _dd.test_labels(); std::ranges::find(labels, _dd_label) == labels.end()) _dd_label.clear();

	update_bars();
}

void app_state::run_dd(std::vector<std::string> args, std::string confirm)
{
	if (!dd_available())
	{
		set_message(dd_unavailable_reason() + ".");
		return;
	}

	auto cmd = dd::command_line(_pwsh, _dd_root, std::move(args));
	cmd.confirm = std::move(confirm);
	run_tool(std::move(cmd));
}

void app_state::run_target()
{
	if (!run_available())
	{
		set_message(disabled_reason(command_id::dd_run) + ".");
		return;
	}
	if (const auto target = _dd.run_target(); target.empty()) run_dd({"run"});
	else run_dd({"run", target});
}

// A read command runs as it is. A write command asks first, and offers a preview when it has one.
void app_state::run_project_command(const dd::command& c)
{
	if (!c.runnable()) return;

	if (!c.writes)
	{
		run_dd({c.name});
		return;
	}

	const auto about = c.description.empty() ? c.name : std::format("{}: {}", c.name, c.description);

	if (c.supports_dry_run)
	{
		const auto answer = ask(std::format("{}\n\nThis command changes files in the project.\n\n"
		                                    "Yes runs it. No previews it with --dry-run.",
		                                    about),
		                        3);

		if (answer == static_cast<int>(platform::message_box_result::yes)) run_dd({c.name, "--yes"});
		else if (answer == static_cast<int>(platform::message_box_result::no)) run_dd({c.name, "--dry-run"});

		return;
	}

	if (ask(std::format("{}\n\nThis command changes files in the project. Run it?", about), 2) ==
	    static_cast<int>(platform::message_box_result::yes))
		run_dd({c.name, "--yes"});
}

void app_state::run_tool(tools::command cmd)
{
	if (!cmd.confirm.empty() && ask(cmd.confirm, 2) != static_cast<int>(platform::message_box_result::yes)) return;

	// Save / discard / cancel, so a build never silently compiles stale text
	if (!prompt_save_all_modified()) return;

	if (!_tools)
	{
		_tools = std::make_unique<tools::runner>();
		_tools->spawn = spawn;
		_tools->on_started = [this](const tools::command& started)
		{
			_diagnostics_root = started.working_dir;
			begin_output(started.name);
		};
		_tools->on_output = [this](const tools::output_line& line, const bool starts_diagnostic)
		{
			append_output(line.text, starts_diagnostic);
		};
		_tools->on_finished = [this](const tools::result& result)
		{
			on_tool_finished(result);
		};
	}

	const auto waiting = tools_busy();
	const auto name = cmd.name;

	if (_tools->queue(std::move(cmd)) == 0) set_message("Too many dd commands are already waiting to run.");
	else if (waiting) set_message(std::format("'{}' will run when the current command finishes.", name));
}

void app_state::stop_dd()
{
	if (!tools_busy()) return;

	// The run ends when its process does, which can be after the tools it started
	append_output("> stopping", false);
	_tools->stop_all();
}

void app_state::on_tool_finished(const tools::result& result)
{
	// A command that could not be launched never announced itself
	if (!result.started)
	{
		_diagnostics_root = core::file_path{result.working_dir};
		begin_output(result.name);
	}

	end_output(result);
	_diagnostics = result.diagnostics;

	const auto errors = std::ranges::count(result.diagnostics, tools::severity::error, &tools::diagnostic::level);
	const auto warnings = std::ranges::count(result.diagnostics, tools::severity::warning, &tools::diagnostic::level);

	if (!result.started) set_message(std::format("'{}' could not be started.", result.name));
	else if (result.cancelled) set_message(std::format("'{}' was stopped.", result.name));
	else
		set_message(std::format("'{}' finished with exit code {}: {}, {}.", result.name, result.exit_code,
		                        counted(errors, "error"), counted(warnings, "warning")));

	// Format and project commands rewrite files, so the editor shows what is on disk now
	if (const auto item = active_item();
	    item && item->doc && !item->doc->is_modified() && item->doc->disk_modified_time() > 1 &&
	    platform::file_attributes(item->path).modified != item->doc->disk_modified_time())
		load_doc(item);

	// And what git says of the repository it ran in may have changed with them
	refresh_git(core::file_path{result.working_dir});
	update_bars();
}

std::span<const tools::diagnostic> app_state::current_diagnostics() const
{
	if (tools_busy()) return _tools->diagnostics();

	return _diagnostics;
}

int app_state::step_diagnostic_index(const int count, const int current, const int delta)
{
	if (count <= 0) return -1;

	if (current < 0) return delta >= 0 ? 0 : count - 1;

	return ((current + delta) % count + count) % count;
}

core::file_path app_state::resolve_diagnostic_path(const core::file_path& root, const std::string_view file)
{
	if (file.empty()) return {};

	// A path the tool printed whole: from a drive or a share, or on Linux from the root
	const auto absolute = core::is_path(file) || (file.size() > 2 && file[1] == ':') || file.starts_with("\\\\") ||
	                      file.starts_with("//");

	if (absolute) return core::file_path{file};

	if (root.is_empty()) return {};
	const auto slash = file.find_last_of("/\\");
	if (slash == std::string_view::npos) return core::folder_path{root.str()}.combine_file(file);
	auto folder = core::folder_path{root.str()}.combine(file.substr(0, slash));
	return folder.combine_file(file.substr(slash + 1));
}

void app_state::on_next(const bool forward)
{
	if (is_search(get_mode())) on_navigate_next(forward);
	else go_to_diagnostic(forward ? 1 : -1);
}

void app_state::go_to_diagnostic(const int delta)
{
	const auto diagnostics = current_diagnostics();

	if (diagnostics.empty())
	{
		set_message("No diagnostics. Build first.");
		return;
	}

	_diagnostic_index = step_diagnostic_index(static_cast<int>(diagnostics.size()), _diagnostic_index, delta);
	const auto& d = diagnostics[_diagnostic_index];

	if (_diagnostic_index < static_cast<int>(_diagnostic_lines.size()))
		select_output_line(_diagnostic_lines[_diagnostic_index]);

	auto message = std::format("{}/{}: {}{}", _diagnostic_index + 1, diagnostics.size(),
	                           d.code.empty() ? std::string{} : d.code + " ", d.text);

	if (!open_diagnostic(d, message)) set_message(std::move(message));
}

bool app_state::open_diagnostic(const tools::diagnostic& d, std::string message)
{
	// A linker error names an object file and no line, so there is nowhere to go
	if (d.line <= 0) return false;

	const auto path = resolve_diagnostic_path(_diagnostics_root, d.file);

	if (path.is_empty() || !platform::exists(path)) return false;

	open_path_and_select(item_in_browser(path), d.line - 1, std::max(d.column - 1, 0), 0, std::move(message));
	return true;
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
// Output pane
//

void app_state::clear_output()
{
	_diagnostics.clear();
	_diagnostic_lines.clear();
	_diagnostic_index = -1;
	_diagnostics_root = {};
	_output_dropped = 0;
	_output_doc->set_text({});

	if (_output_view) _output_view->set_buffer(_output_doc, highlight_output_line);

	invalidate(invalid::output_layout);
}

void app_state::begin_output(const std::string_view name)
{
	_output_doc->set_text(std::format("> {}", name));
	_output_view->set_buffer(_output_doc, highlight_output_line);
	_output_dropped = 0;
	_output_follow_tail = true;
	_diagnostic_lines.clear();
	_diagnostic_index = -1;
	_status_text = name;

	if (!_output_visible) show_output_panel(true);

	set_message(std::format("{}...", name));
	update_bars();
	invalidate(invalid::output_layout);
}

void app_state::append_output(const std::string_view text, const bool starts_diagnostic)
{
	auto& d = *_output_doc;

	// Following the stream is only welcome when the newest line is already on screen
	if (_output_view->at_bottom()) _output_follow_tail = true;

	const auto at = static_cast<int>(d.size()) - 1;
	d.append_line(text);
	_output_doc_events->line_count_changed(at, 1);

	if (starts_diagnostic) _diagnostic_lines.push_back(at + 1);

	// The pane keeps what the runner keeps: the first lines, a marker, then the newest
	constexpr auto marker = 1 + static_cast<int>(tools::runner::head_lines);
	const auto keep_from = static_cast<int>(d.size()) - static_cast<int>(tools::runner::tail_lines);
	const auto gap = keep_from - (marker + 1);

	if (gap >= static_cast<int>(output_drop_batch))
	{
		// The first time, the line that becomes the marker was output too
		_output_dropped += gap + (_output_dropped == 0 ? 1 : 0);
		d.drop_lines(marker + 1, gap);
		d[marker].update(std::format("... {} lines omitted ...", _output_dropped));
		_output_doc_events->line_count_changed(marker, -gap);
		_output_doc_events->lines_changed(marker, marker);

		for (auto& line : _diagnostic_lines)
		{
			if (line > marker + gap) line -= gap;
			else if (line >= marker) line = -1;
		}
	}

	if (const auto progress = _tools ? _tools->progress() : std::string_view{}; !progress.empty())
		set_message(std::format("{}: {}", progress, text));
	else if (!text.empty()) set_message(std::string(text));

	update_status();
}

void app_state::end_output(const tools::result& result)
{
	const auto seconds = static_cast<double>(result.elapsed_ms) / 1000.0;
	const auto errors = std::ranges::count(result.diagnostics, tools::severity::error, &tools::diagnostic::level);
	const auto warnings = std::ranges::count(result.diagnostics, tools::severity::warning, &tools::diagnostic::level);
	std::string summary;

	if (!result.started)
		summary = std::format("> could not start {}", _pwsh.is_empty() ? std::string_view("pwsh") : _pwsh.str());
	else if (result.cancelled) summary = std::format("> stopped after {:.1f} s", seconds);
	else
		summary = std::format("> exit code {} after {:.1f} s: {}, {}", result.exit_code, seconds,
		                      counted(errors, "error"), counted(warnings, "warning"));

	if (!result.failed_targets.empty())
		summary += std::format(", {}", counted(std::ssize(result.failed_targets), "failed target"));

	append_output(summary, false);

	// The status bar keeps what the last run came to, its command named in place of the Output pane's '>'
	_status_text = std::format("{}: {}", result.name, std::string_view(summary).substr(2));
}

void app_state::select_output_line(const int line)
{
	if (line < 0 || line >= static_cast<int>(_output_doc->size())) return;

	// Looking at a line is a request not to be moved off it
	_output_follow_tail = false;
	_output_doc->select(_output_doc->line_selection({0, line}, false));

	if (_output_visible) _output_view->ensure_visible({0, line});

	invalidate(invalid::output_layout);
}

bool app_state::open_output_line(const int line)
{
	if (line < 0 || line >= static_cast<int>(_output_doc->size())) return false;

	std::string text;
	(*_output_doc)[line].render(text);

	tools::diagnostic d;

	if (!tools::parse_line(text, d) || d.line <= 0)
	{
		set_message("This line does not name a place in a file.");
		return false;
	}

	// F8 carries on from the diagnostic that was opened
	if (const auto found = std::ranges::find(_diagnostic_lines, line); found != _diagnostic_lines.end())
		_diagnostic_index = static_cast<int>(found - _diagnostic_lines.begin());

	if (!open_diagnostic(d, std::format("{}{}", d.code.empty() ? std::string{} : d.code + " ", d.text)))
	{
		set_message(std::format("'{}' was not found.", d.file));
		return false;
	}

	set_focus(view_focus::text);
	return true;
}

//
// C++ navigation
//

bool app_state::is_indexable_source(const std::string_view path)
{
	static const std::set<std::string_view, core::iless> extensions = {
		".h", ".hpp", ".hh", ".hxx", ".inl", ".c", ".cpp", ".cc", ".cxx", ".ixx",
	};

	const auto dot = path.find_last_of("./\\");
	return dot != std::string_view::npos && path[dot] == '.' && extensions.contains(path.substr(dot));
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
		return;
	}

	_executor.background([t = shared_from_this(), generation, paths = std::move(paths)]
	{
		auto built = std::make_shared<cpp::index>();
		// Each source's time as it was read, so a change on disk since is known for one the index read before it
		auto times = std::make_shared<source_times>();

		for (const auto& path : paths)
		{
			(*times)[path] = platform::file_attributes(path).modified;
			const auto handle = platform::open_file(path, platform::file_open_mode::read);
			if (!handle || handle->size() > max_indexed_source_size) continue;

			std::string source;
			iterate_file_lines(handle, [&source](const std::string& line, int)
			{
				source += line;
				source += '\n';
			});

			if (source.size() <= max_indexed_source_size) built->update_file(built->add_file(path.str()), source);
		}

		// '#' reads a copy taken now, while the worker still holds the only reference to the index
		auto symbols = quick_open::make_symbol_catalog(*built);

		t->_executor.foreground([t, built, symbols = std::move(symbols), times = std::move(times), generation]
		{
			if (generation != t->_cpp_index_generation) return;
			t->_cpp_index = built;
			t->_symbols = symbols;
			t->_source_times = times;
			t->_goto_word.clear();
			t->reindex_open_documents();
		});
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

bool app_state::can_navigate_cpp() const
{
	return _focus == view_focus::text && is_edit_text(get_mode()) && _active_item && !_active_item->is_folder &&
	       !_active_item->is_deleted && doc() && doc()->encoding() != file_encoding::binary &&
	       is_indexable_source(_active_item->path.str());
}

app_state::caret_name app_state::name_at_caret() const
{
	const auto d = doc();

	if (!d || d->size() == 0) return {};

	const auto pos = d->cursor_pos();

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

	const auto score = [&](const cpp::symbol& s)
	{
		auto value = 0;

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

void app_state::go_to_definition()
{
	if (!can_navigate_cpp()) return;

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
	if (!continuing)
	{
		_goto_origin = active_item()->path;
		_goto_next = 0;
	}
	reindex_open_documents();
	const auto spelled = name.qualifier.empty() ? word : std::format("{}::{}", name.qualifier, word);
	const auto found = rank_candidates(filter_candidates(_cpp_index->find(word), name), _goto_origin);

	if (found.empty())
	{
		// The standard library is not in the folder, so nothing in it is the place to go
		const auto standard = name.qualifier == "std" || name.qualifier.starts_with("std::");
		set_message(standard ? std::format("{} is in the C++ standard library, outside this folder.", spelled)
		                     : std::format("No declaration of '{}' in this folder.", spelled));
		return;
	}

	_goto_word = word;
	const auto which = _goto_next % found.size();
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
		                                    dde::format_accelerator(def->command->accelerators.front()))
		                      : std::string("Go to Definition again for the next");
		message = std::format("{} of {}: {} \xE2\x80\x94 {}", which + 1, found.size(), message, next);
	}
	go_to_symbol(found[which], std::move(message));
}

void app_state::go_to_symbol(const cpp::symbol& s, std::string message)
{
	const auto path = core::file_path{_cpp_index->file_path(s.file)};

	if (path.is_empty()) return;

	const auto length = static_cast<int>(_cpp_index->name_of(s).size());

	if (const auto item = find_item_recursively(root_item(), path))
		open_path_and_select(item, static_cast<int>(s.line), static_cast<int>(s.column), length, std::move(message));
	else if (platform::exists(path)) load_doc(path);
}

std::vector<std::string> app_state::counterpart_names(const std::string_view name)
{
	const auto dot = name.find_last_of('.');

	if (dot == std::string_view::npos || !is_indexable_source(name)) return {};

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

void app_state::record_location()
{
	const auto item = active_item();

	if (!item || item->path.is_empty()) return;

	const auto pos = doc() ? doc()->cursor_pos() : text_location{};
	_back.push_back({item->path, pos.y, pos.x});
	_forward.clear();

	if (_back.size() > max_history) _back.erase(_back.begin());
}

void app_state::go_back()
{
	while (!_back.empty())
	{
		const auto item = find_item_recursively(root_item(), _back.back().path);
		if (item && !item->is_deleted && !item->is_folder) break;
		_back.pop_back();
	}
	if (_back.empty())
	{
		set_message("Nowhere to go back to.");
		return;
	}

	if (const auto item = active_item(); item && !item->path.is_empty())
	{
		const auto pos = doc() ? doc()->cursor_pos() : text_location{};
		_forward.push_back({item->path, pos.y, pos.x});
	}

	const auto entry = _back.back();
	_back.pop_back();

	if (const auto item = find_item_recursively(root_item(), entry.path))
	{
		set_focus(view_focus::text);
		open_path_and_select(item, entry.line, entry.column, 0);
	}
}

void app_state::go_forward()
{
	while (!_forward.empty())
	{
		const auto item = find_item_recursively(root_item(), _forward.back().path);
		if (item && !item->is_deleted && !item->is_folder) break;
		_forward.pop_back();
	}
	if (_forward.empty())
	{
		set_message("Nowhere to go forward to.");
		return;
	}

	if (const auto item = active_item(); item && !item->path.is_empty())
	{
		const auto pos = doc() ? doc()->cursor_pos() : text_location{};
		_back.push_back({item->path, pos.y, pos.x});
	}

	const auto entry = _forward.back();
	_forward.pop_back();

	if (const auto item = find_item_recursively(root_item(), entry.path))
	{
		set_focus(view_focus::text);
		open_path_and_select(item, entry.line, entry.column, 0);
	}
}

std::vector<ui::command_ptr> app_state::build_dd_menu()
{
	using cid = command_id;
	std::vector<ui::command_ptr> items;
	const auto available = [this]
	{
		return dd_available();
	};
	auto disabled = [&](const std::string_view text)
	{
		return make_ui_command(text, {}, false);
	};
	// Says why everything below is greyed out, or that dd.psd1 is still being read
	const auto unavailable = dd_unavailable_reason();
	if (!unavailable.empty()) items.push_back(disabled(std::format("({})", unavailable)));
	else if (_dd_reading) items.push_back(disabled("(Reading dd.psd1...)"));
	else if (!_dd.manifest) items.push_back(disabled("(dd.psd1 was not read: dd's own commands only)"));
	if (_repos.size() > 1) items.push_back(command_menu_item(cid::dd_choose_repository));
	if (!items.empty()) items.push_back(make_ui_separator());
	items.push_back(command_menu_item(cid::dd_build));
	items.push_back(command_menu_item(cid::dd_test));
	items.push_back(command_menu_item(cid::dd_run));
	auto submenu = [](std::string_view text, std::vector<ui::command_ptr> children)
	{
		auto command = make_ui_command(text);
		command->menu = [children = std::move(children)]
		{
			return children;
		};
		return command;
	};
	if (const auto targets = _dd.runnable_targets(); targets.size() > 1)
	{
		std::vector<ui::command_ptr> run;
		for (const auto& id : targets)
		{
			auto target = make_ui_command(ui::escape_mnemonic(id), [this, id]
			{
				if (!tools_busy()) run_dd({"run", id});
			}, available() && !tools_busy());
			if (!target->enable) target->disabled_reason = disabled_reason(cid::dd_run);
			run.push_back(std::move(target));
		}
		items.push_back(submenu("Run &Target", std::move(run)));
	}
	items.push_back(command_menu_item(cid::dd_stop));
	items.push_back(make_ui_separator());
	items.push_back(
		submenu("&Configuration", {command_menu_item(cid::dd_config_debug), command_menu_item(cid::dd_config_release),
	                               command_menu_item(cid::dd_config_both)}));
	std::vector<ui::command_ptr> labels;
	labels.push_back(make_ui_command("&All", [this] { _dd_label.clear(); }, available()));
	for (const auto& label : _dd.test_labels())
	{
		auto self = std::make_shared<std::weak_ptr<ui::command>>();
		auto item = make_ui_command(ui::escape_mnemonic(label), [this, label, self]
		{
			_dd_label = label;
			if (const auto command = self->lock()) command->checked = true;
		}, available());
		*self = item;
		item->checked = _dd_label == label;
		item->checkable = true;
		labels.push_back(std::move(item));
	}
	items.push_back(submenu("Test &Label", std::move(labels)));
	items.push_back(make_ui_separator());
	// dde never asks for a parameter's value, so a command that needs one says so and waits
	std::vector<ui::command_ptr> project_commands;
	for (const auto& c : _dd.commands)
	{
		auto text = ui::escape_mnemonic(c.name);
		if (!c.on_host) text += " (not on this host)";
		else if (const auto needs = c.needs(); !needs.empty())
			text += std::format(" (needs {})", join(needs, [](const std::string& value) { return value; }, ", "));
		else if (c.writes) text += "...";
		project_commands.push_back(
			make_ui_command(std::move(text), [this, c] { run_project_command(c); }, c.runnable() && dd_available()));
	}
	if (project_commands.empty()) project_commands.push_back(disabled("(None in dd.psd1)"));
	items.push_back(submenu("&Project Commands", std::move(project_commands)));
	items.push_back(make_ui_separator());
	// Next and Previous Diagnostic are Go's, and Build, Test, Run and Stop are above
	for (const auto id : {cid::dd_format, cid::dd_clean, cid::dd_doctor, cid::dd_targets, cid::dd_dependencies,
	                      cid::dd_refresh})
	{
		items.push_back(command_menu_item(id));
		if (id == cid::dd_dependencies) items.push_back(make_ui_separator());
	}

	// The first line says why dd's commands are dimmed, so none says it again as a menu brings it up to date
	const auto quiet = [&unavailable](const auto& self, const std::vector<ui::command_ptr>& commands) -> void
	{
		for (const auto& command : commands)
		{
			if (!command) continue;
			if (command->update)
				command->update = [unavailable, update = std::move(command->update)](ui::command& c)
				{
					update(c);
					if (c.disabled_reason == unavailable) c.disabled_reason.clear();
				};
			if (command->disabled_reason == unavailable) command->disabled_reason.clear();
			if (command->menu) self(self, command->menu());
		}
	};
	if (!unavailable.empty()) quiet(quiet, items);
	return items;
}

// About and test output are generated, not authored: read-only and never dirty
void app_state::show_generated_document(const core::file_path& path, const std::string& content)
{
	const auto unique_path = make_unique_child_path(root_item(), path, false);
	const auto d = std::make_shared<document>(*this, content, false);
	d->path(unique_path);
	d->read_only(true);

	const auto item = std::make_shared<index_item>(unique_path, std::string(unique_path.name().sv()), false, d);
	item->saved_view_content = view_content::markdown;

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
	else create_new_file(core::folder_path{save_folder().str()}.combine_file_ext("new", "md"), "");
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
	if (invalids & invalid::files_layout) _files_view->layout_list();
	if (invalids & invalid::search_layout) _search_view->layout_list();
	if (invalids & invalid::output_layout)
	{
		// Hidden, it keeps its lines and lays them out once shown, rather than at every line
		if (_output_view && _output_visible)
		{
			_output_view->layout();
			_output_view->recalc_vert_scrollbar();
			// Only now does the view know how tall the new output is
			if (std::exchange(_output_follow_tail, false))
			{
				_output_view->scroll_to_end();
				_output_view->recalc_vert_scrollbar();
			}
		}
	}
	if (invalids) refresh_bar_states();
	if (invalids && _frame) _frame->invalidate();
}

static std::shared_ptr<app_state> g_main_app;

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

	int run_dd_diagnostics(const std::string_view folder)
	{
		const auto root = folder.empty() ? core::file_path{platform::current_directory().text().sv()}
		                                 : core::file_path{folder};
		platform::write_stdout(std::format("Folder: {}\n", root.str()));
		if (!platform::exists(core::folder_path{root.str()}.combine_file("dd.ps1")))
		{
			platform::write_stdout("There is no dd.ps1 here, so the dd menu is disabled.\n");
			return 1;
		}
		if (!platform::exists(core::folder_path{root.str()}.combine(".dd").combine_file("core.ps1")))
		{
			platform::write_stdout("dd.ps1 here is the project's own script, not dd: there is no .dd beside it, so the "
			                       "dd menu is disabled.\n");
			return 1;
		}
		const auto pwsh = platform::find_executable("pwsh");
		if (pwsh.is_empty())
		{
			platform::write_stdout("pwsh was not found on PATH; dd needs PowerShell 7.4 or later.\n");
			return 1;
		}
		platform::write_stdout(std::format("pwsh: {}\n", pwsh.str()));
		if (!platform::exists(core::folder_path{root.str()}.combine_file("dd.psd1")))
		{
			platform::write_stdout("There is no dd.psd1 here, so the menu offers dd's own verbs only.\n");
			return 1;
		}
		tools::runner runner;
		std::optional<tools::result> read;
		runner.on_finished = [&](const tools::result& result)
		{
			read = result;
		};
		runner.queue(dd::manifest_probe(pwsh, root));
		const auto deadline = core::now() + 60.0;
		while (!read && core::now() < deadline) platform::pump_ui_tasks(std::chrono::milliseconds{100});
		if (!read)
		{
			platform::write_stdout("Timed out reading dd.psd1.\n");
			return 1;
		}
		const auto project = dd::parse_manifest(stdout_of(*read));
		if (!project.manifest)
		{
			platform::write_stdout(
				std::format("dd.psd1 could not be read (exit code {}), so the menu offers dd's own verbs only.\n",
			                read->exit_code));
			for (const auto& line : read->output) platform::write_stdout(std::format("  {}\n", line.text));
			return 1;
		}
		platform::write_stdout(std::format("Project: {}, default target {}\n", project.name,
		                                   project.default_target.empty() ? "(none)" : project.default_target));
		platform::write_stdout("Targets:\n");
		for (const auto& target : project.targets)
			platform::write_stdout(std::format("  {} ({}){}{}\n", target.id, target.kind,
			                                   target.test_label.empty() ? "" : ", test label " + target.test_label,
			                                   target.on_host ? "" : ", not for this host"));
		platform::write_stdout(std::format("Test labels: {}\n", join(project.test_labels(), [](const std::string& value)
		{ return value; }, ", ")));
		platform::write_stdout(project.can_run() ? std::format("Run: dd run {}\n", project.run_target())
		                                         : "Run: nothing here can be run\n");
		platform::write_stdout(std::format("Commands:{}\n", project.commands.empty() ? " (none)" : ""));
		for (const auto& command : project.commands)
		{
			auto state = std::string(command.writes ? "write" : "read");
			if (command.supports_dry_run) state += ", dry run";
			if (!command.on_host) state += ", not on this host";
			if (const auto needs = command.needs(); !needs.empty())
				state += ", needs " + join(needs, [](const std::string& value) { return value; }, ", ");
			platform::write_stdout(std::format("  {} ({}): {}\n", command.name, state, command.description));
		}
		return 0;
	}
}

// Handles the non-GUI command-line modes; also reports any file argument to open.
bool app_state::parse_command_line(const std::string_view command_line)
{
	_command_line = std::string(command_line);
	_command_line_file.clear();
	_console_mode = false;
	// An agent's session, or a single call of one of its tools, which the console answers
	_agent = ui::agent_host::from_command_line(*this, command_line);
	if (_agent && _agent->is_console()) return true;
	for (const auto& param : command_line_words(command_line))
	{
		if (core::icmp(param, "/test") == 0 || core::icmp(param, "--test") == 0) _console_mode = true;
		else if (core::icmp(param, "/dd") == 0 || core::icmp(param, "--dd") == 0) _console_mode = true;
		else if (core::icmp(param, "/index") == 0 || core::icmp(param, "--index") == 0) _console_mode = true;
		else if (param.starts_with("/dd:") || param.starts_with("--dd:") || param.starts_with("/spell:") ||
		         param.starts_with("--spell:") || param.starts_with("/index:") || param.starts_with("--index:"))
			_console_mode = true;
		// A leading slash is a switch on Windows, and the root of a path everywhere else
		else if (!param.starts_with('-') && (!param.starts_with('/') || !core::windows_path_semantics))
			_command_line_file = command_line_path(param);
	}
	return _console_mode;
}

int app_state::run_console_mode()
{
	if (_agent && _agent->is_console()) return _agent->run_tool_once();
	for (const auto& param : command_line_words(_command_line))
	{
		if (core::icmp(param, "/test") == 0 || core::icmp(param, "--test") == 0)
		{
			const auto result = run_all_tests_result();
			platform::write_stdout(result.output);
			return result.fail_count == 0 ? 0 : 1;
		}
		if (core::icmp(param, "/dd") == 0 || core::icmp(param, "--dd") == 0) return run_dd_diagnostics({});
		if (core::icmp(param, "/index") == 0 || core::icmp(param, "--index") == 0) return quick_open::run_benchmark({});
		if (param.starts_with("/index:") || param.starts_with("--index:"))
			return quick_open::run_benchmark(std::string_view(param).substr(param.find(':') + 1));
		if (param.starts_with("/spell:") || param.starts_with("--spell:"))
		{
			const auto colon = param.find(':');
			platform::write_stdout(spell_check_diagnostics(std::string_view(param).substr(colon + 1)));
			return 0;
		}
		if (param.starts_with("/dd:") || param.starts_with("--dd:"))
		{
			const auto colon = param.find(':');
			return run_dd_diagnostics(std::string_view(param).substr(colon + 1));
		}
	}
	return _console_exit_code;
}

// dde.ini lives beside the executable, or in the temp folder where that cannot be written: the process's one settings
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
	const auto folder = core::file_path{text("Recent", "Folder")};
	const auto document = core::file_path{text("Recent", "Document")};
	if (platform::is_directory(folder)) _startup_folder = folder;
	if (!document.is_empty() && platform::exists(document)) _startup_document = document;
	std::vector<recent_root_entry> recent;
	recent.reserve(max_recent_root_folders);
	for (size_t i = 0; i < max_recent_root_folders; ++i)
	{
		// Kept even when currently unreachable, so an offline drive is not forgotten
		recent.push_back({core::file_path{text("RecentFolders", recent_root_folder_config_key(i))},
		                  core::file_path{text("RecentFolders", recent_root_document_config_key(i))}});
	}
	restore_recent_root_folders(recent);
	for (size_t i = 0; i < saved_recent_files; ++i)
		if (const auto file = text("RecentFiles", std::format("File{}", i + 1)); !file.empty())
			_recent_files.emplace_back(file);
	// Restore font sizes from config
	if (const auto size = _settings->get<int>("Font", "ListSize")) _styles.list_font_height = std::clamp(*size, 8, 72);
	if (const auto size = _settings->get<int>("Font", "TextSize")) _styles.text_font_height = std::clamp(*size, 8, 72);
	if (const auto size = _settings->get<int>("Output", "FontSize"))
		_styles.output_font_height = std::clamp(*size, 8, 72);
	// Restore splitter positions from config
	if (const auto ratio = _settings->get<double>("Splitter", "PanelRatio"))
		_panel_splitter._ratio = std::clamp(*ratio, split_state::min_ratio, split_state::max_ratio);
	if (const auto ratio = _settings->get<double>("Output", "SplitterRatio"))
		_output_splitter._ratio = std::clamp(*ratio, split_state::min_ratio, split_state::max_ratio);
	if (const auto config = text("dd", "Configuration"); config == "release" || config == "both") _dd_config = config;
	_word_wrap = _settings->get("View", "WordWrap", _word_wrap);
	_spell_check_mode = parse_spell_check_mode(text("View", "SpellCheck"));
	_output_visible = _settings->get("Output", "Visible", false);
	update_styles();
	return true;
}

bool app_state::init(const std::string_view)
{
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
	const auto app = std::static_pointer_cast<ui::app>(shared_from_this());
	const auto host = std::weak_ptr<ui::frame_host>(std::static_pointer_cast<ui::frame_host>(shared_from_this()));
	// Create the main window, restoring its placement from config
	const auto placement = _agent ? platform::setting_file_ptr{} : _settings;
	_frame = ui::create_app_frame(app, placement, host, style);
	build_window_content();
	if (_frame) _frame->layout();
	// After a command has run - from a key, a menu, a button or an agent - the bars show what it changed
	ui::on_command_run([weak = weak_from_this()](const ui::command&)
	{
		if (const auto self = weak.lock()) self->update_bars();
	});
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

// The icons are glyphs of the font dde embeds, and the address box and popups are dark like the panes they sit over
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

	auto palette = ui::style::colors;
	palette.edit_background = ui::style::dark_edit_background;
	palette.edit_text = ui::style::dark_edit_text;
	ui::style::set_palette(palette);
}

void app_state::idle()
{
	on_idle();
}

// The frame ticks only while something waits on time: a search, for typing to pause; and what changed on disk, for its
// burst of changes to settle.
void app_state::frame_tick()
{
	const auto now = core::now_ms();
	if (_search_due_ms != 0 && now >= _search_due_ms)
	{
		_search_due_ms = 0;
		run_pending_search();
	}
	if (disk_changes_pending() && now - _disk_change_ms >= disk_settle_ms) apply_disk_changes();

	if (_search_due_ms != 0) platform::set_frame_delay(search_tick);
	else if (disk_changes_pending()) platform::set_frame_delay(disk_tick);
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
// Release the COM spell checker while COM is still initialised
void app_state::final_exit()
{
	reset_spell_checker();
}

bool app_state::text_input(std::string_view)
{
	return false;
}
ui::focus_mode app_state::focus_mode() const
{
	return _focus == view_focus::text || _focus == view_focus::address ? ui::focus_mode::text_edit
	                                                                   : ui::focus_mode::view;
}
void app_state::track_menu(const ui::frame_ptr& parent, core::recti bounds,
                           const std::vector<ui::command_ptr>& commands)
{
	if (parent) parent->track_menu(bounds, commands);
}

int main(const int argc, char* argv[])
{
	core::set_app_name("dde");
	auto app = std::make_shared<app_state>(platform::executor::process());
	return platform::run(app, argc, argv);
}
