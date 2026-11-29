// app_changes.cpp — A file's changes against HEAD, side by side in the document pane's place: what git has of the file,
// read with one read-only command, beside the document as it is, unsaved edits and all. Compare with Disk shows the
// document the same way beside its file as it is on disk

#include "pch.h"

#include "app_state.h"
#include "view_list_files.h"
#include "view_list_search.h"
#include "view_output.h"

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

ui::element_ptr app_state::document_pane() const
{
	if (_changes_shown && _diff_view) return std::static_pointer_cast<ui::element>(_diff_view);
	return std::static_pointer_cast<ui::element>(_doc_view);
}

void app_state::place_panes()
{
	if (_output_element)
		_output_element->children(document_pane(), std::static_pointer_cast<ui::element>(_output_view));
	if (_panel_element)
		_panel_element->children(is_search(get_mode()) ? std::static_pointer_cast<ui::element>(_search_view)
		                                               : std::static_pointer_cast<ui::element>(_files_view),
		                         _output_visible ? std::static_pointer_cast<ui::element>(_output_element)
		                                         : document_pane());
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
		close_changes();
		return;
	}
	if (const auto item = target_item()) show_changes(item);
}

void app_state::make_diff_view()
{
	if (_diff_view) return;
	_diff_view = std::make_shared<diff_view>(*this);
	_diff_view->on_close = [this]
	{
		close_changes();
	};
	_diff_view->on_open_line = [this](const int line)
	{
		const auto shown = _changes_item;
		close_changes();
		if (shown && line >= 0) open_path_and_select(shown, line, 0, 0);
	};
}

void app_state::show_changes(const index_item_ptr& item)
{
	if (!shows_changes_of(item))
	{
		set_message("Only a file in a git repository has changes to show.");
		return;
	}
	if (!_git_searched)
	{
		_git_searched = true;
		_git_path = platform::find_executable("git");
	}
	if (_git_path.is_empty())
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
	_executor.background([weak = weak_from_this(), model, path = item->path, generation]
	{
		const auto data = load_lines(path);
		if (data.disk_modified_time == 0) model->head_missing = true;
		for (const auto& line : data.lines) model->left.emplace_back(line.view());
		if (!model->left.empty() && model->left.back().empty()) model->left.pop_back();
		model->build();

		if (const auto s = weak.lock())
			s->_executor.foreground([weak, model, generation]
			{
				const auto app = weak.lock();
				if (!app || generation != app->_changes_generation || !app->_changes_shown || !app->_diff_view) return;
				app->_changes_pending = false;
				app->_diff_view->set_model(model);
				app->describe_changes(*model);
			});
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

	// HEAD's text, a line at a time as git writes it; a file not in HEAD has none
	platform::child_process_callbacks callbacks;
	callbacks.on_stdout_line = [model](const std::string_view line)
	{
		model->left.emplace_back(line);
	};
	callbacks.on_stderr_line = [](std::string_view) {};
	callbacks.on_exit = [weak = weak_from_this(), model, generation](const int code)
	{
		const auto self = weak.lock();
		if (!self || generation != self->_changes_generation) return;
		// Not destroyed inside its own callback
		self->_changes_retired = std::move(self->_changes_process);
		if (code != 0)
		{
			model->left.clear();
			model->head_missing = true;
		}
		self->_executor.background([weak, model, generation]
		{
			model->build();
			if (const auto s = weak.lock())
				s->_executor.foreground([weak, model, generation]
				{
					const auto app = weak.lock();
					if (!app || generation != app->_changes_generation || !app->_changes_shown || !app->_diff_view)
						return;
					app->_changes_pending = false;
					app->_diff_view->set_model(model);
					app->describe_changes(*model);
				});
		});
	};

	_changes_process = spawn_git(_git_path, git::show_arguments(repo.path, relative), repo.path, std::move(callbacks));
	if (!_changes_process)
	{
		_changes_pending = false;
		set_message("git could not be started.");
	}
}

void app_state::describe_changes(const diff_model& model)
{
	const auto name = std::string(model.path.name().sv());
	const auto against = _changes_against_disk ? std::string_view("the file on disk") : std::string_view("HEAD");
	if (_changes_against_disk && model.head_missing)
	{
		set_message(std::format("{} is no longer on disk: Save writes it back. Escape goes back to the editor.", name));
		return;
	}
	if (model.added + model.removed == 0)
	{
		set_message(_changes_against_disk ? std::format("{}: the same as the file on disk.", name)
		                                  : std::format("{}: no changes against HEAD.", name));
		return;
	}
	const auto* next = get_commands().find(command_id::git_next_change);
	const auto keys = next ? ui::accelerator_text(*next->command) : std::string{};
	set_message(std::format("{}: +{} \xE2\x88\x92{} against {}{}. Escape goes back to the editor.", name, model.added,
	                        model.removed, against,
	                        keys.empty() ? std::string{} : std::format("; {} for the next change", keys)));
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
