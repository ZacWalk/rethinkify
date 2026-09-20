// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The settings cases: what is loaded, clamped, replayed and written, on an overlay store held in memory, and a file the
// C++ program wrote, when RT_TEST_CPP_INI names one.

#include "rt_settings.h"

#include "rt_test_support.h"

#include "rt_path.h"
#include "rt_util.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/system.h"

#include <stdio.h>
#include <string.h>

static const sys_settings_config store_config = {.max_entries = 512, .max_bytes = 1024 * 1024};

// An in-memory store, which keeps what is set and reads it back: no file is touched.
static sys_settings* overlay_of(rt_test_run* run)
{
	const size_t size = sys_settings_size(&store_config);
	uint8_t* block = dd_arena_alloc(rt_test_arena(run), size, 8);
	sys_settings* store = NULL;
	if (block == NULL) return NULL;
	if (sys_settings_open_overlay(ld_slice_u8_make(block, size), &store_config, NULL, &store) != DD_OK) return NULL;
	return store;
}

// A path the host would name as absolute, in the case's arena: its separators are the host's.
static dd_string absolute(rt_test_run* run, const char* name)
{
	const char* prefix = rt_host_is_windows() ? "C:\\" : "/";
	const size_t a = strlen(prefix);
	const size_t b = strlen(name);
	uint8_t* p = dd_arena_alloc_uninit(rt_test_arena(run), a + b + 1, 1);
	if (p == NULL) return dd_string_cstr(name);
	memcpy(p, prefix, a);
	for (size_t i = 0; i < b; ++i)
	{
		const char c = name[i];
		p[a + i] = (uint8_t)(c == '\\' && !rt_host_is_windows() ? '/' : c);
	}
	p[a + b] = 0;
	return ld_string_make(p, a + b);
}

static void put_text(sys_settings* store, const char* section, const char* name, dd_string text)
{
	sys_settings_set_text(store, dd_string_cstr(section), dd_string_cstr(name), text);
}

static void put_numbered(sys_settings* store, const char* section, const char* prefix, size_t number, dd_string text)
{
	char key[32];
	snprintf(key, sizeof key, "%s%zu", prefix, number);
	put_text(store, section, key, text);
}

static void should_clamp_value(rt_test_run* run)
{
	sys_settings* store = overlay_of(run);
	if (store == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the store does not open"));
		return;
	}
	sys_settings_set_i32(store, dd_string_cstr("Font"), dd_string_cstr("TextSize"), 100);
	sys_settings_set_i32(store, dd_string_cstr("Font"), dd_string_cstr("ListSize"), 2);
	sys_settings_set_f64(store, dd_string_cstr("Splitter"), dd_string_cstr("PanelRatio"), 2.0);
	sys_settings_set_f64(store, dd_string_cstr("Splitter"), dd_string_cstr("ReviewRatio"), -1.0);

	rt_settings s;
	rt_session ses;
	if (rt_session_init(&ses) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the session"));
		return;
	}
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_equal_i64(run, RT_FONT_MAX, s.text_size, dd_string_cstr("the text size, kept to 72"));
	rt_test_expect_equal_i64(run, RT_FONT_MIN, s.list_size, dd_string_cstr("the list size, kept to 8"));
	rt_test_expect_true(run, s.panel_ratio == 0.95, dd_string_cstr("the panel ratio, kept to 0.95"));
	rt_test_expect_true(run, s.review_ratio == 0.05, dd_string_cstr("the review ratio, kept to 0.05"));
	rt_test_expect_true(run, s.diff_markers && s.inline_diff && s.diff_ratio == 0.5, dd_string_cstr("default to markers and an even split"));
	sys_settings_set_bool(store, dd_string_cstr("View"), dd_string_cstr("InlineDiff"), false);
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_true(run, !s.diff_markers && !s.inline_diff, dd_string_cstr("retain an existing side-by-side choice"));
	rt_session_free(&ses);
}

