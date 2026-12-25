// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what Rethinkify keeps between runs, in rethinkify.ini beside the program: the options the Settings menu sets
// and the recent lists. The section and key names are the ones the C++ program writes, and a value written by either
// program reads back in the other. The crash guard and window placement share that file in libdesktop's own sections;
// how they are placed there is open question 3.

#ifndef RT_SETTINGS_H
#define RT_SETTINGS_H

#include "rt_base.h"

#include "libdesktop/sys/settings.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The settings the program keeps, with the defaults a missing key gives. Values outside their range are clamped on load.
typedef enum rt_spell_mode
{
	RT_SPELL_AUTO = 0, // View/SpellCheck: "1", "on" or "enabled" is on, "0", "off" or "disabled" is off, else auto
	RT_SPELL_DISABLED,
	RT_SPELL_ENABLED,
} rt_spell_mode;

typedef struct rt_settings
{
	int32_t text_size;              // Font/TextSize, RT_FONT_TEXT_DEFAULT, 8..72
	int32_t list_size;              // Font/ListSize, RT_FONT_LIST_DEFAULT, 8..72
	double panel_ratio;             // Splitter/PanelRatio, 0.2, 0.05..0.95: the sidebar's share when it is shown
	double review_ratio;            // Splitter/ReviewRatio, 0.28, 0.05..0.95: the same for the Review queue
	double diff_ratio;              // Splitter/DiffRatio: the baseline's share of the split diff
	bool inline_diff;               // View/InlineDiff: removed lines above added lines
	bool diff_markers;              // View/DiffMarkers: keep the source view in Navigate
	bool sidebar_overview;          // View/SidebarOverview, true
	bool projects_expanded;         // View/ProjectsExpanded, true
	bool check_dependencies_online; // Review/CheckDependenciesOnline, false
	bool send_crash_reports;        // Help/SendCrashReports, true
	bool word_wrap;                 // View/WordWrap, true
	bool navigate;                  // View/Navigate, true: a document starts in Navigate rather than Edit
	rt_spell_mode spell_check;      // View/SpellCheck, auto
} rt_settings;

// A list of UTF-8 strings, most recent first, each copied into the list's own growable arena. The capacity is fixed when
// the list is set up; a push beyond it drops the last entry. A string the list answers is valid until the next push or
// the list's end: a push compacts the arena when it holds mostly dropped text, and the strings move with it.
typedef struct rt_text_list
{
	dd_arena arena;
	dd_string items[RT_RECENT_FILES];
	size_t count;
	size_t cap;
	size_t stored; // the bytes copied into the arena since it was made or last compacted
} rt_text_list;

// A project's own run command, by the project's folder: the Projects section's FolderN and RunN.
typedef struct rt_run_override
{
	dd_string folder;
	dd_string command;
} rt_run_override;

typedef struct rt_run_overrides
{
	dd_arena arena;
	rt_run_override items[RT_PROJECTS_MAX];
	size_t count;
} rt_run_overrides;

// What the session keeps. Recent/Folder and Recent/Document are the startup folder and document; the lists are the
// RecentFolders, RecentFiles and recent commands. The commands list is kept in memory and not written.
typedef struct rt_session
{
	rt_text_list startup_folder;   // cap 1
	rt_text_list startup_document; // cap 1
	rt_text_list recent_folders;   // cap RT_RECENT_FOLDERS: RecentFolders/Folder1..8
	rt_text_list recent_documents; // cap RT_RECENT_DOCUMENTS: RecentFolders/Document1..8
	rt_text_list recent_files;     // cap RT_RECENT_FILES; RT_RECENT_FILES_SAVED are written: RecentFiles/File1..20
	rt_text_list recent_commands;  // cap RT_RECENT_COMMANDS; in memory only
	rt_run_overrides runs;         // Projects/Count and its Folder and Run entries
} rt_session;

dd_status rt_session_init(rt_session* session);
void rt_session_free(rt_session* session);

dd_status rt_text_list_init(rt_text_list* list, size_t cap);
void rt_text_list_free(rt_text_list* list);
// Moves text to the front, dropping any equal entry (byte for byte; a path is normalised by the caller first) and the last
// one when the list is full. Text is copied.
dd_status rt_text_list_push(rt_text_list* list, dd_string text);
// Adds text at the end, for a list read in its saved order. An empty text is kept, so that lists which hold a folder and
// its document side by side stay aligned. DD_LIMIT when the list is full.
dd_status rt_text_list_append(rt_text_list* list, dd_string text);
dd_string rt_text_list_get(const rt_text_list* list, size_t index);

dd_status rt_run_overrides_init(rt_run_overrides* runs);
void rt_run_overrides_free(rt_run_overrides* runs);
// The command of folder replaced by command, or folder added with it. DD_LIMIT beyond RT_PROJECTS_MAX entries.
dd_status rt_run_overrides_set(rt_run_overrides* runs, dd_string folder, dd_string command);
// The command of folder, when the project has its own: *found is false otherwise.
dd_string rt_run_overrides_command(const rt_run_overrides* runs, dd_string folder, bool* found);

// The section and key of each setting and list entry, spelled as rethinkify.ini spells them.
typedef enum rt_key
{
	RT_KEY_TEXT_SIZE = 0,
	RT_KEY_LIST_SIZE,
	RT_KEY_PANEL_RATIO,
	RT_KEY_REVIEW_RATIO,
	RT_KEY_SIDEBAR_OVERVIEW,
	RT_KEY_PROJECTS_EXPANDED,
	RT_KEY_CHECK_DEPENDENCIES_ONLINE,
	RT_KEY_SEND_CRASH_REPORTS,
	RT_KEY_PROJECTS_COUNT,
	RT_KEY_WORD_WRAP,
	RT_KEY_NAVIGATE,
	RT_KEY_SPELL_CHECK,
	RT_KEY_STARTUP_FOLDER,
	RT_KEY_STARTUP_DOCUMENT,
} rt_key;

// Loads every setting and list the store holds into settings and session. A missing or unreadable value takes its default,
// and an out-of-range one is clamped. Paths are normalised, and a path that is not absolute is taken as none. Projects are
// read into session->runs.
dd_status rt_settings_load(const sys_settings* ini, rt_settings* settings, rt_session* session, dd_error* error);

// Writes every setting, recent list and project run, clearing the previous document when none is open.
dd_status rt_settings_save(sys_settings* ini, const rt_settings* settings, const rt_session* session, dd_error* error);

// Writes View/SpellCheck alone. The spell-check menu writes it as it changes.
bool rt_settings_save_spell_check(sys_settings* ini, rt_spell_mode mode);

// Writes Help/SendCrashReports alone. The Help menu writes it as it changes.
bool rt_settings_save_send_crash_reports(sys_settings* ini, bool on);

// Writes Review/CheckDependenciesOnline alone. The Review menu writes it as it changes.
bool rt_settings_save_check_dependencies_online(sys_settings* ini, bool on);

#endif
