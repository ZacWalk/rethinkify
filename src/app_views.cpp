// app_views.cpp — the application policy the shared views ask for.
//
// ui::view_context is what every libdesktop-ui view consults for the things that
// are the same across views but differ between applications: what the status bar
// says, what Escape does, how zoom applies, and what a right-click offers. The
// first three are one-liners on app_state; the popup menu is this file.

#include "pch.h"
#include "ui.h"
#include "app.h"
#include "document.h"
#include "commands.h"
#include "view_doc.h"
#include "app_state.h"

std::vector<ui::command_ptr> app_state::popup_menu_items(ui::doc_view& view, const core::pointi& client_pt)
{
	std::vector<ui::command_ptr> items;
	const auto& doc = view.buffer();
	// A read-only pane can copy and select, and that is all it can do; a preview, navigating, can be edited as text
	if (!view.is_editable() || !doc)
	{
		items.push_back(command_menu_item(command_id::edit_copy));
		// separator
		items.push_back(make_ui_separator());
		items.push_back(command_menu_item(command_id::edit_select_all));
		if (_navigating && (is_markdown(get_mode()) || is_csv(get_mode())))
		{
			items.push_back(make_ui_separator());
			auto edit = make_ui_command("&Edit the Text", [this] { set_navigating(false); });
			edit->icon = icon_index::edit;
			items.push_back(std::move(edit));
		}
		return items;
	}
	const auto active = active_item();
	const auto this_document = active && active->doc == doc;
	// Navigating, a right-click offers where the name under it leads, and nothing that would change the text
	if (_navigating && this_document) return navigation_menu_items(view, client_pt);
	// Cut, Copy and Paste first, one row of buttons as in the main menu
	auto clipboard = make_ui_command({});
	clipboard->buttons = {command_menu_item(command_id::edit_cut), command_menu_item(command_id::edit_copy),
	                      command_menu_item(command_id::edit_paste)};
	items.push_back(std::move(clipboard));
	items.push_back(make_ui_separator());
	// The document's file changed on disk underneath its edits: comparing the two, or taking the disk's
	if (this_document && active->disk_conflict != 0 && !active->missing_on_disk)
	{
		items.push_back(command_menu_item(command_id::file_compare_disk));
		items.push_back(command_menu_item(command_id::file_reload));
		items.push_back(make_ui_separator());
	}
	// Spelling suggestions for the word under the cursor
	if (doc->spell_check())
	{
		const auto text_pos = view.text_at(client_pt);
		const auto word_start = doc->word_to_left(text_pos);
		const auto word_end = doc->word_to_right(text_pos);
		if (word_start != word_end && word_start.y == word_end.y)
		{
			std::string line_text;
			(*doc)[word_start.y].render(line_text);
			const auto word = line_text.substr(word_start.x, word_end.x - word_start.x);
			if (!word.empty() && !spell_check_word(word))
			{
				const text_selection word_sel(word_start, word_end);
				for (const auto& suggestion : spell_suggest(word))
					items.push_back(make_ui_command(ui::escape_mnemonic(suggestion), [doc, word_sel, suggestion]
					{
						doc->select(word_sel);
						undo_group ug(doc);
						doc->replace_text(ug, word_sel, suggestion);
					}));
				// separator
				if (items.back() && !items.back()->text.empty()) items.push_back(make_ui_separator());
				items.push_back(make_ui_command("Add to Dictionary", [this, word]
				{
					spell_add_word(word);
					invalidate(invalid::doc);
				}));
				// separator
				items.push_back(make_ui_separator());
			}
		}
	}
	// Edit commands
	items.push_back(command_menu_item(command_id::edit_undo));
	items.push_back(command_menu_item(command_id::edit_redo));
	items.push_back(make_ui_separator());
	items.push_back(command_menu_item(command_id::edit_delete));
	items.push_back(command_menu_item(command_id::edit_select_all));
	items.push_back(command_menu_item(command_id::edit_find));

	auto definition = command_menu_item(command_id::nav_go_to_definition);
	if (this_document && definition->enable)
	{
		// Copy keeps the selection; navigation uses the name actually clicked within it.
		const auto target = view.text_at(client_pt);
		definition->invoke = [doc, target, action = std::move(definition->invoke)]
		{
			doc->select(target);
			if (action) action();
		};
		items.push_back(make_ui_separator());
		items.push_back(std::move(definition));
		auto refs = command_menu_item(command_id::nav_find_references);
		refs->invoke = [doc, target, action = std::move(refs->invoke)]
		{
			doc->select(target);
			if (action) action();
		};
		items.push_back(std::move(refs));
		items.push_back(command_menu_item(command_id::nav_switch_header_source));
		items.push_back(command_menu_item(command_id::nav_go_to_test));
		items.push_back(command_menu_item(command_id::edit_format_document));
		items.push_back(command_menu_item(command_id::review_add_note,
		                                  [this, active, line = target.y] { add_note(active->path, line); }));
	}

	// The document as a file: what git says changed in it, and where it is
	if (this_document && !active->path.is_empty() && active->path.is_save_valid())
	{
		items.push_back(make_ui_separator());
		if (shows_changes_of(active))
			items.push_back(command_menu_item(command_id::git_show_changes, [this, active] { show_changes(active); }));
		items.push_back(
			command_menu_item(command_id::file_copy_path, [this, active] { copy_item_path(active, false); }));
		items.push_back(
			command_menu_item(command_id::file_copy_relative_path, [this, active] { copy_item_path(active, true); }));
		items.push_back(command_menu_item(command_id::file_reveal, [active] { reveal_item(active); }));
	}
	return items;
}