static void should_save_and_load_every_setting(rt_test_run* run)
{
	sys_settings* store = overlay_of(run);
	rt_settings s = {
		.text_size = 30,
		.list_size = 14,
		.panel_ratio = 0.31,
		.review_ratio = 0.66,
		.diff_ratio = 0.37,
		.inline_diff = false,
		.diff_markers = true,
		.sidebar_overview = false,
		.projects_expanded = false,
		.check_dependencies_online = true,
		.send_crash_reports = false,
		.word_wrap = false,
		.navigate = false,
		.spell_check = RT_SPELL_ENABLED,
	};
	rt_session ses;
	rt_session_init(&ses);
	rt_text_list_push(&ses.recent_files, absolute(run, "a.cpp"));
	rt_run_overrides_set(&ses.runs, absolute(run, "app"), dd_string_cstr("cmake --build ."));
	dd_error error;
	memset(&error, 0, sizeof error);
	rt_test_expect_true(run, rt_settings_save(store, &s, &ses, &error) == DD_OK, dd_string_cstr("the save"));

	rt_settings back;
	rt_session loaded;
	rt_session_init(&loaded);
	rt_test_expect_true(run, rt_settings_load(store, &back, &loaded, &error) == DD_OK, dd_string_cstr("the load"));
	rt_test_expect_equal_i64(run, 30, back.text_size, dd_string_cstr("text size"));
	rt_test_expect_equal_i64(run, 14, back.list_size, dd_string_cstr("list size"));
	rt_test_expect_true(run, back.panel_ratio == 0.31 && back.review_ratio == 0.66, dd_string_cstr("the ratios"));
	rt_test_expect_true(run, back.diff_markers && !back.inline_diff && back.diff_ratio == 0.37,
	                    dd_string_cstr("markers retain the previous split layout and divider"));
	rt_test_expect_true(run, !back.sidebar_overview && !back.projects_expanded && back.check_dependencies_online,
	                    dd_string_cstr("the view and review flags"));
	rt_test_expect_true(run, !back.send_crash_reports && !back.word_wrap && !back.navigate,
	                    dd_string_cstr("the rest of the flags"));
	rt_test_expect_true(run, back.spell_check == RT_SPELL_ENABLED, dd_string_cstr("the spell check mode"));
	rt_test_expect_equal_size(run, 1, loaded.recent_files.count, dd_string_cstr("the recent file"));
	rt_test_expect_equal_string(run, absolute(run, "a.cpp"), rt_text_list_get(&loaded.recent_files, 0),
	                            dd_string_cstr("the recent file's path"));
	bool found = false;
	const dd_string command = rt_run_overrides_command(&loaded.runs, absolute(run, "app"), &found);
	rt_test_expect_true(run, found, dd_string_cstr("the project's run command is kept"));
	rt_test_expect_equal_string(run, dd_string_cstr("cmake --build ."), command, dd_string_cstr("the command"));
	rt_session_free(&ses);
	rt_session_free(&loaded);
}

static void should_read_recent_folders_as_the_program_replays_them(rt_test_run* run)
{
	sys_settings* store = overlay_of(run);
	put_numbered(store, "RecentFolders", "Folder", 1, absolute(run, "a"));
	put_numbered(store, "RecentFolders", "Document", 1, absolute(run, "a\\doc1.md"));
	put_numbered(store, "RecentFolders", "Document", 2, absolute(run, "lost\\doc.md"));
	put_numbered(store, "RecentFolders", "Folder", 3, absolute(run, "b"));
	put_numbered(store, "RecentFolders", "Folder", 4, absolute(run, "a"));
	put_numbered(store, "RecentFolders", "Document", 4, absolute(run, "a\\doc4.md"));

	rt_settings s;
	rt_session ses;
	rt_session_init(&ses);
	rt_settings_load(store, &s, &ses, NULL);

	// Replayed oldest first: a folder that comes again keeps its document when the newer entry has none, and the
	// entry with no folder is dropped with its document.
	rt_test_expect_equal_size(run, 2, ses.recent_folders.count, dd_string_cstr("the folders kept"));
	rt_test_expect_equal_string(run, absolute(run, "a"), rt_text_list_get(&ses.recent_folders, 0),
	                            dd_string_cstr("the newest folder"));
	rt_test_expect_equal_string(run, absolute(run, "a\\doc1.md"), rt_text_list_get(&ses.recent_documents, 0),
	                            dd_string_cstr("its document"));
	rt_test_expect_equal_string(run, absolute(run, "b"), rt_text_list_get(&ses.recent_folders, 1),
	                            dd_string_cstr("the next folder"));
	rt_test_expect_equal_size(run, 0, rt_text_list_get(&ses.recent_documents, 1).len,
	                          dd_string_cstr("no document for it"));
	rt_session_free(&ses);
}

