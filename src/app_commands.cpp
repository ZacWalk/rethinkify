// app_commands.cpp — Command definitions and menu construction

#include "pch.h"

#include "app.h"
#include "calc.h"
#include "document.h"
#include "commands.h"
#include "view_doc.h"
#include "view_list.h"
#include "view_text.h"
#include "app_state.h"

namespace
{
	// The symbol a command's menu item, button or row cell shows
	icon_index command_icon(const command_id id)
	{
		using cid = command_id;
		switch (id)
		{
		case cid::file_new: return icon_index::new_file;
		case cid::file_open: return icon_index::open_file;
		case cid::file_open_folder: return icon_index::open_folder;
		case cid::file_open_recent: return icon_index::history;
		case cid::file_save: return icon_index::save;
		case cid::file_save_as: return icon_index::save_as;
		case cid::file_save_all: return icon_index::save_all;
		case cid::app_exit: return icon_index::exit;
		case cid::edit_undo: return icon_index::undo;
		case cid::edit_redo: return icon_index::redo;
		case cid::edit_cut: return icon_index::cut;
		case cid::edit_copy: return icon_index::copy;
		case cid::edit_paste: return icon_index::paste;
		case cid::edit_delete: return icon_index::erase;
		case cid::edit_select_all: return icon_index::select_all;
		case cid::edit_reformat: return icon_index::reformat;
		case cid::edit_sort_remove_duplicates: return icon_index::sort;
		case cid::edit_calc_selection: return icon_index::calculate;
		case cid::edit_spell_check: return icon_index::spelling;
		case cid::edit_search_files: return icon_index::search;
		case cid::app_about: return icon_index::about;
		case cid::help_run_tests: return icon_index::test;
		case cid::view_word_wrap: return icon_index::word_wrap;
		case cid::view_toggle_markdown: return icon_index::markdown;
		case cid::view_refresh_folder: return icon_index::refresh;
		case cid::view_next_result: return icon_index::next;
		case cid::view_prev_result: return icon_index::previous;
		case cid::view_toggle_output: return icon_index::output;
		case cid::view_zoom_in: return icon_index::zoom_in;
		case cid::view_zoom_out: return icon_index::zoom_out;
		case cid::view_full_screen: return icon_index::full_screen;
		case cid::dd_build: return icon_index::build;
		case cid::dd_test: return icon_index::test;
		case cid::dd_run: return icon_index::run;
		case cid::dd_stop: return icon_index::stop;
		case cid::dd_next_diagnostic: return icon_index::next;
		case cid::dd_prev_diagnostic: return icon_index::previous;
		case cid::dd_refresh: return icon_index::refresh;
		case cid::dd_choose_repository: return icon_index::repository;
		case cid::nav_go_to_definition: return icon_index::code;
		case cid::nav_switch_header_source: return icon_index::switch_file;
		case cid::nav_back: return icon_index::back;
		case cid::nav_forward: return icon_index::forward;
		case cid::nav_quick_open: return icon_index::document;
		case cid::nav_command_palette: return icon_index::command;
		case cid::nav_go_to_line: return icon_index::go_to_line;
		case cid::nav_go_to_symbol: return icon_index::symbol;
		case cid::nav_go_to_workspace_symbol: return icon_index::workspace_symbol;
		case cid::app_menu: return icon_index::more;
		case cid::git_show_changes: return icon_index::changes;
		case cid::git_next_change: return icon_index::next;
		case cid::git_previous_change: return icon_index::previous;
		case cid::git_refresh: return icon_index::branch;
		case cid::file_rename: return icon_index::rename;
		case cid::file_new_folder: return icon_index::new_folder;
		case cid::file_reveal: return icon_index::reveal;
		case cid::file_copy_path:
		case cid::file_copy_relative_path: return icon_index::copy_path;
		case cid::edit_find: return icon_index::find;
		case cid::file_compare_disk: return icon_index::changes;
		case cid::file_reload: return icon_index::refresh;
		default: return icon_index::none;
		}
	}
}

