// app_commands.cpp — Command definitions and menu construction

#include "pch.h"

#include "app.h"
#include "calc.h"
#include "document.h"
#include "commands.h"
#include "view_doc.h"
#include "view_doc_edit.h"
#include "view_list.h"
#include "view_list_files.h"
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
		case cid::edit_format_document: return icon_index::format_code;
		case cid::edit_reformat: return icon_index::reformat;
		case cid::edit_sort_remove_duplicates: return icon_index::sort;
		case cid::edit_calc_selection: return icon_index::calculate;
		case cid::edit_spell_check: return icon_index::spelling;
		case cid::edit_search_files: return icon_index::search;
		case cid::app_about: return icon_index::about;
		case cid::help_run_tests: return icon_index::test;
		case cid::help_check_updates:
		case cid::help_new_version: return icon_index::lightbulb;
		case cid::help_send_crash_reports: return icon_index::debug;
		case cid::view_word_wrap: return icon_index::word_wrap;
		case cid::view_navigate_mode: return icon_index::navigate;
		case cid::view_refresh_folder: return icon_index::refresh;
		case cid::view_next_result: return icon_index::next;
		case cid::view_prev_result: return icon_index::previous;
		case cid::view_toggle_changes: return icon_index::flag;
		case cid::view_explore: return icon_index::history;
		case cid::view_sidebar_overview: return icon_index::reformat;
		case cid::review_checkpoint: return icon_index::checkpoint;
		case cid::review_clear_checkpoint: return icon_index::erase;
		case cid::review_next_finding: return icon_index::next;
		case cid::review_previous_finding: return icon_index::previous;
		case cid::review_mark_reviewed: return icon_index::reviewed;
		case cid::review_add_note: return icon_index::note;
		case cid::review_copy_prompt: return icon_index::prompt;
		case cid::review_check_dependencies_online: return icon_index::dependency;
		case cid::project_run: return icon_index::run;
		case cid::project_build: return icon_index::build;
		case cid::project_test: return icon_index::test;
		case cid::project_console: return icon_index::console;
		case cid::view_zoom_in: return icon_index::zoom_in;
		case cid::view_zoom_out: return icon_index::zoom_out;
		case cid::view_full_screen: return icon_index::full_screen;
		case cid::nav_go_to_definition: return icon_index::code;
		case cid::nav_find_references: return icon_index::text_search;
		case cid::nav_switch_header_source: return icon_index::switch_file;
		case cid::nav_go_to_test: return icon_index::test;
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
		case cid::git_next_changed_file: return icon_index::next;
		case cid::git_previous_changed_file: return icon_index::previous;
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
	// The text is navigated, not changed, until Edit is chosen
	if (_navigating && !not_editing && !read_only) switch (id)
		{
		case cid::edit_undo:
		case cid::edit_redo:
		case cid::edit_cut:
		case cid::edit_paste:
		case cid::edit_format_document:
		case cid::edit_reformat:
		case cid::edit_sort_remove_duplicates:
		case cid::edit_calc_selection: return "Navigating: choose Edit in the status bar to change the text";
		default: break;
		}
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
	case cid::edit_format_document:
		return not_editing || read_only ? "Only in the text editor" : "Only in a C or C++ source";
	case cid::edit_reformat:
	case cid::edit_sort_remove_duplicates:
	case cid::edit_spell_check:
	case cid::view_word_wrap: return read_only ? "The document is read-only" : "Only in the text editor";
	case cid::view_navigate_mode: return "Not while Explore shows";
	case cid::view_next_result:
	case cid::view_prev_result: return "Find something first, or search in files";
	case cid::edit_find: return "Only in the text editor";
	case cid::git_show_changes: return "Only a saved file in a git repository";
	case cid::git_next_change:
	case cid::git_previous_change:
		return _changes_shown ? "No changes against the baseline" : "Only while changes show";
	case cid::git_next_changed_file:
	case cid::git_previous_changed_file: return "Nothing changed since the checkpoint";
	case cid::git_refresh: return "This folder holds no git repository";
	case cid::file_rename: return "Only a saved file or a folder";
	case cid::file_compare_disk: return "Only a text document read from a file";
	case cid::file_reload: return "Only a document read from a file still on disk";
	case cid::file_reveal:
	case cid::file_copy_path:
	case cid::file_copy_relative_path: return "Only a saved file or a folder";
	case cid::review_checkpoint: return "This folder holds no git repository";
	case cid::review_clear_checkpoint: return "No checkpoint is set";
	case cid::review_next_finding:
	case cid::review_previous_finding: return "The review found nothing to look at";
	case cid::review_mark_reviewed: return "Only for a changed file";
	case cid::review_add_note: return "Only in a saved file";
	case cid::review_copy_prompt: return "No notes or findings to copy";
	case cid::review_check_dependencies_online: return "Not available now";
	case cid::project_run:
	case cid::project_build:
	case cid::project_test:
		return document_project() < 0 ? "The document is in no project the folder holds"
		                              : "The project has no such command";
	case cid::project_console: return "The document is in no project the folder holds";
	case cid::nav_go_to_definition:
	case cid::nav_find_references:
	case cid::nav_switch_header_source:
		// With a C or C++ source on screen, what is missing is the keyboard in the editor
		return _focus != view_focus::text && _active_item && !_active_item->is_folder &&
		               is_indexable_source(_active_item->path.str())
		           ? "Only in the text editor"
		           : "Only in a C or C++ source";
	case cid::nav_go_to_test: return "Only for a saved file in a workspace";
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
	auto command = std::make_shared<ui::command>();
	const auto& src = *def->command;
	command->id = src.id;
	command->text = src.text;
	command->toolbar_text = src.toolbar_text;
	command->tooltip_text = src.tooltip_text;
	command->accelerator_text = src.accelerator_text;
	command->disabled_reason = src.disabled_reason;
	command->chord = src.chord;
	command->accelerators = src.accelerators;
	command->visible = src.visible;
	command->enable = src.enable;
	command->checkable = src.checkable;
	command->checked = src.checked;
	command->caption = src.caption;
	command->icon = src.icon;
	command->color = src.color;
	command->update = src.update;
	command->menu = src.menu;
	command->buttons = src.buttons;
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
			"&New File", command_id::file_new, {platform::key::n, rethinkify::key_mod::ctrl},
			nullptr, nullptr,
			[this] { on_new(); }
		},
		{
			"Open a file",
			"&Open File...", command_id::file_open, {platform::key::o, rethinkify::key_mod::ctrl},
			nullptr, nullptr,
			[this] { on_open(); }
		},
		{
			"Open a folder as the workspace",
			"Open &Folder...", command_id::file_open_folder, {platform::key::o, rethinkify::key_mod::ctrl},
			nullptr, nullptr,
			[this] { on_open_folder(); },
			{}, {platform::key::k, rethinkify::key_mod::ctrl}
		},
		{
			"Save the current file",
			"&Save", command_id::file_save, {platform::key::s, rethinkify::key_mod::ctrl},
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
			{platform::key::s, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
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
			"Settings and More", command_id::app_menu,
			platform::alt_activates_menu_bar
				? platform::keyboard_accelerator_t{platform::key::f, rethinkify::key_mod::alt}
				: platform::keyboard_accelerator_t{},
			nullptr, nullptr,
			[this] { open_main_menu(); }
		},

		// ── Edit ───────────────────────────────────────────────────────
		{
			"Undo the last edit",
			"&Undo", command_id::edit_undo, {platform::key::z, rethinkify::key_mod::ctrl},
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
			{platform::key::backspace, rethinkify::key_mod::alt}
		},
		{
			"Redo the last undone edit",
			"&Redo", command_id::edit_redo, {platform::key::y, rethinkify::key_mod::ctrl},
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
			"Cu&t", command_id::edit_cut, {platform::key::x, rethinkify::key_mod::ctrl},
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
			{platform::key::del, rethinkify::key_mod::shift}
		},
		{
			"Copy selection or selected path to clipboard",
			"&Copy", command_id::edit_copy, {platform::key::c, rethinkify::key_mod::ctrl},
			[this]
			{
				return can_copy_current_focus();
			},
			nullptr,
			[this] { (void)copy_current_focus_to_clipboard(); },
			{platform::key::insert, rethinkify::key_mod::ctrl}
		},
		{
			"Paste from clipboard",
			"&Paste", command_id::edit_paste, {platform::key::v, rethinkify::key_mod::ctrl},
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
			{platform::key::insert, rethinkify::key_mod::shift}
		},
		{
			"Delete selection or selected file",
			"&Delete", command_id::edit_delete, {platform::key::del, rethinkify::key_mod::none},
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
			{platform::key::f, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			nullptr, [this] { return is_search(get_mode()); },
			[this] { toggle_search_mode(); }
		},
		{
			"Find text in the document: each line it is on, in the address box",
			"&Find...", command_id::edit_find, {platform::key::f, rethinkify::key_mod::ctrl},
			[this] { return can_find_in_document(); }, nullptr,
			[this] { open_find(); }
		},
		{
			"Select all text",
			"Select &All", command_id::edit_select_all, {platform::key::a, rethinkify::key_mod::ctrl},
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
			"Format the active C or C++ file with clang-format",
			"For&mat Document", command_id::edit_format_document,
			{platform::key::f, rethinkify::key_mod::alt | rethinkify::key_mod::shift},
			[this]
			{
				return can_edit_document() && _active_item && !_active_item->is_folder &&
				       code::language_of(_active_item->path.str()) == code::source_lang::cpp;
			},
			nullptr,
			[this] { format_active_document(); }
		},
		{
			"Reformat JSON document",
			"&Reformat JSON", command_id::edit_reformat, {platform::key::r, rethinkify::key_mod::ctrl},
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
			{platform::key::e, rethinkify::key_mod::ctrl},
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
			{platform::key::f7, rethinkify::key_mod::shift},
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
			"&Word Wrap", command_id::view_word_wrap, {platform::key::z, rethinkify::key_mod::alt},
			[this] { return is_edit_text(get_mode()); }, [this] { return word_wrap(); },
			[this] { toggle_word_wrap(); }
		},
		{
			"Navigate - the code's names are links, Markdown and CSV read as they render - or edit the text",
			"&Navigate Mode", command_id::view_navigate_mode,
			{platform::key::e, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			[this] { return !_explore_shown; }, [this] { return navigating(); },
			[this] { set_navigating(!navigating()); }
		},
		{
			"Refresh the folder index or the current search",
			"&Refresh", command_id::view_refresh_folder,
			{platform::key::r, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			nullptr, nullptr,
			[this] { on_refresh_focused_panel(); }
		},
		{
			"Go to the next match: of the search in files while it shows, else of what Find looked for",
			"Find &Next", command_id::view_next_result, {platform::key::f3, rethinkify::key_mod::none},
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
			{platform::key::f3, rethinkify::key_mod::shift},
			[this] { return is_search(get_mode()) || (!_find_text.empty() && can_find_in_document()); }, nullptr,
			[this]
			{
				if (is_search(get_mode())) on_navigate_next(false);
				else (void)find_next(false);
			}
		},
		{
			"Show or hide the Review queue: everything changed since the checkpoint, what needs eyes first",
			"&Review", command_id::view_toggle_changes,
			{platform::key::g, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			nullptr, [this] { return _changes_panel && !is_search(get_mode()); },
			[this] { toggle_changes_panel(); }
		},
		{
			"Explore the codebase map, the changes, dependencies, hotspots and trends",
			"&Explore", command_id::view_explore,
			{platform::key::f4, rethinkify::key_mod::none},
			nullptr, [this] { return _explore_shown; },
			[this] { toggle_explore(); }
		},
		{
			"Show or hide the health map and recent activity above the file list",
			"Sidebar &Overview", command_id::view_sidebar_overview, {},
			nullptr, [this] { return _sidebar_overview_visible; },
			[this] { set_sidebar_overview_visible(!_sidebar_overview_visible); }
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
			"Full Screen", command_id::view_full_screen, {platform::key::f11, rethinkify::key_mod::none},
			nullptr, [this] { return _full_screen; },
			[this] { set_full_screen(!_full_screen); }
		},

		// ── Help ───────────────────────────────────────────────────────
		{
			"Ask GitHub whether a newer stable release is available",
			"Check for &Updates", command_id::help_check_updates, {},
			[this] { return !_checking_updates; }, nullptr,
			[this] { check_updates(true); }
		},
		{
			"Open the latest Rethinkify release downloads",
			"Open Update Downloads", command_id::help_new_version, {},
			[this] { return !_available_version.empty(); }, nullptr,
			[this] { open_update_downloads(); }
		},
		{
			"Send a report of a crash, from the start after it, so it can be fixed",
			"Send &Crash Reports", command_id::help_send_crash_reports, {},
			nullptr, [this] { return _send_crash_reports; },
			[this] { set_send_crash_reports(!_send_crash_reports); }
		},
		{
			"Run all tests",
			"Run &Tests", command_id::help_run_tests, {},
			nullptr, nullptr,
			[this] { on_run_tests(); }
		},
		{
			"Show about / help",
			"&About Rethinkify", command_id::app_about, {platform::key::f1, rethinkify::key_mod::none},
			nullptr, nullptr,
			[this] { on_about(); }
		},

		// ── Review ─────────────────────────────────────────────────────
		{
			"Mark everything reviewed and read what changes next against what is on disk now",
			"Set &Checkpoint", command_id::review_checkpoint, {},
			[this] { return std::ranges::any_of(_repos, [](const repository& r) { return r.git; }); }, nullptr,
			[this] { set_checkpoint(); }
		},
		{
			"Read the changes against HEAD again rather than the checkpoint",
			"C&lear Checkpoint", command_id::review_clear_checkpoint, {},
			[this] { return _checkpoint.has_value(); }, nullptr,
			[this] { clear_checkpoint(); }
		},
		{
			"Go to the next thing the review found, opening its file's changes",
			"Next &Finding", command_id::review_next_finding, {platform::key::f8, rethinkify::key_mod::none},
			[this] { return is_search(get_mode()) || has_findings(); }, nullptr,
			[this]
			{
				if (is_search(get_mode())) on_navigate_next(true);
				else step_finding(true);
			}
		},
		{
			"Go to the previous thing the review found, opening its file's changes",
			"Previous F&inding", command_id::review_previous_finding, {platform::key::f8, rethinkify::key_mod::shift},
			[this] { return is_search(get_mode()) || has_findings(); }, nullptr,
			[this]
			{
				if (is_search(get_mode())) on_navigate_next(false);
				else step_finding(false);
			}
		},
		{
			"Mark the file whose changes show reviewed, and go to the next one to review",
			"&Mark Reviewed and Next", command_id::review_mark_reviewed, {},
			[this] { return review_target() != nullptr; }, nullptr,
			[this] { mark_reviewed_and_next(); }
		},
		{
			"Write a note on the line for the agent, which Copy as Prompt gathers",
			"Add &Note...", command_id::review_add_note, {platform::key::n, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			[this] { return (_changes_shown && _changes_item) || (_active_item && !_active_item->is_folder && _active_item->path.is_save_valid()); },
			nullptr,
			[this] { add_note(); }
		},
		{
			"Copy the notes and the findings not yet reviewed, as a prompt for the agent that made the changes",
			"Copy as &Prompt", command_id::review_copy_prompt, {},
			[this] { return !_notes.empty() || has_findings(); }, nullptr,
			[this] { copy_prompt(); }
		},
		{
			"Ask each new dependency's registry whether the package exists and how new it is",
			"Check New Dependencies &Online", command_id::review_check_dependencies_online, {},
			nullptr, [this] { return _check_dependencies_online; },
			[this] { set_check_dependencies_online(!_check_dependencies_online); }
		},

		// ── Projects ───────────────────────────────────────────────────
		{
			"Run the document's project in a console window",
			"&Run Project", command_id::project_run, {},
			[this] { return can_run_project(project_action::run); }, nullptr,
			[this] { run_project(static_cast<size_t>(document_project()), project_action::run); }
		},
		{
			"Build the document's project in a console window",
			"&Build Project", command_id::project_build, {},
			[this] { return can_run_project(project_action::build); }, nullptr,
			[this] { run_project(static_cast<size_t>(document_project()), project_action::build); }
		},
		{
			"Test the document's project in a console window",
			"&Test Project", command_id::project_test, {},
			[this] { return can_run_project(project_action::test); }, nullptr,
			[this] { run_project(static_cast<size_t>(document_project()), project_action::test); }
		},
		{
			"Open a console window in the document's project folder",
			"Open &Console", command_id::project_console, {},
			[this] { return document_project() >= 0; }, nullptr,
			[this] { run_project(static_cast<size_t>(document_project()), project_action::console); }
		},

		// ── Navigate ───────────────────────────────────────────────────
		{
			"Go to where the name at the caret is declared",
			"Go to &Definition", command_id::nav_go_to_definition,
			{platform::key::f12, rethinkify::key_mod::none},
			[this] { return can_navigate_cpp(); }, nullptr,
			[this] { go_to_definition(); }
		},
		{
			"Find lexical references to the C/C++ symbol at the caret across the workspace",
			"Find &References", command_id::nav_find_references,
			{platform::key::f12, rethinkify::key_mod::shift},
			[this] { return can_navigate_cpp(); }, nullptr,
			[this] { find_references_at_caret(); }
		},
		{
			"Switch between a header and its source file",
			"Switch &Header/Source", command_id::nav_switch_header_source,
			{platform::key::f12, rethinkify::key_mod::ctrl},
			[this] { return can_navigate_cpp(); }, nullptr,
			[this] { switch_header_source(); }
		},
		{
			"Switch between an implementation file and its test file",
			"Go to &Test", command_id::nav_go_to_test,
			{platform::key::f12, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			[this] { return _active_item && !_active_item->is_folder && !_active_item->path.is_empty(); }, nullptr,
			[this] { go_to_test(); }
		},
		{
			"Go back to where you were: a place in a document, its changes, or Explore as you left it",
			"&Back", command_id::nav_back,
			{platform::key::left, rethinkify::key_mod::alt},
			[this] { return can_go_back(); }, nullptr,
			[this] { go_back(); },
			{platform::key::browser_back, rethinkify::key_mod::none}
		},
		{
			"Go forward again",
			"&Forward", command_id::nav_forward,
			{platform::key::right, rethinkify::key_mod::alt},
			[this] { return can_go_forward(); }, nullptr,
			[this] { go_forward(); },
			{platform::key::browser_forward, rethinkify::key_mod::none}
		},

		// ── git, read alone ────────────────────────────────────────────
		{
			"Show the file's changes since the checkpoint side by side, or go back to the editor",
			"Show &Changes", command_id::git_show_changes, {platform::key::d, rethinkify::key_mod::ctrl},
			[this] { return (_changes_shown && !_changes_against_disk) || can_show_changes(); },
			[this] { return _changes_shown && !_changes_against_disk; },
			[this] { toggle_changes(); },
			{}, {platform::key::k, rethinkify::key_mod::ctrl}
		},
		{
			"Go to the next change in the file",
			"&Next Change", command_id::git_next_change, {platform::key::f5, rethinkify::key_mod::alt},
			[this] { return _changes_shown && _diff_view && _diff_view->model() &&
			                !_diff_view->model()->changes.empty(); }, nullptr,
			[this] { step_change(true); }
		},
		{
			"Go to the previous change in the file",
			"&Previous Change", command_id::git_previous_change,
			{platform::key::f5, rethinkify::key_mod::alt | rethinkify::key_mod::shift},
			[this] { return _changes_shown && _diff_view && _diff_view->model() &&
			                !_diff_view->model()->changes.empty(); }, nullptr,
			[this] { step_change(false); }
		},
		{
			"Go to the next file in the Review queue and open its changes",
			"Next Changed &File", command_id::git_next_changed_file, {platform::key::f6, rethinkify::key_mod::alt},
			[this] { return !all_changed_files().empty(); }, nullptr,
			[this] { step_changed_file(true); }
		},
		{
			"Go to the previous file in the Review queue and open its changes",
			"Previous Chan&ged File", command_id::git_previous_changed_file,
			{platform::key::f6, rethinkify::key_mod::alt | rethinkify::key_mod::shift},
			[this] { return !all_changed_files().empty(); }, nullptr,
			[this] { step_changed_file(false); }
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
			"Re&name...", command_id::file_rename, {platform::key::f2, rethinkify::key_mod::none},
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
			std::string(reveal_menu_text()), command_id::file_reveal, {platform::key::r, rethinkify::key_mod::alt | rethinkify::key_mod::shift},
			[this] { return target_item() != nullptr; }, nullptr,
			[this] { reveal_item(target_item()); }
		},
		{
			"Copy the file's full path",
			"Copy &Path", command_id::file_copy_path, {platform::key::c, rethinkify::key_mod::alt | rethinkify::key_mod::shift},
			[this] { return target_item() != nullptr; }, nullptr,
			[this] { copy_target_path(false); }
		},
		{
			"Copy the file's path from the folder open",
			"Copy Relati&ve Path", command_id::file_copy_relative_path,
			{platform::key::c, rethinkify::key_mod::ctrl | rethinkify::key_mod::alt | rethinkify::key_mod::shift},
			[this] { return target_item() != nullptr; }, nullptr,
			[this] { copy_target_path(true); }
		},

		// ── The address box ────────────────────────────────────────────
		{
			"Find a file by name; with a prefix, a command, a line or a symbol",
			"Go to &File...", command_id::nav_quick_open, {platform::key::p, rethinkify::key_mod::ctrl},
			nullptr, nullptr,
			[this] { open_address(nullptr, ""); }
		},
		{
			"Find a command and run it",
			"&Command Palette...", command_id::nav_command_palette,
			{platform::key::p, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			nullptr, nullptr,
			[this] { open_address(nullptr, ">"); }
		},
		{
			"Go to a line of the document",
			"Go to &Line...", command_id::nav_go_to_line, {platform::key::g, rethinkify::key_mod::ctrl},
			nullptr, nullptr,
			[this] { open_address(nullptr, ":"); }
		},
		{
			"Go to a declaration in the document, or a heading in Markdown",
			"Go to &Symbol in File...", command_id::nav_go_to_symbol,
			{platform::key::o, rethinkify::key_mod::ctrl | rethinkify::key_mod::shift},
			nullptr, nullptr,
			[this] { open_address(nullptr, "@"); }
		},
		{
			"Go to a C or C++ declaration anywhere in the folder",
			"Go to Symbol in &Workspace...", command_id::nav_go_to_workspace_symbol,
			{platform::key::t, rethinkify::key_mod::ctrl},
			nullptr, nullptr,
			[this] { open_address(nullptr, "#"); }
		},
		{
			"Open a folder opened before",
			"Open &Recent...", command_id::file_open_recent, {},
			nullptr, nullptr,
			[this] { open_address(quick_open::recent_folders(*this), ""); }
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
				item(cid::edit_format_document), item(cid::edit_reformat), item(cid::edit_sort_remove_duplicates),
				item(cid::edit_calc_selection), item(cid::edit_spell_check)};
		}),
		submenu("&View", icon_index::output, [item, sep]
		{
			return std::vector<ui::command_ptr>{
				item(cid::view_explore), item(cid::view_sidebar_overview), sep,
				item(cid::view_navigate_mode), item(cid::view_word_wrap)};
		}),
		submenu("&Go", icon_index::forward, [item, sep]
		{
			return std::vector<ui::command_ptr>{
				item(cid::nav_back), item(cid::nav_forward), sep,
				item(cid::nav_quick_open), item(cid::nav_go_to_symbol), item(cid::nav_go_to_workspace_symbol),
				item(cid::nav_go_to_line), sep,
				item(cid::nav_go_to_definition), item(cid::nav_find_references),
				item(cid::nav_switch_header_source), item(cid::nav_go_to_test)};
		}),
		submenu("Re&view", icon_index::flag, [item, sep]
		{
			return std::vector<ui::command_ptr>{
				item(cid::view_toggle_changes), item(cid::git_show_changes), sep,
				item(cid::review_next_finding), item(cid::review_previous_finding),
				item(cid::git_next_changed_file), item(cid::git_previous_changed_file),
				item(cid::git_next_change), item(cid::git_previous_change), sep,
				item(cid::review_mark_reviewed), item(cid::review_add_note), item(cid::review_copy_prompt), sep,
				item(cid::review_checkpoint), item(cid::review_clear_checkpoint), sep,
				item(cid::review_check_dependencies_online), item(cid::git_refresh)};
		}),
		submenu("&Project", icon_index::console, [this] { return project_submenu(); }), sep,
		submenu("&Help", icon_index::help, [this, item]
		{
			std::vector<ui::command_ptr> help{item(cid::app_about), item(cid::help_check_updates)};
			if (!_available_version.empty()) help.push_back(item(cid::help_new_version));
			help.push_back(item(cid::help_send_crash_reports));
			help.push_back(item(cid::help_run_tests));
			return help;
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
		case cid::edit_format_document:
			c.need = ui::agent_tier::write;
			c.why = "changes files";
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
		case cid::review_copy_prompt:
			c.need = ui::agent_tier::write;
			c.why = "uses the clipboard";
			break;
		case cid::review_check_dependencies_online:
			c.need = ui::agent_tier::network;
			c.why = "asks package registries about new dependencies";
			break;
		case cid::help_check_updates:
			c.need = ui::agent_tier::network;
			c.why = "asks GitHub about a newer release";
			break;
		case cid::help_send_crash_reports:
			c.need = ui::agent_tier::network;
			c.why = "decides whether crash reports go to diffractor.com";
			break;
		case cid::help_new_version:
			c.need = ui::agent_tier::launch;
			c.why = "opens the update downloads in the system browser";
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
		case cid::project_run:
		case cid::project_build:
		case cid::project_test:
		case cid::project_console:
			c.need = ui::agent_tier::launch;
			c.why = "opens a console window that runs the project's command";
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