static void should_read_recent_files_in_order_and_skip_empty_ones(rt_test_run* run)
{
	sys_settings* store = overlay_of(run);
	put_numbered(store, "RecentFiles", "File", 2, absolute(run, "x.cpp"));
	put_numbered(store, "RecentFiles", "File", 3, absolute(run, "y.cpp"));
	rt_settings s;
	rt_session ses;
	rt_session_init(&ses);
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_equal_size(run, 2, ses.recent_files.count, dd_string_cstr("the files kept"));
	rt_test_expect_equal_string(run, absolute(run, "x.cpp"), rt_text_list_get(&ses.recent_files, 0),
	                            dd_string_cstr("the first"));
	rt_test_expect_equal_string(run, absolute(run, "y.cpp"), rt_text_list_get(&ses.recent_files, 1),
	                            dd_string_cstr("the second"));
	rt_session_free(&ses);
}

static void should_start_with_a_folder_and_document_that_exist(rt_test_run* run)
{
	dd_string file;
	if (!rt_test_file(run, dd_string_cstr("start.md"), &file)) return;
	dd_view_u8 none = {NULL, 0};
	if (!rt_test_write_file(run, file, none)) return;
	const dd_string folder = rt_path_parent(file);

	sys_settings* store = overlay_of(run);
	put_text(store, "Recent", "Folder", absolute(run, "rt-missing-folder-that-is-not-there"));
	put_text(store, "Recent", "Document", absolute(run, "rt-missing-document.md"));
	rt_settings s;
	rt_session ses;
	rt_session_init(&ses);
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_equal_size(run, 0, ses.startup_folder.count, dd_string_cstr("a missing folder is none"));
	rt_test_expect_equal_size(run, 0, ses.startup_document.count, dd_string_cstr("a missing document is none"));

	put_text(store, "Recent", "Folder", folder);
	put_text(store, "Recent", "Document", file);
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_equal_string(run, folder, rt_text_list_get(&ses.startup_folder, 0),
	                            dd_string_cstr("the folder that exists"));
	rt_test_expect_equal_string(run, file, rt_text_list_get(&ses.startup_document, 0),
	                            dd_string_cstr("the document that exists"));
	rt_session_free(&ses);
}

static void should_save_projects_in_the_order_the_program_keeps_them(rt_test_run* run)
{
	sys_settings* store = overlay_of(run);
	rt_settings s = {.text_size = 24,
	                 .list_size = 20,
	                 .panel_ratio = 0.2,
	                 .review_ratio = 0.28,
	                 .spell_check = RT_SPELL_AUTO};
	rt_session ses;
	rt_session_init(&ses);
	rt_run_overrides_set(&ses.runs, absolute(run, "b"), dd_string_cstr("make b"));
	rt_run_overrides_set(&ses.runs, absolute(run, "a"), dd_string_cstr("make a"));
	dd_error error;
	memset(&error, 0, sizeof error);
	rt_test_expect_true(run, rt_settings_save(store, &s, &ses, &error) == DD_OK, dd_string_cstr("the save"));

	char key[32];
	const sys_settings* read = store;
	dd_string text;
	size_t needed = 0;
	dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), RT_PATH_MAX);
	rt_test_expect_true(run,
	                    sys_settings_get_text(read, dd_string_cstr("Projects"), dd_string_cstr("Folder1"), storage,
	                                          &text, &needed) == DD_OK,
	                    dd_string_cstr("the first project"));
	rt_test_expect_equal_string(run, absolute(run, "a"), text, dd_string_cstr("sorted by folder"));
	snprintf(key, sizeof key, "%s", "Folder2");
	rt_test_expect_true(run,
	                    sys_settings_get_text(read, dd_string_cstr("Projects"), dd_string_cstr(key), storage, &text, &needed) ==
	                        DD_OK,
	                    dd_string_cstr("the second project"));
	rt_test_expect_equal_string(run, absolute(run, "b"), text, dd_string_cstr("the second in order"));
	int32_t count = 0;
	sys_settings_get_i32(read, dd_string_cstr("Projects"), dd_string_cstr("Count"), &count);
	rt_test_expect_equal_i64(run, 2, count, dd_string_cstr("the count written"));
	rt_session_free(&ses);
}