std::vector<ui::command_ptr> app_state::navigation_menu_items(ui::doc_view& view, const core::pointi& client_pt)
{
	std::vector<ui::command_ptr> items;
	const auto doc = view.buffer();
	const auto active = active_item();
	const auto at = view.text_at(client_pt);
	const auto name = name_at(at);
	// Each acts on the name pressed, wherever the caret was
	const auto on_name = [&doc, at](ui::command_ptr command)
	{
		command->invoke = [doc, at, action = std::move(command->invoke)]
		{
			doc->select(text_selection(at, at));
			if (action) action();
		};
		return command;
	};

	if (can_navigate_cpp())
	{
		if (!name.word.empty())
		{
			items.push_back(on_name(command_menu_item(command_id::nav_go_to_definition)));
			auto declaration = make_ui_command("Go to De&claration", [this, at] { go_to_counterpart_at(at, true); });
			declaration->icon = icon_index::symbol;
			items.push_back(std::move(declaration));
			items.push_back(on_name(command_menu_item(command_id::nav_find_references)));
		}
		items.push_back(command_menu_item(command_id::nav_switch_header_source));
		items.push_back(command_menu_item(command_id::nav_go_to_test));
		items.push_back(make_ui_separator());
	}
	items.push_back(command_menu_item(command_id::edit_copy));
	items.push_back(command_menu_item(command_id::edit_select_all));
	items.push_back(command_menu_item(command_id::edit_find));
	if (active && !active->path.is_empty() && active->path.is_save_valid())
	{
		items.push_back(command_menu_item(command_id::review_add_note,
		                                  [this, active, line = at.y] { add_note(active->path, line); }));
		if (shows_changes_of(active))
			items.push_back(command_menu_item(command_id::git_show_changes, [this, active] { show_changes(active); }));
	}
	items.push_back(make_ui_separator());
	auto edit = make_ui_command("&Edit the Text", [this] { set_navigating(false); });
	edit->icon = icon_index::edit;
	items.push_back(std::move(edit));
	if (active && !active->path.is_empty() && active->path.is_save_valid())
	{
		items.push_back(make_ui_separator());
		items.push_back(
			command_menu_item(command_id::file_copy_path, [this, active] { copy_item_path(active, false); }));
		items.push_back(
			command_menu_item(command_id::file_copy_relative_path, [this, active] { copy_item_path(active, true); }));
		items.push_back(command_menu_item(command_id::file_reveal, [active] { reveal_item(active); }));
	}
	return items;
}