std::string app_state::disabled_reason(const command_id id) const
{
	using cid = command_id;
	const auto read_only = doc() && doc()->is_read_only();
	const auto not_editing = inline_edit_has_focus() || !is_edit_text(get_mode());
	switch (id)
	{
	case cid::file_save:
	case cid::file_save_as: return read_only ? "The document is read-only" : "No document is open";
	case cid::edit_undo: return not_editing || read_only ? "Only in the text editor" : "Nothing to undo";
	case cid::edit_redo: return not_editing || read_only ? "Only in the text editor" : "Nothing to redo";
	case cid::edit_cut:
	case cid::edit_copy:
	case cid::edit_delete: return "Nothing is selected";
	case cid::edit_paste:
		return _focus == view_focus::text && can_edit_document() ? "The clipboard holds no text"
		                                                         : "Nothing here takes text";
	case cid::edit_calc_selection:
		return not_editing || read_only ? "Only in the text editor" : "Select an expression first";
	case cid::edit_reformat:
	case cid::edit_sort_remove_duplicates:
	case cid::edit_spell_check:
	case cid::view_word_wrap: return read_only ? "The document is read-only" : "Only in the text editor";
	case cid::view_next_result:
	case cid::view_prev_result: return "Find something first, or search in files";
	case cid::edit_find: return "Only in the text editor";
	case cid::git_show_changes: return "Only a saved file in a git repository";
	case cid::git_next_change:
	case cid::git_previous_change: return _changes_shown ? "No changes against HEAD" : "Only while changes show";
	case cid::git_refresh: return "This folder holds no git repository";
	case cid::file_rename: return "Only a saved file or a folder";
	case cid::file_compare_disk: return "Only a text document read from a file";
	case cid::file_reload: return "Only a document read from a file still on disk";
	case cid::file_reveal:
	case cid::file_copy_path:
	case cid::file_copy_relative_path: return "Only a saved file or a folder";
	case cid::dd_run:
		if (tools_busy()) return "Wait for the current dd command to finish";
		if (_dd_reading) return "Reading dd.psd1";
		if (dd_available()) return "Nothing here can be run on this system";
		[[fallthrough]];
	case cid::dd_build:
	case cid::dd_test:
	case cid::dd_config_debug:
	case cid::dd_config_release:
	case cid::dd_config_both:
	case cid::dd_format:
	case cid::dd_clean:
	case cid::dd_doctor:
	case cid::dd_targets:
	case cid::dd_dependencies: return dd_unavailable_reason();
	case cid::dd_stop: return "Nothing is running";
	case cid::dd_refresh: return "No repository holds dd";
	case cid::dd_next_diagnostic:
	case cid::dd_prev_diagnostic: return "No errors or warnings";
	case cid::dd_choose_repository: return "This folder holds no repository";
	case cid::nav_go_to_definition:
	case cid::nav_switch_header_source:
		// With a C or C++ source on screen, what is missing is the keyboard in the editor
		return _focus != view_focus::text && _active_item && !_active_item->is_folder &&
		               is_indexable_source(_active_item->path.str())
		           ? "Only in the text editor"
		           : "Only in a C or C++ source";
	case cid::nav_back: return "Nowhere to go back to";
	case cid::nav_forward: return "Nowhere to go forward to";
	case cid::view_zoom_in: return "The text is as large as it goes";
	case cid::view_zoom_out: return "The text is as small as it goes";
	default: return "Not available now";
	}
}

ui::command_ptr app_state::command_menu_item(const command_id id, std::function<void()> action_override,
                                             std::function<bool()> is_enabled_override,
                                             std::function<bool()> is_checked_override, std::string text_override) const
{
	const auto* def = get_commands().find(id);
	if (!def) return make_ui_separator();

	// A copy, which a menu may change - its text, what it runs - leaving the table's own to its keys and an agent
	auto command = std::make_shared<ui::command>(*def->command);
	// Chosen, it runs what the table's runs then, which an agent's session wraps in its tiers once it starts
	if (action_override) command->invoke = std::move(action_override);
	else
		command->invoke = [table = def->command]
		{
			if (table->invoke) table->invoke();
		};
	if (is_enabled_override)
	{
		command->update =
			[this, id, update = std::move(command->update), enabled = std::move(is_enabled_override)](ui::command& c)
		{
			update(c);
			if (!c.enable || enabled()) return;
			c.enable = false;
			c.disabled_reason = disabled_reason(id);
		};
	}
	if (is_checked_override)
	{
		command->checkable = true;
		command->update =
			[update = std::move(command->update), checked = std::move(is_checked_override)](ui::command& c)
		{
			update(c);
			c.checked = checked();
		};
	}
	if (!text_override.empty()) command->text = std::move(text_override);
	ui::update_command(*command);
	return command;
}