static void should_read_and_write_the_spell_check_modes(rt_test_run* run)
{
	sys_settings* store = overlay_of(run);
	rt_settings s;
	rt_session ses;
	rt_session_init(&ses);
	put_text(store, "View", "SpellCheck", dd_string_cstr("on"));
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_true(run, s.spell_check == RT_SPELL_ENABLED, dd_string_cstr("on is enabled"));
	put_text(store, "View", "SpellCheck", dd_string_cstr("OFF"));
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_true(run, s.spell_check == RT_SPELL_DISABLED, dd_string_cstr("off, in any case, is disabled"));
	put_text(store, "View", "SpellCheck", dd_string_cstr("sometimes"));
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_true(run, s.spell_check == RT_SPELL_AUTO, dd_string_cstr("anything else is auto"));
	rt_settings_save_spell_check(store, RT_SPELL_ENABLED);
	dd_string text;
	size_t needed = 0;
	dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), 16);
	sys_settings_get_text(store, dd_string_cstr("View"), dd_string_cstr("SpellCheck"), storage, &text, &needed);
	rt_test_expect_equal_string(run, dd_string_cstr("1"), text, dd_string_cstr("enabled is written as 1"));
	rt_session_free(&ses);
}

static void should_write_the_crash_report_and_dependency_flags_alone(rt_test_run* run)
{
	sys_settings* store = overlay_of(run);
	rt_settings s;
	rt_session ses;
	rt_session_init(&ses);
	rt_settings_save_send_crash_reports(store, false);
	rt_settings_save_check_dependencies_online(store, true);
	rt_settings_load(store, &s, &ses, NULL);
	rt_test_expect_true(run, !s.send_crash_reports, dd_string_cstr("the crash report flag is written off"));
	rt_test_expect_true(run, s.check_dependencies_online, dd_string_cstr("the dependency flag is written on"));
	rt_session_free(&ses);
}

static void should_keep_a_list_newest_first_within_its_capacity(rt_test_run* run)
{
	rt_text_list list;
	rt_text_list_init(&list, 3);
	rt_text_list_push(&list, dd_string_cstr("a"));
	rt_text_list_push(&list, dd_string_cstr("b"));
	rt_text_list_push(&list, dd_string_cstr("c"));
	rt_text_list_push(&list, dd_string_cstr("d"));
	rt_test_expect_equal_string(run, dd_string_cstr("d"), rt_text_list_get(&list, 0), dd_string_cstr("the newest"));
	rt_test_expect_equal_size(run, 3, list.count, dd_string_cstr("the capacity"));
	rt_text_list_push(&list, dd_string_cstr("c"));
	rt_test_expect_equal_string(run, dd_string_cstr("c"), rt_text_list_get(&list, 0),
	                            dd_string_cstr("a repeat moves to the front"));
	rt_test_expect_equal_string(run, dd_string_cstr("d"), rt_text_list_get(&list, 1),
	                            dd_string_cstr("the rest keep their order"));
	rt_test_expect_equal_string(run, dd_string_cstr("b"), rt_text_list_get(&list, 2),
	                            dd_string_cstr("the oldest kept"));
	rt_text_list_free(&list);
}

