// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Quick open's tests: the lines a text is found in, its case rule (smart case: a capital makes it count), and the match
// the next step picks from a selection (quick_open.cpp find_text and next_match); the palette's commands; and the files
// found by name from the catalog of the workspace's listing.

#include "rt_quick.h"

#include "rt_test_support.h"

#include "rt_alloc.h"
#include "rt_app.h"
#include "rt_cmd.h"
#include "rt_doc.h"
#include "rt_path.h"
#include "rt_workspace.h"

#include <stdint.h>

// Find's matches (quick_open.cpp find_text and next_match): smart case, never overlapping, at most as many as asked for, and the
// next one after the selection either way round, wrapping at either end.
static void should_find_text_in_lines_and_step_through_it(rt_test_run* run)
{
	const dd_string lines[] = {
		dd_string_cstr("Alpha beta"),
		dd_string_cstr("gamma ALPHA"),
		dd_string_cstr(""),
		dd_string_cstr("alphalpha"),
	};
	rt_quick_match matches[16];

	const size_t count = rt_quick_find_text(lines, 4, dd_string_cstr("alpha"), 16, matches);
	const bool listed = count == 3 && matches[0].line == 0 && matches[0].column == 0 && matches[1].line == 1 &&
	                    matches[1].column == 6 && matches[2].line == 3 && matches[2].column == 0;
	rt_test_expect_true(run, listed, dd_string_cstr("case ignored, and a match never overlaps the one before"));

	const size_t capital = rt_quick_find_text(lines, 4, dd_string_cstr("Alpha"), 16, matches);
	rt_test_expect_true(run, capital == 1 && matches[0].line == 0 && matches[0].column == 0,
	                    dd_string_cstr("a capital makes case count"));

	const size_t limited = rt_quick_find_text(lines, 4, dd_string_cstr("alpha"), 2, matches);
	rt_test_expect_true(run, limited == 2 && matches[1].line == 1 && matches[1].column == 6,
	                    dd_string_cstr("as many as asked for"));

	// The matches of "alpha" again, for the steps
	rt_quick_find_text(lines, 4, dd_string_cstr("alpha"), 16, matches);
	txt_selection s = {0};
	s.start = (txt_location){0, 0};
	s.end = (txt_location){0, 0};
	rt_test_expect_equal_size(run, 0, (size_t)rt_quick_next_match(matches, count, s, true),
	                          dd_string_cstr("the caret on a match finds it"));
	s.end = (txt_location){5, 0};
	rt_test_expect_equal_size(run, 1, (size_t)rt_quick_next_match(matches, count, s, true),
	                          dd_string_cstr("the match selected finds the one after it"));
	s.start = (txt_location){9, 3};
	s.end = (txt_location){9, 3};
	rt_test_expect_equal_size(run, 0, (size_t)rt_quick_next_match(matches, count, s, true),
	                          dd_string_cstr("past the last, round to the first"));
	s.start = (txt_location){6, 1};
	s.end = (txt_location){11, 1};
	rt_test_expect_equal_size(run, 0, (size_t)rt_quick_next_match(matches, count, s, false),
	                          dd_string_cstr("back from a match, the one before it"));
	s.start = (txt_location){0, 0};
	s.end = (txt_location){5, 0};
	rt_test_expect_equal_size(run, 2, (size_t)rt_quick_next_match(matches, count, s, false),
	                          dd_string_cstr("back from the first, round to the last"));
	rt_test_expect_true(run, rt_quick_next_match(matches, 0, s, true) == -1,
	                    dd_string_cstr("none where nothing matched"));
}

// How many rows are labelled label.
static size_t count_labelled(const rt_quick_row* rows, size_t count, dd_string label)
{
	size_t found = 0;
	for (size_t i = 0; i < count; ++i)
		if (dd_string_eq(rt_quick_text(rows[i].label), label)) ++found;
	return found;
}