std::vector<command_def> app_state::make_commands()
{
	// clang-format off
	std::vector<command_def> defs = {
		// ── File ───────────────────────────────────────────────────────
		{
			"Create a new document",
			"&New File", command_id::file_new, {'N', dde::key_mod::ctrl},
			nullptr, nullptr,
			[this] { on_new(); }
		},
		{
			"Open a file",
			"&Open File...", command_id::file_open, {'O', dde::key_mod::ctrl},
			nullptr, nullptr,
			[this] { on_open(); }
		},
		{
			"Open a folder as the workspace",
			"Open &Folder...", command_id::file_open_folder, {'O', dde::key_mod::ctrl},
			nullptr, nullptr,
			[this] { on_open_folder(); },
			{}, {'K', dde::key_mod::ctrl}
		},
		{
			"Save the current file",
			"&Save", command_id::file_save, {'S', dde::key_mod::ctrl},
			[this] { return doc() && !doc()->is_read_only(); }, nullptr,
			[this] { on_save(); }
		},
		{
			"Save the current file as...",
			"Save &As...", command_id::file_save_as, {},
			[this] { return doc() && !doc()->is_read_only(); }, nullptr,
			[this] { on_save_as(); }
		},
		{
			"Save all modified files",
			"Save A&ll", command_id::file_save_all,
			{'S', dde::key_mod::ctrl | dde::key_mod::shift},
			nullptr, nullptr,
			[this] { save_all(); }
		},
		{
			"Show the document beside its file as it is on disk, or go back to the editor",
			"Compare with &Disk", command_id::file_compare_disk, {},
			[this] { return (_changes_shown && _changes_against_disk) || can_compare_with_disk(); },
			[this] { return _changes_shown && _changes_against_disk; },
			[this]
			{
				if (_changes_shown && _changes_against_disk) close_changes();
				else show_disk_changes(active_item());
			}
		},
		{
			"Read the document's file again as it is on disk, throwing away unsaved edits",
			"Re&load from Disk", command_id::file_reload, {},
			[this] { return can_reload_from_disk(); }, nullptr,
			[this] { reload_from_disk(); }
		},
		{
			"Exit the application",
			"E&xit", command_id::app_exit, {},
			nullptr, nullptr,
			[this] { if (_frame) _frame->close(); else platform::quit(); }
		},
		{
			"Show the main menu: settings and more",
			"Settings and More", command_id::app_menu, {'F', dde::key_mod::alt},
			nullptr, nullptr,
			[this] { open_main_menu(); }
		},

		// ── Edit ───────────────────────────────────────────────────────
		{
			"Undo the last edit",
			"&Undo", command_id::edit_undo, {'Z', dde::key_mod::ctrl},
			[this] { return can_edit_document() && doc()->can_undo(); }, nullptr,
			[this]
			{
				if (!doc()->can_undo())
				{
					set_message("Nothing to undo.");
					return;
				}
				doc()->edit_undo();
			},
			{platform::keys::BACK, dde::key_mod::alt}
		},
		{
			"Redo the last undone edit",
			"&Redo", command_id::edit_redo, {'Y', dde::key_mod::ctrl},
			[this] { return can_edit_document() && doc()->can_redo(); }, nullptr,
			[this]
			{
				if (!doc()->can_redo())
				{
					set_message("Nothing to redo.");
					return;
				}
				doc()->edit_redo();
			}
		},
		{
			"Cut selection to clipboard",
			"Cu&t", command_id::edit_cut, {'X', dde::key_mod::ctrl},
			[this]
			{
				const auto view = focused_text_view();
				return view && view->can_cut_text();
			},
			nullptr,
			[this]
			{
				const auto view = focused_text_view();
				if (view && view->cut_text_to_clipboard()) invalidate(invalid::doc);
			},
			{platform::keys::DEL, dde::key_mod::shift}
		},
		{
			"Copy selection or selected path to clipboard",
			"&Copy", command_id::edit_copy, {'C', dde::key_mod::ctrl},
			[this]
			{
				return can_copy_current_focus();
			},
			nullptr,
			[this] { (void)copy_current_focus_to_clipboard(); },
			{platform::keys::INSERT, dde::key_mod::ctrl}
		},
		{
			"Paste from clipboard",
			"&Paste", command_id::edit_paste, {'V', dde::key_mod::ctrl},
			[this]
			{
				const auto view = focused_text_view();
				return view && view->can_paste_text();
			},
			nullptr,
			[this]
			{
				const auto view = focused_text_view();
				if (view && view->paste_text_from_clipboard()) invalidate(invalid::doc);
			},
			{platform::keys::INSERT, dde::key_mod::shift}
		},
		{
			"Delete selection or selected file",
			"&Delete", command_id::edit_delete, {platform::keys::DEL, dde::key_mod::none},
			[this]
			{
				return can_delete_current_focus();
			},
			nullptr,
			[this]
			{
				if (delete_current_focus())
					invalidate(invalid::doc);
			}
		},
		{
			"Search in files",
			"Find &in Files", command_id::edit_search_files,
			{'F', dde::key_mod::ctrl | dde::key_mod::shift},
			nullptr, [this] { return is_search(get_mode()); },
			[this] { toggle_search_mode(); }
		},
		{
			"Find text in the document: each line it is on, in the address box",
			"&Find...", command_id::edit_find, {'F', dde::key_mod::ctrl},
			[this] { return can_find_in_document(); }, nullptr,
			[this] { open_find(); }
		},
		{
			"Select all text",
			"Select &All", command_id::edit_select_all, {'A', dde::key_mod::ctrl},
			nullptr, nullptr,
			[this]
			{
				if (const auto view = focused_text_view())
				{
					view->select_all_text();
					invalidate(invalid::doc);
				}
			}		},
		{
			"Reformat JSON document",
			"&Reformat JSON", command_id::edit_reformat, {'R', dde::key_mod::ctrl},
			[this] { return can_edit_document(); }, nullptr,
			[this] { on_edit_reformat(); }
		},
		{
			"Sort lines and remove duplicates",
			"Sort && Remove Duplicates", command_id::edit_sort_remove_duplicates, {},
			[this] { return can_edit_document(); }, nullptr,
			[this]
			{
				on_edit_remove_duplicates();
				set_message("Sorted and removed duplicates.");
			}
		},
		{
			"Calculate selected expression",
			"&Calculate Selection", command_id::edit_calc_selection,
			{'E', dde::key_mod::ctrl},
			[this]
			{
				return can_edit_document() && doc()->has_selection();
			},
			nullptr,
			[this] { calc_selection(); }
		},
		{
			"Toggle spell check",
			"&Spell Check", command_id::edit_spell_check,
			{platform::keys::F7, dde::key_mod::shift},
			[this] { return !inline_edit_has_focus() && is_edit_text(get_mode()); },
			[this] { return doc()->spell_check(); },
			[this]
			{
				doc()->toggle_spell_check();
				const auto on = doc()->spell_check();
				set_spell_check_mode(on ? spell_check_mode::enabled : spell_check_mode::disabled);
			}
		},

		// ── View ───────────────────────────────────────────────────────
		{
			"Toggle word wrap",
			"&Word Wrap", command_id::view_word_wrap, {'Z', dde::key_mod::alt},
			[this] { return is_edit_text(get_mode()); }, [this] { return word_wrap(); },
			[this] { toggle_word_wrap(); }
		},
		{
			"Toggle markdown preview",
			"&Markdown Preview", command_id::view_toggle_markdown, {'M', dde::key_mod::ctrl},
			nullptr, [this] { return is_markdown(get_mode()); },
			[this] { toggle_markdown_view(); }
		},
		{
			"Refresh the folder index or the current search",
			"&Refresh", command_id::view_refresh_folder, {platform::keys::F5, dde::key_mod::none},
			nullptr, nullptr,
			[this] { on_refresh_focused_panel(); }
		},
		{
			"Go to the next match: of the search in files while it shows, else of what Find looked for",
			"Find &Next", command_id::view_next_result, {platform::keys::F3, dde::key_mod::none},
			[this] { return is_search(get_mode()) || (!_find_text.empty() && can_find_in_document()); }, nullptr,
			[this]
			{
				if (is_search(get_mode())) on_navigate_next(true);
				else (void)find_next(true);
			}
		},
		{
			"Go to the previous match: of the search in files while it shows, else of what Find looked for",
			"Find Pre&vious", command_id::view_prev_result,
			{platform::keys::F3, dde::key_mod::shift},
			[this] { return is_search(get_mode()) || (!_find_text.empty() && can_find_in_document()); }, nullptr,
			[this]
			{
				if (is_search(get_mode())) on_navigate_next(false);
				else (void)find_next(false);
			}
		},
		{
			"Show or hide the dd Output pane",
			"&Output", command_id::view_toggle_output,
			{'U', dde::key_mod::ctrl | dde::key_mod::shift},
			nullptr, [this] { return _output_visible; },
			[this] { toggle_output_panel(); }
		},
		// The menu's zoom row: the editor's text, as Ctrl++ and Ctrl+- in the editor, which the views keep
		{
			"Make the editor's text smaller",
			"Zoom Out", command_id::view_zoom_out, {},
			[this] { return _styles.text_font_height > min_font_height; }, nullptr,
			[this] { on_zoom(-zoom_step, zoom_target::text); }
		},
		{
			"Make the editor's text larger",
			"Zoom In", command_id::view_zoom_in, {},
			[this] { return _styles.text_font_height < max_font_height; }, nullptr,
			[this] { on_zoom(zoom_step, zoom_target::text); }
		},
		{
			"Put the editor's text back to its usual size",
			"Reset Zoom", command_id::view_zoom_reset, {},
			nullptr, nullptr,
			[this] { on_zoom(ui::view_theme{}.text_font_height - _styles.text_font_height, zoom_target::text); }
		},
		{
			"Fill the screen with the window, or put it back",
			"Full Screen", command_id::view_full_screen, {platform::keys::F11, dde::key_mod::none},
			nullptr, [this] { return _full_screen; },
			[this] { set_full_screen(!_full_screen); }
		},

		// ── Help ───────────────────────────────────────────────────────
		{
			"Run all tests",
			"Run &Tests", command_id::help_run_tests, {},
			nullptr, nullptr,
			[this] { on_run_tests(); }
		},
		{
			"Show about / help",
			"&About dde", command_id::app_about, {platform::keys::F1, dde::key_mod::none},
			nullptr, nullptr,
			[this] { on_about(); }
		},

		// ── dd ─────────────────────────────────────────────────────────
		{
			"Build the chosen configuration with dd",
			"&Build", command_id::dd_build, {platform::keys::F7, dde::key_mod::none},
			[this] { return dd_available(); }, nullptr,
			[this] { run_dd({"build", _dd_config}); },
			{'B', dde::key_mod::ctrl | dde::key_mod::shift}
		},
		{
			"Build both configurations and run the tests, or only the chosen label's",
			"&Test", command_id::dd_test, {'T', dde::key_mod::ctrl | dde::key_mod::shift},
			[this] { return dd_available(); }, nullptr,
			[this]
			{
				if (_dd_label.empty())
					run_dd({"test"});
				else
					run_dd({"test", "--label", _dd_label});
			}
		},
		{
			"Build Release and run the default target until it exits",
			"&Run", command_id::dd_run, {platform::keys::F5, dde::key_mod::ctrl},
			[this] { return run_available(); }, nullptr,
			[this] { run_target(); }
		},
		{
			"Build and clean Debug",
			"&Debug", command_id::dd_config_debug, {},
			[this] { return dd_available(); }, [this] { return _dd_config == "debug"; },
			[this] { _dd_config = "debug"; }
		},
		{
			"Build and clean Release",
			"&Release", command_id::dd_config_release, {},
			[this] { return dd_available(); }, [this] { return _dd_config == "release"; },
			[this] { _dd_config = "release"; }
		},
		{
			"Build and clean Debug and Release",
			"&Both", command_id::dd_config_both, {},
			[this] { return dd_available(); }, [this] { return _dd_config == "both"; },
			[this] { _dd_config = "both"; }
		},
		{
			"Format the project's C and C++ sources",
			"&Format", command_id::dd_format, {},
			[this] { return dd_available(); }, nullptr,
			[this] { run_dd({"fmt"}); }
		},
		{
			"Delete the chosen configuration's build trees, after asking",
			"&Clean...", command_id::dd_clean, {},
			[this] { return dd_available(); }, nullptr,
			[this]
			{
				run_dd({"clean", _dd_config, "--yes"},
				       std::format("Delete the {} build trees dd made in this project?\n\ndd clean {} --yes",
				                   _dd_config == "both" ? "Debug and Release" : _dd_config == "release"
					                                                         ? "Release"
					                                                         : "Debug", _dd_config));
			}
		},
		{
			"Report what dd needs on this machine and how to fix it",
			"&Doctor", command_id::dd_doctor, {},
			[this] { return dd_available(); }, nullptr,
			[this] { run_dd({"doctor"}); }
		},
		{
			"List the project's targets",
			"T&argets", command_id::dd_targets, {},
			[this] { return dd_available(); }, nullptr,
			[this] { run_dd({"targets"}); }
		},
		{
			"List the project's dependencies",
			"Dependenc&ies", command_id::dd_dependencies, {},
			[this] { return dd_available(); }, nullptr,
			[this] { run_dd({"dep", "list"}); }
		},
		{
			"Go to the next error or warning, or the next search result while searching",
			"&Next Diagnostic", command_id::dd_next_diagnostic,
			{platform::keys::F8, dde::key_mod::none},
			[this] { return is_search(get_mode()) || !current_diagnostics().empty(); }, nullptr,
			[this] { on_next(true); }
		},
		{
			"Go to the previous error or warning, or the previous search result while searching",
			"Pre&vious Diagnostic", command_id::dd_prev_diagnostic,
			{platform::keys::F8, dde::key_mod::shift},
			[this] { return is_search(get_mode()) || !current_diagnostics().empty(); }, nullptr,
			[this] { on_next(false); }
		},
		{
			"Stop the running dd command and any waiting behind it",
			"&Stop", command_id::dd_stop, {platform::keys::F5, dde::key_mod::shift},
			[this] { return tools_busy(); }, nullptr,
			[this] { stop_dd(); }
		},
		{
			"Read dd.psd1 again",
			"Refres&h dd", command_id::dd_refresh, {},
			[this] { return !_dd_root.is_empty(); }, nullptr,
			[this] { discover_dd(true); }
		},

		// ── Navigate ───────────────────────────────────────────────────
		{
			"Go to where the name at the caret is declared",
			"Go to &Definition", command_id::nav_go_to_definition,
			{platform::keys::F12, dde::key_mod::none},
			[this] { return can_navigate_cpp(); }, nullptr,
			[this] { go_to_definition(); }
		},
		{
			"Switch between a header and its source file",
			"Switch &Header/Source", command_id::nav_switch_header_source,
			{platform::keys::F12, dde::key_mod::ctrl},
			[this] { return can_navigate_cpp(); }, nullptr,
			[this] { switch_header_source(); }
		},
		{
			"Go back to where you were",
			"&Back", command_id::nav_back,
			{platform::keys::LEFT, dde::key_mod::alt},
			[this] { return can_go_back(); }, nullptr,
			[this] { go_back(); }
		},
		{
			"Go forward again",
			"&Forward", command_id::nav_forward,
			{platform::keys::RIGHT, dde::key_mod::alt},
			[this] { return can_go_forward(); }, nullptr,
			[this] { go_forward(); }
		},

		// ── git, read alone ────────────────────────────────────────────
		{
			"Show the file's changes against HEAD side by side, or go back to the editor",
			"Show &Changes", command_id::git_show_changes, {'D', dde::key_mod::ctrl},
			[this] { return (_changes_shown && !_changes_against_disk) || can_show_changes(); },
			[this] { return _changes_shown && !_changes_against_disk; },
			[this] { toggle_changes(); },
			{}, {'K', dde::key_mod::ctrl}
		},
		{
			"Go to the next change in the file",
			"&Next Change", command_id::git_next_change, {platform::keys::F5, dde::key_mod::alt},
			[this] { return _changes_shown && _diff_view && _diff_view->model() &&
			                !_diff_view->model()->changes.empty(); }, nullptr,
			[this] { step_change(true); }
		},
		{
			"Go to the previous change in the file",
			"&Previous Change", command_id::git_previous_change,
			{platform::keys::F5, dde::key_mod::alt | dde::key_mod::shift},
			[this] { return _changes_shown && _diff_view && _diff_view->model() &&
			                !_diff_view->model()->changes.empty(); }, nullptr,
			[this] { step_change(false); }
		},
		{
			"Read git's status of every repository again",
			"Refresh &Git Status", command_id::git_refresh, {},
			[this] { return std::ranges::any_of(_repos, [](const repository& r) { return r.git; }); }, nullptr,
			[this] { refresh_git(); }
		},

		// ── A file, in the editor or the folder browser ───────────────
		{
			"Rename the file or folder, in place in the folder browser",
			"Re&name...", command_id::file_rename, {platform::keys::F2, dde::key_mod::none},
			[this] { return can_rename_target(); }, nullptr,
			[this] { rename_target(); }
		},
		{
			"Make a folder beside the file, or in the folder",
			"New F&older", command_id::file_new_folder, {},
			nullptr, nullptr,
			[this] { new_folder_here(); }
		},
		{
			"Show the file or folder in the system's file browser",
			std::string(reveal_menu_text), command_id::file_reveal, {'R', dde::key_mod::alt | dde::key_mod::shift},
			[this] { return target_item() != nullptr; }, nullptr,
			[this] { reveal_item(target_item()); }
		},
		{
			"Copy the file's full path",
			"Copy &Path", command_id::file_copy_path, {'C', dde::key_mod::alt | dde::key_mod::shift},
			[this] { return target_item() != nullptr; }, nullptr,
			[this] { copy_target_path(false); }
		},
		{
			"Copy the file's path from the folder open",
			"Copy Relati&ve Path", command_id::file_copy_relative_path,
			{'C', dde::key_mod::ctrl | dde::key_mod::alt | dde::key_mod::shift},
			[this] { return target_item() != nullptr; }, nullptr,
			[this] { copy_target_path(true); }
		},

		// ── The address box ────────────────────────────────────────────
		{
			"Find a file by name; with a prefix, a command, a line or a symbol",
			"Go to &File...", command_id::nav_quick_open, {'P', dde::key_mod::ctrl},
			nullptr, nullptr,
			[this] { open_address(nullptr, ""); }
		},
		{
			"Find a command and run it",
			"&Command Palette...", command_id::nav_command_palette,
			{'P', dde::key_mod::ctrl | dde::key_mod::shift},
			nullptr, nullptr,
			[this] { open_address(nullptr, ">"); }
		},
		{
			"Go to a line of the document",
			"Go to &Line...", command_id::nav_go_to_line, {'G', dde::key_mod::ctrl},
			nullptr, nullptr,
			[this] { open_address(nullptr, ":"); }
		},
		{
			"Go to a declaration in the document, or a heading in Markdown",
			"Go to &Symbol in File...", command_id::nav_go_to_symbol,
			{'O', dde::key_mod::ctrl | dde::key_mod::shift},
			nullptr, nullptr,
			[this] { open_address(nullptr, "@"); }
		},
		{
			"Go to a C or C++ declaration anywhere in the folder",
			"Go to Symbol in &Workspace...", command_id::nav_go_to_workspace_symbol,
			{'T', dde::key_mod::ctrl},
			nullptr, nullptr,
			[this] { open_address(nullptr, "#"); }
		},
		{
			"Open a folder opened before",
			"Open &Recent...", command_id::file_open_recent, {},
			nullptr, nullptr,
			[this] { open_address(quick_open::recent_folders(*this), ""); }
		},
		{
			"Choose the repository dd commands run in",
			"Choose &Repository...", command_id::dd_choose_repository, {},
			[this] { return !_repos.empty(); }, nullptr,
			[this] { open_address(quick_open::repository_pick(*this), ""); }
		},
	};
	// clang-format on

	// Each command's symbol, and its state - and why it is dimmed - brought up to date wherever it shows or runs
	for (auto& def : defs)
	{
		def.command->icon = command_icon(def.id);
		def.command->update = [this, id = def.id, enabled = def.is_enabled, checked = def.is_checked](ui::command& c)
		{
			c.enable = !enabled || enabled();
			c.checked = checked && checked();
			if (c.enable) c.disabled_reason.clear();
			else c.disabled_reason = disabled_reason(id);
		};
	}
	return defs;
}

