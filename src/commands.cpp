// commands.cpp — The command table's entries: the ui::command each makes, its name, and finding it
#include "pch.h"
#include "commands.h"
#include "app_state.h"

std::string_view command_name(const command_id id)
{
	using cid = command_id;
	switch (id)
	{
	case cid::none: return {};
	case cid::file_new: return "file_new";
	case cid::file_open: return "file_open";
	case cid::file_save: return "file_save";
	case cid::file_save_as: return "file_save_as";
	case cid::file_save_all: return "file_save_all";
	case cid::edit_undo: return "edit_undo";
	case cid::edit_redo: return "edit_redo";
	case cid::edit_cut: return "edit_cut";
	case cid::edit_copy: return "edit_copy";
	case cid::edit_paste: return "edit_paste";
	case cid::edit_delete: return "edit_delete";
	case cid::edit_select_all: return "edit_select_all";
	case cid::edit_format_document: return "edit_format_document";
	case cid::edit_reformat: return "edit_reformat";
	case cid::edit_sort_remove_duplicates: return "edit_sort_remove_duplicates";
	case cid::edit_calc_selection: return "edit_calc_selection";
	case cid::app_about: return "app_about";
	case cid::app_exit: return "app_exit";
	case cid::help_run_tests: return "help_run_tests";
	case cid::help_check_updates: return "help_check_updates";
	case cid::help_new_version: return "help_new_version";
	case cid::help_send_crash_reports: return "help_send_crash_reports";
	case cid::edit_spell_check: return "edit_spell_check";
	case cid::edit_search_files: return "edit_search_files";
	case cid::view_word_wrap: return "view_word_wrap";
	case cid::view_navigate_mode: return "view_navigate_mode";
	case cid::view_refresh_folder: return "view_refresh_folder";
	case cid::view_next_result: return "view_next_result";
	case cid::view_prev_result: return "view_prev_result";
	case cid::view_toggle_changes: return "view_toggle_changes";
	case cid::view_explore: return "view_explore";
	case cid::view_sidebar_overview: return "view_sidebar_overview";
	case cid::review_checkpoint: return "review_checkpoint";
	case cid::review_clear_checkpoint: return "review_clear_checkpoint";
	case cid::review_next_finding: return "review_next_finding";
	case cid::review_previous_finding: return "review_previous_finding";
	case cid::review_mark_reviewed: return "review_mark_reviewed";
	case cid::review_add_note: return "review_add_note";
	case cid::review_copy_prompt: return "review_copy_prompt";
	case cid::review_check_dependencies_online: return "review_check_dependencies_online";
	case cid::project_run: return "project_run";
	case cid::project_build: return "project_build";
	case cid::project_test: return "project_test";
	case cid::project_console: return "project_console";
	case cid::nav_go_to_definition: return "nav_go_to_definition";
	case cid::nav_find_references: return "nav_find_references";
	case cid::nav_switch_header_source: return "nav_switch_header_source";
	case cid::nav_go_to_test: return "nav_go_to_test";
	case cid::nav_back: return "nav_back";
	case cid::nav_forward: return "nav_forward";
	case cid::nav_quick_open: return "nav_quick_open";
	case cid::nav_command_palette: return "nav_command_palette";
	case cid::nav_go_to_line: return "nav_go_to_line";
	case cid::nav_go_to_symbol: return "nav_go_to_symbol";
	case cid::nav_go_to_workspace_symbol: return "nav_go_to_workspace_symbol";
	case cid::file_open_recent: return "file_open_recent";
	case cid::file_open_folder: return "file_open_folder";
	case cid::view_zoom_in: return "view_zoom_in";
	case cid::view_zoom_out: return "view_zoom_out";
	case cid::view_zoom_reset: return "view_zoom_reset";
	case cid::view_full_screen: return "view_full_screen";
	case cid::app_menu: return "app_menu";
	case cid::git_show_changes: return "git_show_changes";
	case cid::git_next_change: return "git_next_change";
	case cid::git_previous_change: return "git_previous_change";
	case cid::git_next_changed_file: return "git_next_changed_file";
	case cid::git_previous_changed_file: return "git_previous_changed_file";
	case cid::git_refresh: return "git_refresh";
	case cid::file_rename: return "file_rename";
	case cid::file_new_folder: return "file_new_folder";
	case cid::file_reveal: return "file_reveal";
	case cid::file_copy_path: return "file_copy_path";
	case cid::file_copy_relative_path: return "file_copy_relative_path";
	case cid::edit_find: return "edit_find";
	case cid::file_compare_disk: return "file_compare_disk";
	case cid::file_reload: return "file_reload";
	}
	return {};
}

command_def::command_def(std::string description, std::string menu_text, const command_id id,
                         const platform::keyboard_accelerator_t accel, std::function<bool()> enabled,
                         std::function<bool()> checked, std::function<void()> execute,
                         const platform::keyboard_accelerator_t accel_alt,
                         const platform::keyboard_accelerator_t chord) :
	id(id), description(std::move(description)), is_enabled(std::move(enabled)), is_checked(std::move(checked))
{
	ui::command made{.id = std::string(command_name(id)),
	                 .text = std::move(menu_text),
	                 .chord = chord,
	                 .checkable = static_cast<bool>(is_checked),
	                 .invoke = std::move(execute)};
	for (const auto& key : {accel, accel_alt})
		if (key.key != platform::key::none) made.accelerators.push_back(key);
	command = std::make_shared<ui::command>(std::move(made));
}

void app_commands::set_commands(std::vector<command_def> defs)
{
	_defs = std::move(defs);
	for (const auto& def : _defs) _set.add(def.command);
}

const command_def* app_commands::find(const command_id id) const
{
	const auto found = std::ranges::find(_defs, id, &command_def::id);
	return found == _defs.end() ? nullptr : &*found;
}

const command_def* app_commands::find(const std::string_view name) const
{
	if (name.empty()) return nullptr;
	const auto found = std::ranges::find_if(_defs, [name](const command_def& def) { return def.command->id == name; });
	return found == _defs.end() ? nullptr : &*found;
}

index_item_ptr find_item_recursively(const index_item_ptr& item, const core::file_path& path)
{
	if (!item) return nullptr;
	if (item->path == path) return item;
	for (const auto& child : item->children)
		if (const auto found = find_item_recursively(child, path)) return found;
	return nullptr;
}