// A command run lately does not hide a better match: "go to line" is Go to Line, whatever was run last.
static void should_rank_commands_by_the_match_before_the_last_use(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_cmd_state saved = app->cmd;
	for (uint32_t i = 0; i < RT_CMD_COUNT; ++i) app->cmd.states[i] = 0;
	(void)rt_text_list_init(&app->session.recent_commands, 4);
	(void)rt_text_list_push(&app->session.recent_commands, dd_string_cstr("Go: Go to Symbol in File..."));
	size_t count = 0;
	(void)rt_quick_query(RT_PREFIX_COMMAND, dd_string_cstr("go to line"), (dd_string){0}, 1);
	const rt_quick_row* rows = rt_quick_rows(&count);
	rt_test_expect_true(run, count > 0 && rows[0].target == RT_CMD_NAV_GO_TO_LINE,
	                    dd_string_cstr("the best match comes first"));
	(void)rt_quick_query(RT_PREFIX_COMMAND, (dd_string){0}, (dd_string){0}, 2);
	rows = rt_quick_rows(&count);
	rt_test_expect_true(run, count > 0 && rows[0].target == RT_CMD_NAV_GO_TO_SYMBOL,
	                    dd_string_cstr("with nothing typed the last one run comes first"));
	rt_text_list_free(&app->session.recent_commands);
	app->cmd = saved;
	rt_quick_free();
}

// The palette lists the menus' commands under the titles the menus give them, with their keys at the right, and leaves out a
// command that is dimmed now (tests.cpp "should list the menu's commands in the palette").
static void should_list_the_menu_commands_in_the_palette(rt_test_run* run)
{
	rt_cmd_state* cmd = &rt_state()->cmd;
	const rt_cmd_state saved = *cmd;
	for (uint32_t i = 0; i < RT_CMD_COUNT; ++i) cmd->states[i] = 0;
	size_t count = 0;

	(void)rt_quick_query(RT_PREFIX_COMMAND, dd_string_cstr("open folder"), (dd_string){0}, 1);
	const rt_quick_row* rows = rt_quick_rows(&count);
	rt_test_expect_equal_size(run, 1, count > 0 ? 1 : 0, dd_string_cstr("the rows the palette offers for Open Folder"));
	if (count > 0)
	{
		rt_test_expect_equal_string(run, dd_string_cstr("Open Folder..."), rt_quick_text(rows[0].label),
		                            dd_string_cstr("Open Folder is a command"));
		rt_test_expect_equal_string(run, dd_string_cstr("ctrl+K ctrl+O"), rt_quick_text(rows[0].right),
		                            dd_string_cstr("with its chord"));
	}

	(void)rt_quick_query(RT_PREFIX_COMMAND, dd_string_cstr("reset zoom"), (dd_string){0}, 2);
	rows = rt_quick_rows(&count);
	rt_test_expect_true(run, count > 0 && dd_string_eq(rt_quick_text(rows[0].label), dd_string_cstr("Reset Zoom")),
	                    dd_string_cstr("a row's button is named by the table"));

	(void)rt_quick_query(RT_PREFIX_COMMAND, dd_string_cstr("history"), (dd_string){0}, 3);
	rows = rt_quick_rows(&count);
	rt_test_expect_equal_size(run, 1, count_labelled(rows, count, dd_string_cstr("View: History")),
	                          dd_string_cstr("a command is listed once, titled by its menu"));

	cmd->states[RT_CMD_VIEW_HISTORY] = UI_COMMAND_DISABLED;
	(void)rt_quick_query(RT_PREFIX_COMMAND, dd_string_cstr("history"), (dd_string){0}, 4);
	rows = rt_quick_rows(&count);
	rt_test_expect_equal_size(run, 0, count_labelled(rows, count, dd_string_cstr("View: History")),
	                          dd_string_cstr("and one it cannot run now is not"));
	*cmd = saved;
	rt_quick_free();
}

static void should_find_text_in_lines_and_step_through_it_case(dd_test* t)
{
	rt_test_case(t, should_find_text_in_lines_and_step_through_it);
}