void app_state::calc_selection()
{
	if (!doc()->has_selection())
	{
		set_message("No selection.");
		return;
	}

	const auto text = doc()->copy();
	if (text.empty())
	{
		set_message("No selection.");
		return;
	}

	calc_parser parser(text);
	const auto result = parser.parse();
	if (!result.has_value())
	{
		set_message("Invalid expression: " + parser.error());
		return;
	}

	const auto value = result.value();
	std::string result_text;
	if (std::isfinite(value) && value >= static_cast<double>(std::numeric_limits<int64_t>::min()) &&
	    value <= static_cast<double>(std::numeric_limits<int64_t>::max()) && value == static_cast<int64_t>(value))
		result_text = std::to_string(static_cast<int64_t>(value));
	else result_text = std::to_string(value);

	const auto sel = doc()->selection();
	undo_group ug(doc());
	doc()->replace_text(ug, sel, result_text);
	invalidate(invalid::doc);
	set_message("= " + result_text);
}

namespace
{
	// Its items are made as it opens, so what they say is what holds then
	ui::command_ptr submenu(const std::string_view text, const icon_index icon,
	                        std::function<std::vector<ui::command_ptr>()> make)
	{
		auto result = make_ui_command(text);
		result->icon = icon;
		result->menu = std::move(make);
		return result;
	}