static void should_keep_a_list_correct_while_its_arena_compacts(rt_test_run* run)
{
	rt_text_list list;
	rt_text_list_init(&list, 2);
	char text[64];
	for (int32_t i = 0; i < 4000; ++i)
	{
		snprintf(text, sizeof text, "a path number %" PRId32 ", with some length to it", i);
		rt_text_list_push(&list, dd_string_cstr(text));
	}
	rt_test_expect_equal_string(run, dd_string_cstr("a path number 3999, with some length to it"),
	                            rt_text_list_get(&list, 0), dd_string_cstr("the newest after compaction"));
	rt_test_expect_equal_string(run, dd_string_cstr("a path number 3998, with some length to it"),
	                            rt_text_list_get(&list, 1), dd_string_cstr("the one before, after compaction"));
	rt_text_list_free(&list);
}

// Reads every key the C++ program writes from a file it wrote, loads it and saves the values back to a store: what came
// back must be what the file held. Runs only when RT_TEST_CPP_INI names the file.
static void should_read_the_settings_the_cpp_program_wrote(rt_test_run* run)
{
	const dd_string variable = DD_STR("RT_TEST_CPP_INI");
	dd_string path = {NULL, 0};
	size_t needed = 0;
	const dd_status sized = sys_env_get(variable, dd_slice_u8_make(NULL, 0), &path, &needed, NULL);
	if (sized != DD_NOT_FOUND)
	{
		if (!rt_test_expect_true(run, (sized == DD_TOO_SMALL || sized == DD_OK) && needed > 0,
		                         dd_string_cstr("RT_TEST_CPP_INI can be sized")))
		{
			return;
		}
		const dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), needed);
		if (!rt_test_expect_true(run, storage.p != NULL, dd_string_cstr("RT_TEST_CPP_INI fits in the test arena")))
		{
			return;
		}
		if (!rt_test_expect_equal_i64(run, DD_OK, sys_env_get(variable, storage, &path, NULL, NULL),
		                              dd_string_cstr("RT_TEST_CPP_INI can be read")))
		{
			return;
		}
	}
	if (sized == DD_NOT_FOUND || path.len == 0)
	{
		dd_test_skip(rt_test_of(run), "RT_TEST_CPP_INI is not set");
		return;
	}

	const size_t size = sys_settings_size(&store_config);
	uint8_t* block = dd_arena_alloc(rt_test_arena(run), size, 8);
	sys_settings* file = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status opened = rt_host_is_windows() ? sys_settings_open_profile(ld_slice_u8_make(block, size),
	                                                                          &store_config, path, &file, &error)
	                                              : sys_settings_open_ini(ld_slice_u8_make(block, size), &store_config,
	                                                                      path, &file, &error);
	if (!rt_test_expect_true(run, opened == DD_OK, dd_string_cstr("the C++ file opens"))) return;

	rt_settings loaded;
	rt_session ses;
	rt_session_init(&ses);
	if (!rt_test_expect_true(run, rt_settings_load(file, &loaded, &ses, &error) == DD_OK, dd_string_cstr("the load")))
		return;

	sys_settings* copy = overlay_of(run);
	rt_test_expect_true(run, rt_settings_save(copy, &loaded, &ses, &error) == DD_OK, dd_string_cstr("the save"));

	int32_t a = 0;
	int32_t b = 0;
	sys_settings_get_i32(file, dd_string_cstr("Font"), dd_string_cstr("TextSize"), &a);
	sys_settings_get_i32(copy, dd_string_cstr("Font"), dd_string_cstr("TextSize"), &b);
	rt_test_expect_equal_i64(run, a, b, dd_string_cstr("the text size"));
	sys_settings_get_i32(file, dd_string_cstr("Font"), dd_string_cstr("ListSize"), &a);
	sys_settings_get_i32(copy, dd_string_cstr("Font"), dd_string_cstr("ListSize"), &b);
	rt_test_expect_equal_i64(run, a, b, dd_string_cstr("the list size"));
	double x = 0;
	double y = 0;
	sys_settings_get_f64(file, dd_string_cstr("Splitter"), dd_string_cstr("PanelRatio"), &x);
	sys_settings_get_f64(copy, dd_string_cstr("Splitter"), dd_string_cstr("PanelRatio"), &y);
	rt_test_expect_true(run, x == y, dd_string_cstr("the panel ratio"));
	sys_settings_get_f64(file, dd_string_cstr("Splitter"), dd_string_cstr("ReviewRatio"), &x);
	sys_settings_get_f64(copy, dd_string_cstr("Splitter"), dd_string_cstr("ReviewRatio"), &y);
	rt_test_expect_true(run, x == y, dd_string_cstr("the review ratio"));
	rt_session_free(&ses);
}