// Hands the listing of entries to the workspace, as a listing job's answer would.
static bool set_listing(rt_test_run* run, const rt_workspace_entry* entries, size_t count, const dd_block** listing)
{
	*listing = NULL;
	if (!rt_test_expect_true(run, rt_workspace_pack_listing(entries, count, listing) == DD_OK && *listing != NULL,
	                         dd_string_cstr("the listing packs")))
	{
		return false;
	}
	rt_workspace_set_files(*listing);
	return true;
}

// The one row a file query answers labelled label, or null when there is not one.
static const rt_quick_row* only_file_row(rt_test_run* run, const char* query, const char* label, uint32_t number,
                                         const char* what)
{
	size_t count = 0;
	(void)rt_quick_query(RT_PREFIX_FILE, dd_string_cstr(query), (dd_string){0}, number);
	const rt_quick_row* rows = rt_quick_rows(&count);
	const bool one = count_labelled(rows, count, dd_string_cstr(label)) == 1;
	rt_test_expect_true(run, one, dd_string_cstr(what));
	if (!one) return NULL;
	for (size_t i = 0; i < count; ++i)
		if (dd_string_eq(rt_quick_text(rows[i].label), dd_string_cstr(label))) return &rows[i];
	return NULL;
}

// Files by name: a file in a folder as one at the root, labelled by its name, with the folder it is in, in the host's
// separators, beside it.
static void should_find_files_by_name_in_their_folders(rt_test_run* run)
{
	const rt_workspace_entry entries[] = {
		{.path = DD_STR("src"),
		 .name = DD_STR("src"),
		 .repo = RT_WORKSPACE_NO_REPO,
		 .flags = RT_WORKSPACE_ENTRY_FOLDER,
		 .below = 3},
		{.path = DD_STR("src/net"),
		 .name = DD_STR("net"),
		 .repo = RT_WORKSPACE_NO_REPO,
		 .flags = RT_WORKSPACE_ENTRY_FOLDER,
		 .below = 1},
		{.path = DD_STR("src/net/http.c"), .name = DD_STR("http.c"), .repo = RT_WORKSPACE_NO_REPO},
		{.path = DD_STR("src/main.c"), .name = DD_STR("main.c"), .repo = RT_WORKSPACE_NO_REPO},
		{.path = DD_STR("notes.txt"), .name = DD_STR("notes.txt"), .repo = RT_WORKSPACE_NO_REPO},
	};
	const dd_block* listing = NULL;
	if (set_listing(run, entries, sizeof entries / sizeof entries[0], &listing))
	{
		const uint8_t sep = rt_path_separator();
		const uint8_t folder[] = {'s', 'r', 'c', sep, 'n', 'e', 't'};
		const rt_quick_row* row = only_file_row(run, "http", "http.c", 1, "a file in a folder is found by its name");
		if (row != NULL)
		{
			rt_test_expect_equal_string(run, dd_string_make(folder, sizeof folder), rt_quick_text(row->description),
			                            dd_string_cstr("with its folder beside it"));
		}
		row = only_file_row(run, "notes", "notes.txt", 2, "and so is one at the root");
		if (row != NULL)
		{
			rt_test_expect_equal_size(run, 0, rt_quick_text(row->description).len,
			                          dd_string_cstr("which has no folder beside it"));
		}
	}
	rt_workspace_set_files(NULL);
	rt_quick_free();
}