	// Buttons side by side in one row, as Chrome's Edit and Zoom rows
	ui::command_ptr button_row(std::vector<ui::command_ptr> cells)
	{
		auto result = make_ui_command({});
		result->buttons = std::move(cells);
		return result;
	}
}

int app_state::zoom_percent() const
{
	const auto usual = ui::view_theme{}.text_font_height;
	return (_styles.text_font_height * 100 + usual / 2) / usual;
}

std::vector<ui::command_ptr> app_state::build_menu()
{
	using cid = command_id;
	const auto item = [this](const cid id)
	{
		return command_menu_item(id);
	};
	const ui::command_ptr sep;

	auto full_screen = item(cid::view_full_screen);
	if (_full_screen)
	{
		full_screen->icon = icon_index::full_screen_exit;
		full_screen->text = "Exit Full Screen";
	}
	auto zoom_level = command_menu_item(cid::view_zoom_reset, nullptr, nullptr, nullptr,
	                                    std::format("{}%", zoom_percent()));

	// The menu as it shows, in Chrome's order - opening, saving, the Edit and Zoom rows, the application's own, Help and
	// Exit - short enough to fit a small screen, each command in one place; what the editor, the browser, git and dd do
	// in submenus named as an IDE's menus are, and the title bar's buttons in dd's
	// clang-format off
	std::vector<ui::command_ptr> items{
		item(cid::file_new), item(cid::file_open), item(cid::file_open_folder),
		submenu("Open &Recent", icon_index::history, [this] { return build_recent_menu(); }), sep,
		item(cid::file_save), item(cid::file_save_as), item(cid::file_save_all), sep,
		button_row({item(cid::edit_cut), item(cid::edit_copy), item(cid::edit_paste)}), sep,
		button_row({item(cid::view_zoom_out), std::move(zoom_level), item(cid::view_zoom_in), std::move(full_screen)}),
		sep,
		item(cid::edit_search_files), item(cid::nav_command_palette),
		submenu("Fi&le", icon_index::document, [item, sep]
		{
			return std::vector<ui::command_ptr>{
				item(cid::file_rename), item(cid::file_new_folder), sep,
				item(cid::file_reveal), item(cid::file_copy_path), item(cid::file_copy_relative_path), sep,
				item(cid::file_compare_disk), item(cid::file_reload), sep,
				item(cid::view_refresh_folder)};
		}),
		submenu("&Edit", icon_index::text, [item, sep]
		{
			return std::vector<ui::command_ptr>{
				item(cid::edit_undo), item(cid::edit_redo), sep,
				item(cid::edit_find), item(cid::view_next_result), item(cid::view_prev_result), sep,
				item(cid::edit_delete), item(cid::edit_select_all), sep,
				item(cid::edit_reformat), item(cid::edit_sort_remove_duplicates), item(cid::edit_calc_selection),
				item(cid::edit_spell_check)};
		}),
		submenu("&View", icon_index::output, [item]
		{
			return std::vector<ui::command_ptr>{
				item(cid::view_toggle_output), item(cid::view_word_wrap), item(cid::view_toggle_markdown)};
		}),
		submenu("&Go", icon_index::forward, [item, sep]
		{
			return std::vector<ui::command_ptr>{
				item(cid::nav_back), item(cid::nav_forward), sep,
				item(cid::nav_quick_open), item(cid::nav_go_to_symbol), item(cid::nav_go_to_workspace_symbol),
				item(cid::nav_go_to_line), sep,
				item(cid::nav_go_to_definition), item(cid::nav_switch_header_source), sep,
				item(cid::dd_next_diagnostic), item(cid::dd_prev_diagnostic)};
		}),
		submenu("Gi&t", icon_index::branch, [item, sep]
		{
			return std::vector<ui::command_ptr>{
				item(cid::git_show_changes), item(cid::git_next_change), item(cid::git_previous_change), sep,
				item(cid::git_refresh)};
		}),
		// dd's own menu says on its first line why nothing in it runs
		submenu("&dd", icon_index::tools, [this] { return build_dd_menu(); }), sep,
		submenu("&Help", icon_index::help, [item]
		{
			return std::vector<ui::command_ptr>{item(cid::app_about), item(cid::help_run_tests)};
		}),
		item(cid::app_exit),
	};
	// clang-format on
	return items;
}

