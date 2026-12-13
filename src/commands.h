// commands.h — The command table: each entry, the ui::command it makes and its name, and the set its keys run through
#pragma once

#include "app.h"
#include "libdesktop/ui/menu_bar.h"

namespace rethinkify
{
	namespace key_mod
	{
		constexpr uint32_t none = 0;
		constexpr uint32_t shift = platform::keyboard_accelerator_t::shift;
		constexpr uint32_t ctrl = platform::keyboard_accelerator_t::primary;
		constexpr uint32_t alt = platform::keyboard_accelerator_t::alt;
	}
	inline platform::keyboard_accelerator_t accelerator(platform::key key, uint32_t state = 0)
	{
		return {.key = key, .key_state = state};
	}
	inline std::string format_accelerator(const platform::keyboard_accelerator_t& a)
	{
		return platform::format_keyboard_accelerator({a});
	}
}

enum class command_id : int
{
	none = 0,
	// File
	file_new = 1001,
	file_open,
	file_save,
	file_save_as,
	file_save_all,
	// Edit (menu)
	edit_undo,
	edit_redo,
	edit_cut,
	edit_copy,
	edit_paste,
	edit_delete,
	edit_select_all,
	edit_format_document,
	edit_reformat,
	edit_sort_remove_duplicates,
	edit_calc_selection,
	// App
	app_about,
	app_exit,
	help_run_tests,
	help_check_updates,
	help_new_version,
	help_send_crash_reports,
	edit_spell_check,
	edit_search_files,
	// View
	view_word_wrap,
	view_navigate_mode,
	view_refresh_folder,
	view_next_result,
	view_prev_result,
	view_toggle_changes,
	view_explore,
	view_sidebar_overview,
	// Review: the checkpoint, the findings, notes for the agent
	review_checkpoint,
	review_clear_checkpoint,
	review_next_finding,
	review_previous_finding,
	review_mark_reviewed,
	review_add_note,
	review_copy_prompt,
	review_check_dependencies_online,
	// Projects: a console in the folder of the document's project, running its command or not
	project_run,
	project_build,
	project_test,
	project_console,
	// Navigate
	nav_go_to_definition,
	nav_find_references,
	nav_switch_header_source,
	nav_go_to_test,
	nav_back,
	nav_forward,
	// The address box
	nav_quick_open,
	nav_command_palette,
	nav_go_to_line,
	nav_go_to_symbol,
	nav_go_to_workspace_symbol,
	file_open_recent,
	// The Chrome-style main menu and what is new in it
	file_open_folder,
	view_zoom_in,
	view_zoom_out,
	view_zoom_reset,
	view_full_screen,
	app_menu,
	// git, read alone: a file's changes against HEAD side by side
	git_show_changes,
	git_next_change,
	git_previous_change,
	git_next_changed_file,
	git_previous_changed_file,
	git_refresh,
	// A file, in the editor or the folder browser
	file_rename,
	file_new_folder,
	file_reveal,
	file_copy_path,
	file_copy_relative_path,
	// Text in the document
	edit_find,
	// A document whose file changed on disk underneath it
	file_compare_disk,
	file_reload,
};

// What a command is called where its text is not - its ui::command's id, by which an agent runs it, a test finds it and
// a menu's copy of it leads back to the table: its command_id spelled out, "file_open_folder"
[[nodiscard]] std::string_view command_name(command_id id);

// What showing a file in the system's file browser is called there
inline std::string_view reveal_menu_text()
{
	return platform::reveal_in_file_browser_label();
}

// An entry of the command table: the ui::command it makes - its name, menu text, keys and what it runs - and what Rethinkify
// keeps beside it
struct command_def
{
	command_id id = command_id::none;
	std::string description;
	// What the command's update reads: whether it can run now, and whether it is checked
	std::function<bool()> is_enabled;
	std::function<bool()> is_checked;
	ui::command_ptr command;

	// accel_alt binds the command a second time; chord is the key a chord starts with, as VS Code's do: Ctrl+K, then
	// accel
	command_def(std::string description, std::string menu_text, command_id id, platform::keyboard_accelerator_t accel,
	            std::function<bool()> enabled, std::function<bool()> checked, std::function<void()> execute,
	            platform::keyboard_accelerator_t accel_alt = {}, platform::keyboard_accelerator_t chord = {});
};

class app_commands
{
	std::vector<command_def> _defs;
	// The table's commands, which their keys run - an accelerator, or a chord's two keys - while they are enabled
	ui::command_set _set;

public:
	void set_commands(std::vector<command_def> defs);
	[[nodiscard]] const std::vector<command_def>& defs() const { return _defs; }
	[[nodiscard]] const command_def* find(command_id id) const;
	// The entry a command's id names, as a menu's copy of the command carries it
	[[nodiscard]] const command_def* find(std::string_view name) const;
	[[nodiscard]] ui::command_set& set() { return _set; }
};

index_item_ptr find_item_recursively(const index_item_ptr& item, const core::file_path& path);