// The folder picker's '..' row goes to the folder above the one the text names, and stores that folder's path: the workspace for a
// folder one level below it, and the text it shows is the folder's own text.
static void should_store_the_parent_folder_on_the_up_row(rt_test_run* run)
{
	rt_app* app = rt_state();
	const dd_string saved_root = app->flow.root;
	const dd_string root = dd_string_cstr("workspace");
	app->flow.root = root;
	const rt_workspace_entry entries[] = {
		{.path = DD_STR("src"),
	     .name = DD_STR("src"),
	     .repo = RT_WORKSPACE_NO_REPO,
	     .flags = RT_WORKSPACE_ENTRY_FOLDER,
	     .below = 1},
		{.path = DD_STR("src/net"),
	     .name = DD_STR("net"),
	     .repo = RT_WORKSPACE_NO_REPO,
	     .flags = RT_WORKSPACE_ENTRY_FOLDER},
	};
	const dd_block* listing = NULL;
	if (set_listing(run, entries, sizeof entries / sizeof entries[0], &listing))
	{
		dd_string src = {0};
		(void)rt_path_join(rt_test_arena(run), root, dd_string_cstr("src"), &src);
		(void)rt_quick_query(RT_PREFIX_FOLDER_PICK, dd_string_cstr("src/net/"), root, 1);
		size_t count = 0;
		const rt_quick_row* rows = rt_quick_rows(&count);
		const rt_quick_row* up = NULL;
		for (size_t i = 0; i < count && up == NULL; ++i)
			if (dd_string_eq(rt_quick_text(rows[i].label), dd_string_cstr(".."))) up = &rows[i];
		if (rt_test_expect_true(run, up != NULL, dd_string_cstr("a '..' row is offered below a typed folder")))
		{
			rt_test_expect_true(run, up->kind == RT_QUICK_FOLDER_ENTRY && up->target != 0,
			                    dd_string_cstr("it is a folder entry that the box browses to"));
			rt_test_expect_equal_string(run, src, rt_quick_text(up->path),
			                            dd_string_cstr("it stores the folder above the typed one"));
			rt_test_expect_equal_string(run, dd_string_cstr("src/"), rt_quick_text(up->edit_text),
			                            dd_string_cstr("and the box shows that folder's text"));
		}
		(void)rt_quick_query(RT_PREFIX_FOLDER_PICK, dd_string_cstr("src/"), root, 2);
		rows = rt_quick_rows(&count);
		up = NULL;
		for (size_t i = 0; i < count && up == NULL; ++i)
			if (dd_string_eq(rt_quick_text(rows[i].label), dd_string_cstr(".."))) up = &rows[i];
		if (rt_test_expect_true(run, up != NULL, dd_string_cstr("a '..' row is offered below the workspace's folder")))
		{
			rt_test_expect_equal_string(run, root, rt_quick_text(up->path),
			                            dd_string_cstr("the folder above one level down is the workspace"));
			rt_test_expect_equal_size(run, 0, rt_quick_text(up->edit_text).len,
			                          dd_string_cstr("the box shows the workspace's own text, which is empty"));
		}
	}
	rt_workspace_set_files(NULL);
	app->flow.root = saved_root;
	rt_quick_free();
}

// An allocator that keeps the one block given back to it and hands it out again for the next request of its size, as a
// heap may: a listing made after one is freed can be given the freed one's address.
typedef struct reuse_alloc
{
	const dd_allocator* next;
	void* kept;
	size_t kept_size;
} reuse_alloc;

static void* reuse_alloc_alloc(void* ctx, size_t size)
{
	reuse_alloc* r = ctx;
	if (r->kept != NULL && r->kept_size == size)
	{
		void* p = r->kept;
		r->kept = NULL;
		return p;
	}
	return r->next->alloc(r->next->ctx, size);
}

static void reuse_alloc_free(void* ctx, void* p, size_t size)
{
	reuse_alloc* r = ctx;
	if (p == NULL) return;
	if (r->kept == NULL)
	{
		r->kept = p;
		r->kept_size = size;
		return;
	}
	r->next->free(r->next->ctx, p, size);
}