std::vector<ui::command_ptr> app_state::recent_folder_items(const size_t limit)
{
	std::vector<ui::command_ptr> items;
	const auto root = root_item() ? root_item()->path : core::file_path{};
	for (const auto& folder : _recent_root_folders)
	{
		if (items.size() >= limit) break;
		if (folder.is_empty() || folder == root) continue;
		auto command = make_ui_command(std::format("&{} {}", items.size() + 1, ui::escape_mnemonic(folder.str())),
		                               [this, folder] { open_root_folder(folder); });
		command->icon = icon_index::folder;
		items.push_back(std::move(command));
	}
	return items;
}

std::vector<ui::command_ptr> app_state::build_recent_menu()
{
	const auto root = root_item() ? root_item()->path : core::file_path{};

	// The folders opened before, the one open now left out, and then the files, as VS Code's Open Recent lists them
	auto items = recent_folder_items(max_recent_root_folders);

	const auto active = active_item() ? active_item()->path : core::file_path{};
	std::vector<ui::command_ptr> files;
	for (const auto& path : _recent_files)
	{
		if (files.size() >= max_recent_files_shown) break;
		if (path == active) continue;
		auto text = path.str();
		if (!root.is_empty() && workspace::contains(root, path) && text.size() > root.str().size())
			text = text.substr(root.str().size() + (core::is_path_sep(root.str().back()) ? 0 : 1));
		auto command = make_ui_command(ui::escape_mnemonic(text), [this, path] { open_location(path); });
		command->icon = icon_index::document;
		files.push_back(std::move(command));
	}

	if (!items.empty() && !files.empty()) items.push_back(make_ui_separator());
	items.insert(items.end(), files.begin(), files.end());
	if (items.empty()) items.push_back(make_ui_command("(Nothing opened before)", {}, false));
	items.push_back(make_ui_separator());
	items.push_back(command_menu_item(command_id::file_open_recent, nullptr, nullptr, nullptr, "&More..."));
	return items;
}

