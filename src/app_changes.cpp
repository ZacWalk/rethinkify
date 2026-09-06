// app_changes.cpp — A file's changes since the checkpoint, side by side in the document pane's place: the baseline - the
// text kept when the checkpoint was set, what git had at the checkpoint's commit, or HEAD before any checkpoint - beside
// the document as it is, unsaved edits and all, with the review's findings on it. Compare with Disk shows the document
// the same way beside its file as it is on disk

#include "pch.h"

#include "app_state.h"
#include "view_list_files.h"
#include "view_list_search.h"
#include "view_list_changes.h"

namespace
{
	// The document's lines as a file would hold them: a final newline ends the last line rather than starting another
	std::vector<std::string> working_lines(const document& d)
	{
		auto lines = app_state::snapshot_document_lines(d);
		if (!lines.empty() && lines.back().empty()) lines.pop_back();
		return lines;
	}
}

ui::element* app_state::document_pane() const
{
	if (_explore_shown && _explore_view) return _explore_view.get();
	if (_changes_shown && _diff_view) return _diff_view.get();
	return _doc_view.get();
}

list_view* app_state::left_pane() const
{
	if (is_search(get_mode())) return _search_view.get();
	if (_changes_panel && _changes_view) return _changes_view.get();
	return _files_view.get();
}

void app_state::place_panes()
{
	auto* const list = left_pane();
	if (_sidebar_root) _sidebar_root->set_body(list);
	if (_panel_element)
	{
		ui::element* sidebar = _sidebar_root ? static_cast<ui::element*>(_sidebar_root.get()) : list;
		_panel_element->children(sidebar, document_pane());
		// The divider beside the sidebar is the scrollbar of the panel under its tabs
		_panel_element->scrolled_view(list);
	}
	sync_sidebar_nav();
}

bool app_state::shows_changes_of(const index_item_ptr& item) const
{
	if (!item || item->is_folder || item->path.is_empty() || is_binary_extension(item->path)) return false;
	const auto repo = workspace::repository_of(_repos, item->path);
	return repo >= 0 && _repos[static_cast<size_t>(repo)].git;
}

bool app_state::can_show_changes() const
{
	return shows_changes_of(target_item());
}

void app_state::follow_changes(const index_item_ptr& item)
{
	if (!_changes_shown || item == _changes_item) return;
	// Against the disk the comparison is the one document's, which goes with it
	if (!_changes_against_disk && shows_changes_of(item)) show_changes(item);
	else close_changes();
}

void app_state::toggle_changes()
{
	// The document's comparison with the disk gives way to its changes against HEAD
	if (_changes_shown && !_changes_against_disk && (!file_list_has_focus() || target_item() == _changes_item))
	{
		record_location();
		close_changes();
		return;
	}
	if (const auto item = target_item())
	{
		record_location();
		show_changes(item);
	}
}

void app_state::make_diff_view()
{
	if (_diff_view) return;
	_diff_view = std::make_unique<diff_view>(*this);
	_diff_view->on_close = [this]
	{
		close_changes();
	};
	_diff_view->on_open_line = [this](const int line)
	{
		const auto shown = _changes_item;
		record_location();
		close_changes();
		if (shown && line >= 0) open_path_and_select(shown, line, 0, 0);
	};
	_diff_view->on_mark_reviewed = [this]
	{
		if (_changes_item && !_changes_against_disk) mark_reviewed_and_next();
	};
	_diff_view->on_add_note = [this]
	{
		add_note();
	};
}

void app_state::show_changes(const index_item_ptr& item)
{
	if (_explore_shown) show_explore(false);
	if (!shows_changes_of(item))
	{
		set_message("Only a file in a git repository has changes to show.");
		return;
	}
	if (find_git().is_empty())
	{
		set_message("git was not found on PATH.");
		return;
	}

	make_diff_view();
	_changes_item = item;
	const auto newly = !_changes_shown || _changes_against_disk;
	_changes_shown = true;
	_changes_against_disk = false;
	_diff_view->against_disk = false;
	if (newly)
	{
		_diff_view->set_model(nullptr);
		place_panes();
		if (_frame) _frame->layout();
		set_focus(view_focus::diff);
	}

	// The file becomes the document, as choosing it in the browser makes it; one still loading has its changes read
	// once it has loaded
	if (active_item() != item) load_doc(item);
	if (item->doc && (item->doc->disk_modified_time() != 1 || item->doc->is_modified())) refresh_changes();
	else _changes_pending = true;
}