static void should_clamp_value_case(dd_test* t)
{
	rt_test_case(t, should_clamp_value);
}

static void should_save_and_load_every_setting_case(dd_test* t)
{
	rt_test_case(t, should_save_and_load_every_setting);
}

static void should_read_recent_folders_as_the_program_replays_them_case(dd_test* t)
{
	rt_test_case(t, should_read_recent_folders_as_the_program_replays_them);
}

static void should_read_recent_files_in_order_and_skip_empty_ones_case(dd_test* t)
{
	rt_test_case(t, should_read_recent_files_in_order_and_skip_empty_ones);
}

static void should_start_with_a_folder_and_document_that_exist_case(dd_test* t)
{
	rt_test_case(t, should_start_with_a_folder_and_document_that_exist);
}

static void should_save_projects_in_the_order_the_program_keeps_them_case(dd_test* t)
{
	rt_test_case(t, should_save_projects_in_the_order_the_program_keeps_them);
}

static void should_read_and_write_the_spell_check_modes_case(dd_test* t)
{
	rt_test_case(t, should_read_and_write_the_spell_check_modes);
}

static void should_write_the_crash_report_and_dependency_flags_alone_case(dd_test* t)
{
	rt_test_case(t, should_write_the_crash_report_and_dependency_flags_alone);
}

static void should_keep_a_list_newest_first_within_its_capacity_case(dd_test* t)
{
	rt_test_case(t, should_keep_a_list_newest_first_within_its_capacity);
}

static void should_keep_a_list_correct_while_its_arena_compacts_case(dd_test* t)
{
	rt_test_case(t, should_keep_a_list_correct_while_its_arena_compacts);
}

static void should_read_the_settings_the_cpp_program_wrote_case(dd_test* t)
{
	rt_test_case(t, should_read_the_settings_the_cpp_program_wrote);
}

static const dd_test_case cases[] = {
	{"should_clamp_value", should_clamp_value_case},
	{"should_save_and_load_every_setting", should_save_and_load_every_setting_case},
	{"should_read_recent_folders_as_the_program_replays_them", should_read_recent_folders_as_the_program_replays_them_case},
	{"should_read_recent_files_in_order_and_skip_empty_ones", should_read_recent_files_in_order_and_skip_empty_ones_case},
	{"should_start_with_a_folder_and_document_that_exist", should_start_with_a_folder_and_document_that_exist_case},
	{"should_save_projects_in_the_order_the_program_keeps_them", should_save_projects_in_the_order_the_program_keeps_them_case},
	{"should_read_and_write_the_spell_check_modes", should_read_and_write_the_spell_check_modes_case},
	{"should_write_the_crash_report_and_dependency_flags_alone", should_write_the_crash_report_and_dependency_flags_alone_case},
	{"should_keep_a_list_newest_first_within_its_capacity", should_keep_a_list_newest_first_within_its_capacity_case},
	{"should_keep_a_list_correct_while_its_arena_compacts", should_keep_a_list_correct_while_its_arena_compacts_case},
	{"should_read_the_settings_the_cpp_program_wrote", should_read_the_settings_the_cpp_program_wrote_case},
};

const dd_test_suite rt_settings_suite = {"settings", cases, sizeof cases / sizeof cases[0]};