std::vector<ui::agent_command> app_state::agent_commands()
{
	using cid = command_id;
	std::vector<ui::agent_command> result;
	for (const auto& def : get_commands().defs())
	{
		// The table's own command, which its keys run too, named by its id
		ui::agent_command c{.name = def.command->id, .command = def.command};

		// What reaches beyond the window needs the session's leave: files written, the clipboard, a program started
		switch (def.id)
		{
		case cid::file_save:
		case cid::file_save_as:
		case cid::file_save_all:
		case cid::dd_format:
		case cid::dd_clean:
			c.need = ui::agent_tier::write;
			c.why = "changes files";
			break;
		case cid::dd_build:
		case cid::dd_test:
			c.need = ui::agent_tier::write;
			c.why = "builds, writing the build's files";
			break;
		case cid::help_run_tests:
			c.need = ui::agent_tier::write;
			c.why = "writes its tests' files to a temporary folder";
			break;
		case cid::edit_cut:
		case cid::edit_copy:
		case cid::edit_paste:
		case cid::file_copy_path:
		case cid::file_copy_relative_path:
			c.need = ui::agent_tier::write;
			c.why = "uses the clipboard";
			break;
		case cid::file_rename:
		case cid::file_new_folder:
			c.need = ui::agent_tier::write;
			c.why = "changes files";
			break;
		case cid::file_reveal:
			c.need = ui::agent_tier::launch;
			c.why = "opens the system's file browser";
			break;
		case cid::dd_run:
			c.need = ui::agent_tier::launch;
			c.why = "starts the program dd built";
			break;
		case cid::app_exit:
			c.need = ui::agent_tier::refused;
			c.why = "ends the session";
			c.user_may_run = true;
			break;
		default: break;
		}
		result.push_back(std::move(c));
	}
	return result;
}