// A new listing at the address of the one it replaced is a new listing: the catalog quick open made from the old one is
// made again, not kept because the address matches.
static void should_catalog_a_new_listing_at_an_old_address(rt_test_run* run)
{
	const rt_workspace_entry first[] = {
		{.path = DD_STR("alpha.c"), .name = DD_STR("alpha.c"), .repo = RT_WORKSPACE_NO_REPO},
	};
	const rt_workspace_entry second[] = {
		{.path = DD_STR("bravo.c"), .name = DD_STR("bravo.c"), .repo = RT_WORKSPACE_NO_REPO},
	};
	const dd_block* listing = NULL;
	if (set_listing(run, first, 1, &listing))
	{
		(void)only_file_row(run, "alpha", "alpha.c", 1, "the first listing's file is found");
		const uintptr_t address = (uintptr_t)listing;

		reuse_alloc reuse = {rt_alloc(), NULL, 0};
		const dd_allocator alloc = {reuse_alloc_alloc, reuse_alloc_free, &reuse};
		rt_alloc_use(&alloc);
		rt_workspace_set_files(NULL);
		const dd_status packed = rt_workspace_pack_listing(second, 1, &listing);
		rt_alloc_use(reuse.next);
		if (reuse.kept != NULL) reuse.next->free(reuse.next->ctx, reuse.kept, reuse.kept_size);

		if (rt_test_expect_true(run, packed == DD_OK && listing != NULL, dd_string_cstr("the second listing packs")))
		{
			rt_test_expect_true(run, (uintptr_t)listing == address,
			                    dd_string_cstr("the second listing has the first one's address"));
			rt_workspace_set_files(listing);
			(void)only_file_row(run, "bravo", "bravo.c", 2, "the second listing's file is found");
			size_t count = 0;
			(void)rt_quick_query(RT_PREFIX_FILE, dd_string_cstr("alpha"), (dd_string){0}, 3);
			const rt_quick_row* rows = rt_quick_rows(&count);
			rt_test_expect_equal_size(run, 0, count_labelled(rows, count, dd_string_cstr("alpha.c")),
			                          dd_string_cstr("and the first one's is not"));
		}
	}
	rt_workspace_set_files(NULL);
	rt_quick_free();
}

static void should_find_files_by_name_in_their_folders_case(dd_test* t)
{
	rt_test_case(t, should_find_files_by_name_in_their_folders);
}

static void should_catalog_a_new_listing_at_an_old_address_case(dd_test* t)
{
	rt_test_case(t, should_catalog_a_new_listing_at_an_old_address);
}

static dd_string selected_label(void)
{
	size_t count = 0;
	const rt_quick_row* rows = rt_quick_rows(&count);
	uint32_t query = 0;
	int32_t selected = -1;
	dd_string message = {0};
	rt_quick_answer_info(&query, &selected, &message);
	return selected >= 0 && (size_t)selected < count ? rt_quick_text(rows[selected].label) : (dd_string){0};
}