bool app_state::can_compare_with_disk() const
{
	const auto item = active_item();
	return item && !item->is_folder && item->doc && item->doc->disk_modified_time() > 1 && item->path.is_save_valid() &&
	       item->doc->encoding() != file_encoding::binary;
}

void app_state::show_disk_changes(const index_item_ptr& item)
{
	if (!item || item != active_item() || !can_compare_with_disk())
	{
		set_message("Only a text document read from a file can be compared with the disk.");
		return;
	}

	make_diff_view();
	const auto newly = !_changes_shown || !_changes_against_disk;
	_changes_item = item;
	_changes_shown = true;
	_changes_against_disk = true;
	_diff_view->against_disk = true;
	if (newly)
	{
		_diff_view->set_model(nullptr);
		place_panes();
		if (_frame) _frame->layout();
		set_focus(view_focus::diff);
	}
	refresh_changes();
}

void app_state::refresh_changes()
{
	if (!_changes_shown || !_changes_item) return;
	if (_changes_against_disk) read_disk_changes(_changes_item, ++_changes_generation);
	else read_changes(_changes_item, ++_changes_generation);
}

void app_state::read_disk_changes(const index_item_ptr& item, const uint64_t generation)
{
	if (!item->doc) return;

	auto model = std::make_shared<diff_model>();
	model->path = item->path;
	model->right = working_lines(*item->doc);
	model->unsaved = item->doc->is_modified();
	model->highlight = highlight_for(item->doc);
	_changes_pending = true;

	// The file as it is on disk now, read and lined up beside the document off the UI thread; a file gone has no lines
	auto read = [model, path = item->path]
	{
		const auto data = load_lines(path);
		if (data.disk_modified_time == 0) model->head_missing = true;
		for (const auto& line : data.lines) model->left.emplace_back(line.view());
		if (!model->left.empty() && model->left.back().empty()) model->left.pop_back();
		model->build();
	};
	in_background(std::move(read), [this, model, generation]
	{
		if (generation != _changes_generation || !_changes_shown || !_diff_view) return;
		_changes_pending = false;
		_diff_view->set_model(model);
		describe_changes(*model);
	});
}