std::vector<std::string> app_state::agent_busy()
{
	std::vector<std::string> result;
	if (_indexing > 0) result.emplace_back("indexing the folder");
	if (_git && _git->busy()) result.emplace_back("reading git's status");
	if (_dd_reading) result.emplace_back("reading dd.psd1");
	if (_changes_pending)
		result.emplace_back(_changes_against_disk ? "reading the file on disk to compare"
		                                          : "reading the file's changes against HEAD");
	if (_disk_listing || disk_changes_pending()) result.emplace_back("following changes on disk");
	if (tools_busy()) result.emplace_back("running dd");
	if (_search_due_ms != 0 || _search_shown != _search_generation.load()) result.emplace_back("searching the files");
	return result;
}

// What the window shows, for ui_state and the tools that act: the folder, the document and how it shows, the panel
// beside it, the Output pane and where the keyboard is; the message bar in the text alone, as it changes with every
// command
std::string app_state::agent_view(core::json::writer& json, size_t /*listed*/)
{
	const auto item = active_item();
	const auto document = item && !item->path.is_empty() ? item->path.str() : std::string{};
	const auto modified = doc() && doc()->is_modified();
	const auto mode = get_mode();
	const std::string_view view = _changes_shown ? (_changes_against_disk ? "compare with disk" : "changes")
	                              : is_markdown(mode)                  ? "markdown"
	                              : is_csv(mode)                       ? "csv"
	                              : is_hex(mode)                       ? "hex"
	                                                                   : "text";
	std::string_view keyboard = "editor";
	switch (_focus)
	{
	case view_focus::text: break;
	case view_focus::list: keyboard = is_search(mode) ? "search panel" : "folder browser"; break;
	case view_focus::output: keyboard = "output"; break;
	case view_focus::address: keyboard = "address box"; break;
	case view_focus::diff: keyboard = "changes"; break;
	}
	const auto* repo = target_repository();

	json.text("folder", root_item() ? root_item()->path.str() : std::string{});
	if (document.empty()) json.key("document").null();
	else json.text("document", document);
	json.boolean("modified", modified);
	json.text("view", view);
	json.text("panel", is_search(mode) ? "search" : "files");
	if (is_search(mode)) json.text("search", _pending_search_text);
	json.boolean("output", _output_visible);
	json.text("keyboard", keyboard);
	if (repo) json.text("repository", repo->name);
	json.integer("zoom", zoom_percent());
	json.boolean("full_screen", _full_screen);

	auto text = document.empty() ? std::string("No document from a file") : std::format("{} as {}", document, view);
	if (modified) text += ", with unsaved edits";
	text += std::format("; the {}{}; the keyboard in the {}", is_search(mode) ? "search panel" : "folder browser",
	                    _output_visible ? " and the Output pane" : "", keyboard);
	if (!_message_bar_text.empty()) text += std::format("\nMessage: {}", _message_bar_text);
	return text;
}