// A breadcrumb's folder opens on the entry that leads to the document, and a recent file that is gone is not offered.
static void should_open_a_folder_on_the_document_and_skip_deleted_recents(rt_test_run* run)
{
	rt_app* app = rt_state();
	const dd_string saved_root = app->flow.root;
	const rt_docs saved_docs = app->docs;
	const rt_text_list saved_recent = app->session.recent_files;
	app->docs = (rt_docs){.active = RT_RESIDENT_DOCUMENTS};
	const rt_workspace_entry entries[] = {
		{.path = DD_STR("doc"), .name = DD_STR("doc"), .repo = RT_WORKSPACE_NO_REPO, .flags = RT_WORKSPACE_ENTRY_FOLDER},
		{.path = DD_STR("src"),
		 .name = DD_STR("src"),
		 .repo = RT_WORKSPACE_NO_REPO,
		 .flags = RT_WORKSPACE_ENTRY_FOLDER,
		 .below = 2},
		{.path = DD_STR("src/a.c"), .name = DD_STR("a.c"), .repo = RT_WORKSPACE_NO_REPO},
		{.path = DD_STR("src/b.c"), .name = DD_STR("b.c"), .repo = RT_WORKSPACE_NO_REPO},
	};
	dd_arena* arena = rt_test_arena(run);
	dd_string root = {0};
	dd_string src = {0};
	dd_string path = {0};
	dd_string kept = {0};
	dd_string gone = {0};
	const bool made = rt_test_file(run, dd_string_cstr("kept.txt"), &kept) &&
	                  rt_test_file(run, dd_string_cstr("gone.txt"), &gone) &&
	                  rt_test_write_file(run, kept, dd_view_u8_make((const uint8_t*)"x", 1));
	root = rt_path_parent(kept);
	const dd_block* listing = NULL;
	rt_doc* doc = NULL;
	if (rt_test_expect_true(run,
	                        made && rt_path_join(arena, root, dd_string_cstr("src"), &src) == DD_OK &&
	                            rt_path_join(arena, src, dd_string_cstr("b.c"), &path) == DD_OK &&
	                            rt_doc_new(path, &doc) == DD_OK && rt_text_list_init(&app->session.recent_files, 4) == DD_OK,
	                        dd_string_cstr("the files are made")) &&
	    set_listing(run, entries, sizeof entries / sizeof entries[0], &listing))
	{
		app->flow.root = root;
		rt_doc_free(rt_docs_add(&app->docs, doc));
		(void)rt_quick_query(RT_PREFIX_FOLDER_PICK, (dd_string){0}, root, 1);
		rt_test_expect_equal_string(run, dd_string_cstr("src"), selected_label(), dd_string_cstr("the folder above it"));
		(void)rt_quick_query(RT_PREFIX_FOLDER_PICK, (dd_string){0}, src, 2);
		rt_test_expect_equal_string(run, dd_string_cstr("b.c"), selected_label(), dd_string_cstr("the document itself"));

		(void)rt_text_list_append(&app->session.recent_files, kept);
		(void)rt_text_list_append(&app->session.recent_files, gone);
		(void)rt_quick_query(RT_PREFIX_FILE, (dd_string){0}, (dd_string){0}, 3);
		size_t count = 0;
		const rt_quick_row* rows = rt_quick_rows(&count);
		rt_test_expect_true(run, count_labelled(rows, count, dd_string_cstr("kept.txt")) == 1,
		                    dd_string_cstr("a recent file is offered"));
		rt_test_expect_true(run, count_labelled(rows, count, dd_string_cstr("gone.txt")) == 0,
		                    dd_string_cstr("a deleted one is not"));
		rt_doc_free(rt_docs_remove(&app->docs, doc));
	}
	else rt_doc_free(doc);
	rt_text_list_free(&app->session.recent_files);
	app->session.recent_files = saved_recent;
	rt_workspace_set_files(NULL);
	app->flow.root = saved_root;
	app->docs = saved_docs;
	rt_quick_free();
}

static void should_open_a_folder_on_the_document_and_skip_deleted_recents_case(dd_test* t)
{
	rt_test_case(t, should_open_a_folder_on_the_document_and_skip_deleted_recents);
}

static void should_store_the_parent_folder_on_the_up_row_case(dd_test* t)
{
	rt_test_case(t, should_store_the_parent_folder_on_the_up_row);
}

static void should_rank_commands_by_the_match_before_the_last_use_case(dd_test* t)
{
	rt_test_case(t, should_rank_commands_by_the_match_before_the_last_use);
}

static void should_list_the_menu_commands_in_the_palette_case(dd_test* t)
{
	rt_test_case(t, should_list_the_menu_commands_in_the_palette);
}

static const dd_test_case cases[] = {
	{"should_open_a_folder_on_the_document_and_skip_deleted_recents", should_open_a_folder_on_the_document_and_skip_deleted_recents_case},
	{"should_find_text_in_lines_and_step_through_it", should_find_text_in_lines_and_step_through_it_case},
	{"should_rank_commands_by_the_match_before_the_last_use",
	 should_rank_commands_by_the_match_before_the_last_use_case},
	{"should_list_the_menu_commands_in_the_palette", should_list_the_menu_commands_in_the_palette_case},
	{"should_find_files_by_name_in_their_folders", should_find_files_by_name_in_their_folders_case},
	{"should_catalog_a_new_listing_at_an_old_address", should_catalog_a_new_listing_at_an_old_address_case},
	{"should_store_the_parent_folder_on_the_up_row", should_store_the_parent_folder_on_the_up_row_case},
};

const dd_test_suite rt_quick_suite = {"quick", cases, sizeof cases / sizeof cases[0]};