void app_state::read_changes(const index_item_ptr& item, const uint64_t generation)
{
	const auto index = workspace::repository_of(_repos, item->path);
	if (index < 0 || !item->doc) return;
	const auto encoding = item->doc->encoding();
	if (encoding == file_encoding::binary || encoding == file_encoding::utf16 || encoding == file_encoding::utf16be)
	{
		_changes_pending = false;
		_diff_view->set_model(nullptr);
		set_message(std::format("{} is not UTF-8 text, so its changes are not shown here.", item->name));
		return;
	}

	const auto& repo = _repos[static_cast<size_t>(index)];
	auto relative = item->path.str().substr(std::min(item->path.str().size(), repo.path.str().size() + 1));
	std::ranges::replace(relative, '\\', '/');

	auto model = std::make_shared<diff_model>();
	model->path = item->path;
	model->right = working_lines(*item->doc);
	model->unsaved = item->doc->is_modified();
	model->highlight = highlight_for(item->doc);
	_changes_pending = true;
	show_findings_of(item->path);

	// The text kept when the checkpoint was set is the baseline of a file that differed from HEAD then
	std::string rev = "HEAD";
	if (_checkpoint)
	{
		model->baseline = "checkpoint";
		auto key = item->path.str();
		std::ranges::replace(key, '\\', '/');
		if (const auto kept = _checkpoint->texts.find(key); kept != _checkpoint->texts.end())
		{
			in_background(
				[model, text = kept->second]
			{
				size_t pos = 0;
				while (pos < text->size())
				{
					auto end = text->find('\n', pos);
					if (end == std::string::npos) end = text->size();
					auto line = std::string_view(*text).substr(pos, end - pos);
					if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
					model->left.emplace_back(line);
					pos = end + 1;
				}
				model->build();
			}, [this, model, generation]
			{
				if (generation != _changes_generation || !_changes_shown || !_diff_view) return;
				_changes_pending = false;
				_diff_view->set_model(model);
				describe_changes(*model);
			});
			return;
		}
		if (const auto head = _checkpoint->heads.find(repo.path.str()); head != _checkpoint->heads.end())
			rev = head->second;
	}

	// HEAD's text, a line at a time as git writes it; a file not in HEAD has none
	platform::child_process_callbacks callbacks;
	callbacks.on_stdout_line = [model](const std::string_view line)
	{
		model->left.emplace_back(line);
	};
	callbacks.on_stderr_line = [](std::string_view) {};
	// The process may tell of its end once Rethinkify has gone, so it reaches Rethinkify through its scope
	callbacks.on_exit = _scope.guard([this, model, generation](const int code)
	{
		if (generation != _changes_generation) return;
		// Not destroyed inside its own callback
		_changes_retired = std::move(_changes_process);
		if (code != 0)
		{
			model->left.clear();
			model->head_missing = true;
		}
		in_background([model] { model->build(); }, [this, model, generation]
		{
			if (generation != _changes_generation || !_changes_shown || !_diff_view) return;
			_changes_pending = false;
			_diff_view->set_model(model);
			describe_changes(*model);
			std::vector<int> changed_lines;
			for (const auto& r : model->rows)
				if ((r.kind == diff::row_kind::added || r.kind == diff::row_kind::changed) && r.right >= 0)
					changed_lines.push_back(r.right);
			update_changed_symbols_for(model->path, changed_lines);
		});
	});

	_changes_process = spawn_git(_git_path, git::show_arguments(repo.path, relative, rev), repo.path,
	                             std::move(callbacks), {});
	if (!_changes_process)
	{
		_changes_pending = false;
		set_message("git could not be started.");
	}
}

void app_state::describe_changes(const diff_model& model)
{
	const auto name = std::string(model.path.name().sv());
	const auto against = _changes_against_disk ? std::string("the file on disk")
	                     : _checkpoint         ? std::string("the checkpoint")
	                                           : std::string("HEAD");
	if (_changes_against_disk && model.head_missing)
	{
		set_message(std::format("{} is no longer on disk: Save writes it back. Escape goes back to the editor.", name));
		return;
	}
	if (model.added + model.removed == 0)
	{
		set_message(_changes_against_disk ? std::format("{}: the same as the file on disk.", name)
		                                  : std::format("{}: no changes against {}.", name, against));
		return;
	}
	const auto* next = get_commands().find(command_id::git_next_change);
	const auto keys = next ? ui::accelerator_text(*next->command) : std::string{};
	// A file in the review says how its one-key decisions go
	const auto in_review = !_changes_against_disk && review_entry(model.path) != nullptr;
	set_message(std::format("{}: +{} \xE2\x88\x92{} against {}{}. {}", name, model.added, model.removed, against,
	                        keys.empty() ? std::string{} : std::format("; {} for the next change", keys),
	                        in_review ? "Space marks it reviewed and opens the next, F writes a note, Escape goes back "
	                                    "to the editor."
	                                  : "Escape goes back to the editor."));
}

void app_state::close_changes()
{
	if (!_changes_shown) return;
	const auto had_focus = _focus == view_focus::diff;
	_changes_shown = false;
	_changes_against_disk = false;
	_changes_pending = false;
	_changes_item.reset();
	++_changes_generation;
	if (_changes_process) _changes_process->terminate();
	place_panes();
	if (_frame) _frame->layout();
	if (had_focus) set_focus(view_focus::text);
	update_info_message();
	invalidate(invalid::doc | invalid::windows);
}

void app_state::step_change(const bool forward)
{
	if (_diff_view && _changes_shown) (void)_diff_view->step_change(forward);
}
