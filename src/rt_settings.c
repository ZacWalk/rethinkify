// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_settings.h"

#include "rt_path.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"

#include <stdio.h>
#include <string.h>

#define RT_KEY_BUFFER 64
#define RT_TEXT_LIST_SLACK (64 * 1024)

static void set_error(dd_error* error, const dd_status status, const char* text)
{
	if (error == NULL) return;
	error->status = status;
	size_t n = strlen(text);
	if (n >= sizeof error->text) n = sizeof error->text - 1;
	memcpy(error->text, text, n);
	error->text[n] = 0;
}

// ---- Lists and overrides ----------------------------------------------------------------------------------------------

static void list_clear(rt_text_list* list)
{
	dd_arena_free(&list->arena);
	dd_arena_init_growable(&list->arena, rt_alloc(), 4096);
	list->count = 0;
	list->stored = 0;
}

dd_status rt_text_list_init(rt_text_list* list, const size_t cap)
{
	if (cap > RT_RECENT_FILES) return DD_LIMIT;
	dd_arena_init_growable(&list->arena, rt_alloc(), 4096);
	list->count = 0;
	list->cap = cap;
	list->stored = 0;
	return DD_OK;
}

void rt_text_list_free(rt_text_list* list)
{
	dd_arena_free(&list->arena);
	list->count = 0;
	list->cap = 0;
	list->stored = 0;
}

// Copies the live entries and text into a fresh arena and frees the one they were in, so the dropped text goes. The text
// is copied before the old arena is freed, because it may lie in it.
static dd_status compact(rt_text_list* list, const dd_string text, dd_string* copy)
{
	dd_arena fresh;
	dd_arena_init_growable(&fresh, rt_alloc(), 4096);
	dd_string items[RT_RECENT_FILES];
	size_t stored = 0;
	for (size_t i = 0; i < list->count; ++i)
	{
		items[i] = dd_arena_string(&fresh, list->items[i]);
		if (items[i].p == NULL)
		{
			dd_arena_free(&fresh);
			return DD_NO_MEMORY;
		}
		stored += items[i].len + 1;
	}
	*copy = dd_arena_string(&fresh, text);
	if (copy->p == NULL)
	{
		dd_arena_free(&fresh);
		return DD_NO_MEMORY;
	}
	stored += text.len + 1;
	dd_arena_free(&list->arena);
	list->arena = fresh;
	list->stored = stored;
	memcpy(list->items, items, list->count * sizeof items[0]);
	return DD_OK;
}

static dd_status store(rt_text_list* list, const dd_string text, dd_string* copy)
{
	size_t live = 0;
	for (size_t i = 0; i < list->count; ++i) live += list->items[i].len + 1;
	if (list->stored > 4 * live + RT_TEXT_LIST_SLACK) return compact(list, text, copy);
	*copy = dd_arena_string(&list->arena, text);
	if (copy->p == NULL) return DD_NO_MEMORY;
	list->stored += text.len + 1;
	return DD_OK;
}

dd_status rt_text_list_push(rt_text_list* list, const dd_string text)
{
	if (list->cap == 0) return DD_OK;
	size_t found = list->count;
	for (size_t i = 0; i < list->count && found == list->count; ++i)
	{
		if (dd_string_eq(list->items[i], text)) found = i;
	}
	dd_string copy;
	const dd_status status = store(list, text, &copy);
	if (status != DD_OK) return status;

	// The entries before the equal one move down, which drops it; without one, the last entry is dropped when full.
	size_t shift = found;
	if (found == list->count)
	{
		shift = list->count < list->cap ? list->count : list->cap - 1;
		if (list->count < list->cap) ++list->count;
	}
	if (shift > 0) memmove(&list->items[1], &list->items[0], shift * sizeof list->items[0]);
	list->items[0] = copy;
	return DD_OK;
}

dd_status rt_text_list_append(rt_text_list* list, const dd_string text)
{
	if (list->count == list->cap) return DD_LIMIT;
	dd_string copy;
	const dd_status status = store(list, text, &copy);
	if (status != DD_OK) return status;
	list->items[list->count++] = copy;
	return DD_OK;
}

dd_string rt_text_list_get(const rt_text_list* list, const size_t index)
{
	return index < list->count ? list->items[index] : ld_string_make(NULL, 0);
}

dd_status rt_run_overrides_init(rt_run_overrides* runs)
{
	dd_arena_init_growable(&runs->arena, rt_alloc(), 4096);
	runs->count = 0;
	return DD_OK;
}

void rt_run_overrides_free(rt_run_overrides* runs)
{
	dd_arena_free(&runs->arena);
	runs->count = 0;
}

dd_status rt_run_overrides_set(rt_run_overrides* runs, const dd_string folder, const dd_string command)
{
	for (size_t i = 0; i < runs->count; ++i)
	{
		if (dd_string_eq(runs->items[i].folder, folder))
		{
			const dd_string copy = dd_arena_string(&runs->arena, command);
			if (copy.p == NULL) return DD_NO_MEMORY;
			runs->items[i].command = copy;
			return DD_OK;
		}
	}
	if (runs->count == RT_PROJECTS_MAX) return DD_LIMIT;
	const dd_string copy_folder = dd_arena_string(&runs->arena, folder);
	const dd_string copy_command = dd_arena_string(&runs->arena, command);
	if (copy_folder.p == NULL || copy_command.p == NULL) return DD_NO_MEMORY;
	runs->items[runs->count].folder = copy_folder;
	runs->items[runs->count].command = copy_command;
	++runs->count;
	return DD_OK;
}

dd_string rt_run_overrides_command(const rt_run_overrides* runs, const dd_string folder, bool* found)
{
	for (size_t i = 0; i < runs->count; ++i)
	{
		if (dd_string_eq(runs->items[i].folder, folder))
		{
			*found = true;
			return runs->items[i].command;
		}
	}
	*found = false;
	return ld_string_make(NULL, 0);
}

dd_status rt_session_init(rt_session* session)
{
	dd_status status = rt_text_list_init(&session->startup_folder, 1);
	if (status == DD_OK) status = rt_text_list_init(&session->startup_document, 1);
	if (status == DD_OK) status = rt_text_list_init(&session->recent_folders, RT_RECENT_FOLDERS);
	if (status == DD_OK) status = rt_text_list_init(&session->recent_documents, RT_RECENT_DOCUMENTS);
	if (status == DD_OK) status = rt_text_list_init(&session->recent_files, RT_RECENT_FILES);
	if (status == DD_OK) status = rt_text_list_init(&session->recent_commands, RT_RECENT_COMMANDS);
	if (status == DD_OK) status = rt_run_overrides_init(&session->runs);
	return status;
}

void rt_session_free(rt_session* session)
{
	rt_text_list_free(&session->startup_folder);
	rt_text_list_free(&session->startup_document);
	rt_text_list_free(&session->recent_folders);
	rt_text_list_free(&session->recent_documents);
	rt_text_list_free(&session->recent_files);
	rt_text_list_free(&session->recent_commands);
	rt_run_overrides_free(&session->runs);
}

// ---- The store --------------------------------------------------------------------------------------------------------

// The key "<prefix><number>", written into buf.
static const char* numbered(char* buf, const char* prefix, const size_t number)
{
	snprintf(buf, RT_KEY_BUFFER, "%s%zu", prefix, number);
	return buf;
}

// ---- Reading ----------------------------------------------------------------------------------------------------------

static bool read_text(const sys_settings* ini, const char* section, const char* name, uint8_t* storage,
                      const size_t cap, dd_string* value)
{
	size_t needed = 0;
	return sys_settings_get_text(ini, dd_string_cstr(section), dd_string_cstr(name), ld_slice_u8_make(storage, cap),
	                             value, &needed) == DD_OK;
}

static bool read_bool(const sys_settings* ini, const char* section, const char* name, const bool fallback)
{
	bool value = fallback;
	sys_settings_get_bool(ini, dd_string_cstr(section), dd_string_cstr(name), &value);
	return value;
}

static int32_t read_i32(const sys_settings* ini, const char* section, const char* name, const int32_t fallback)
{
	int32_t value = fallback;
	sys_settings_get_i32(ini, dd_string_cstr(section), dd_string_cstr(name), &value);
	return value;
}

static double read_f64(const sys_settings* ini, const char* section, const char* name, const double fallback)
{
	double value = fallback;
	sys_settings_get_f64(ini, dd_string_cstr(section), dd_string_cstr(name), &value);
	return value;
}

static double clamp_f64(const double v, const double lo, const double hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static int32_t clamp_i32(const int32_t v, const int32_t lo, const int32_t hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

// Whether text is word, compared as ASCII without case: the spell-check spellings are read that way.
static bool equal_folded(const dd_string text, const char* word)
{
	const size_t n = strlen(word);
	if (text.len != n) return false;
	for (size_t i = 0; i < n; ++i)
	{
		uint8_t c = text.p[i];
		if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
		if (c != (uint8_t)word[i]) return false;
	}
	return true;
}

static rt_spell_mode parse_spell_mode(const dd_string text)
{
	if (equal_folded(text, "1") || equal_folded(text, "on") || equal_folded(text, "enabled")) return RT_SPELL_ENABLED;
	if (equal_folded(text, "0") || equal_folded(text, "off") || equal_folded(text, "disabled"))
		return RT_SPELL_DISABLED;
	return RT_SPELL_AUTO;
}

static bool path_info(dd_string path, sys_file_info* info)
{
	dd_error se;
	return sys_path_info(path, info, &se) == DD_OK;
}

// The path a store holds under section and name, normalised into scratch. It is empty when the store holds none, or
// text that names no absolute path, which core::file_path::parse turns away. The text is read into storage.
static dd_status read_path(const sys_settings* ini, const char* section, const char* name, uint8_t* storage,
                           dd_arena* scratch, dd_string* out)
{
	*out = ld_string_make(NULL, 0);
	dd_string raw;
	if (!read_text(ini, section, name, storage, RT_PATH_MAX, &raw) || !rt_path_is_usable(raw)) return DD_OK;
	dd_string normal;
	const dd_status status = rt_path_normalize(raw, scratch, &normal);
	if (status != DD_OK) return status;
	if (rt_path_is_absolute(normal)) *out = normal;
	return DD_OK;
}

// A folder and the document it opened, as the program keeps them side by side.
typedef struct recent_pair
{
	dd_string folder;
	dd_string document;
} recent_pair;

// The program's remember_root_folder: an entry with no folder is dropped; an equal folder is taken out, and its document
// kept when the new one is none; the entry goes to the front, and the list holds RT_RECENT_FOLDERS at most.
static void remember_recent(recent_pair* list, size_t* count, recent_pair entry)
{
	if (entry.folder.len == 0) return;
	for (size_t i = 0; i < *count; ++i)
	{
		if (rt_path_compare(list[i].folder, entry.folder) != 0) continue;
		if (entry.document.len == 0) entry.document = list[i].document;
		memmove(&list[i], &list[i + 1], (*count - i - 1) * sizeof list[0]);
		--*count;
		break;
	}
	const size_t keep = *count < RT_RECENT_FOLDERS ? *count : RT_RECENT_FOLDERS - 1;
	memmove(&list[1], &list[0], keep * sizeof list[0]);
	list[0] = entry;
	*count = keep + 1;
}

static dd_status load_session(const sys_settings* ini, rt_session* ses, uint8_t* storage, uint8_t* text,
                              dd_arena* scratch)
{
	list_clear(&ses->startup_folder);
	list_clear(&ses->startup_document);
	list_clear(&ses->recent_folders);
	list_clear(&ses->recent_documents);
	list_clear(&ses->recent_files);
	rt_run_overrides_free(&ses->runs);
	rt_run_overrides_init(&ses->runs);

	// The startup folder and document are kept only while they exist, as the program starts with them.
	dd_string folder = ld_string_make(NULL, 0);
	dd_string document = ld_string_make(NULL, 0);
	dd_status status = read_path(ini, "Recent", "Folder", storage, scratch, &folder);
	if (status == DD_OK) status = read_path(ini, "Recent", "Document", storage, scratch, &document);
	if (status != DD_OK) return status;
	sys_file_info info;
	if (folder.len != 0 && path_info(folder, &info) && info.kind == SYS_KIND_DIRECTORY)
		status = rt_text_list_append(&ses->startup_folder, folder);
	if (status == DD_OK && document.len != 0 && path_info(document, &info))
		status = rt_text_list_append(&ses->startup_document, document);

	// The folders with the documents they opened, read in saved order and replayed oldest first, so the newest is first.
	recent_pair entries[RT_RECENT_FOLDERS];
	for (size_t i = 0; i < RT_RECENT_FOLDERS && status == DD_OK; ++i)
	{
		char folder_key[RT_KEY_BUFFER];
		char document_key[RT_KEY_BUFFER];
		status = read_path(ini, "RecentFolders", numbered(folder_key, "Folder", i + 1), storage, scratch,
		                   &entries[i].folder);
		if (status == DD_OK)
			status = read_path(ini, "RecentFolders", numbered(document_key, "Document", i + 1), storage, scratch,
			                   &entries[i].document);
	}
	recent_pair recent[RT_RECENT_FOLDERS];
	size_t recent_count = 0;
	for (size_t i = RT_RECENT_FOLDERS; i > 0 && status == DD_OK; --i)
		remember_recent(recent, &recent_count, entries[i - 1]);
	for (size_t i = 0; i < recent_count && status == DD_OK; ++i)
	{
		status = rt_text_list_append(&ses->recent_folders, recent[i].folder);
		if (status == DD_OK) status = rt_text_list_append(&ses->recent_documents, recent[i].document);
	}

	// Quick open's recent files: the saved ones that name a file, in order.
	for (size_t i = 0; i < RT_RECENT_FILES_SAVED && status == DD_OK; ++i)
	{
		char key[RT_KEY_BUFFER];
		dd_string file;
		const dd_arena_mark mark = dd_arena_save(scratch);
		status = read_path(ini, "RecentFiles", numbered(key, "File", i + 1), storage, scratch, &file);
		if (status == DD_OK && file.len != 0) status = rt_text_list_append(&ses->recent_files, file);
		dd_arena_restore(scratch, mark);
	}

	// A project's folder and command are both raw text, as the program reads them: each needs a name and a value.
	const int32_t projects = clamp_i32(read_i32(ini, "Projects", "Count", 0), 0, RT_PROJECTS_MAX);
	for (int32_t i = 1; i <= projects && status == DD_OK; ++i)
	{
		char folder_key[RT_KEY_BUFFER];
		char run_key[RT_KEY_BUFFER];
		dd_string project;
		dd_string command;
		const bool has_folder = read_text(ini, "Projects", numbered(folder_key, "Folder", (size_t)i), storage,
		                                  RT_PATH_MAX, &project);
		const bool has_run = read_text(ini, "Projects", numbered(run_key, "Run", (size_t)i), text, RT_PATH_MAX,
		                               &command);
		if (has_folder && has_run && project.len != 0 && command.len != 0)
			status = rt_run_overrides_set(&ses->runs, project, command);
	}
	return status;
}

dd_status rt_settings_load(const sys_settings* ini, rt_settings* s, rt_session* ses, dd_error* error)
{
	s->text_size = clamp_i32(read_i32(ini, "Font", "TextSize", RT_FONT_TEXT_DEFAULT), RT_FONT_MIN, RT_FONT_MAX);
	s->list_size = clamp_i32(read_i32(ini, "Font", "ListSize", RT_FONT_LIST_DEFAULT), RT_FONT_MIN, RT_FONT_MAX);
	s->panel_ratio = clamp_f64(read_f64(ini, "Splitter", "PanelRatio", 0.2), 0.05, 0.95);
	s->review_ratio = clamp_f64(read_f64(ini, "Splitter", "ReviewRatio", 0.28), 0.05, 0.95);
	s->diff_ratio = clamp_f64(read_f64(ini, "Splitter", "DiffRatio", 0.5), 0.1, 0.9);
	s->inline_diff = true;
	const bool has_layout = sys_settings_get_bool(ini, dd_string_cstr("View"), dd_string_cstr("InlineDiff"),
	                                              &s->inline_diff);
	s->diff_markers = read_bool(ini, "View", "DiffMarkers", !has_layout);
	s->projects_expanded = read_bool(ini, "View", "ProjectsExpanded", true);
	s->send_crash_reports = read_bool(ini, "Help", "SendCrashReports", true);
	s->word_wrap = read_bool(ini, "View", "WordWrap", true);
	s->navigate = read_bool(ini, "View", "Navigate", true);
	char spell[64];
	dd_string spell_text = ld_string_make(NULL, 0);
	s->spell_check = read_text(ini, "View", "SpellCheck", (uint8_t*)spell, sizeof spell, &spell_text)
	                     ? parse_spell_mode(spell_text)
	                     : RT_SPELL_AUTO;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	uint8_t* storage = dd_arena_alloc_uninit(&scratch, RT_PATH_MAX, 1);
	uint8_t* text = dd_arena_alloc_uninit(&scratch, RT_PATH_MAX, 1);
	dd_status status = storage != NULL && text != NULL ? DD_OK : DD_NO_MEMORY;
	if (status == DD_OK) status = load_session(ini, ses, storage, text, &scratch);
	dd_arena_free(&scratch);
	if (status != DD_OK)
		set_error(error, status, "rethinkify.ini could not be read: the settings do not fit in memory.");
	return status;
}

// ---- Writing ----------------------------------------------------------------------------------------------------------

static void note(bool* ok, const bool wrote)
{
	if (!wrote) *ok = false;
}

static dd_string text_or_none(const rt_text_list* list, const size_t index)
{
	return rt_text_list_get(list, index);
}

// Bytewise, as the program's ordered map compares its folder keys.
static int32_t compare_bytes(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int32_t c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	if (c != 0) return c;
	return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

dd_status rt_settings_save(sys_settings* ini, const rt_settings* s, const rt_session* ses, dd_error* error)
{
	bool ok = true;
	note(&ok, sys_settings_set_i32(ini, dd_string_cstr("Font"), dd_string_cstr("TextSize"), s->text_size));
	note(&ok, sys_settings_set_i32(ini, dd_string_cstr("Font"), dd_string_cstr("ListSize"), s->list_size));
	note(&ok, sys_settings_set_f64(ini, dd_string_cstr("Splitter"), dd_string_cstr("PanelRatio"), s->panel_ratio));
	note(&ok, sys_settings_set_f64(ini, dd_string_cstr("Splitter"), dd_string_cstr("ReviewRatio"), s->review_ratio));
	note(&ok, sys_settings_set_f64(ini, dd_string_cstr("Splitter"), dd_string_cstr("DiffRatio"), s->diff_ratio));
	note(&ok, sys_settings_set_bool(ini, dd_string_cstr("View"), dd_string_cstr("InlineDiff"), s->inline_diff));
	note(&ok, sys_settings_set_bool(ini, dd_string_cstr("View"), dd_string_cstr("DiffMarkers"), s->diff_markers));
	note(&ok,
	     sys_settings_set_bool(ini, dd_string_cstr("View"), dd_string_cstr("ProjectsExpanded"), s->projects_expanded));
	note(&ok, rt_settings_save_send_crash_reports(ini, s->send_crash_reports));

	// The projects in the order the program's map holds them, by folder, with at most RT_PROJECTS_MAX.
	const size_t runs = ses->runs.count < RT_PROJECTS_MAX ? ses->runs.count : RT_PROJECTS_MAX;
	size_t order[RT_PROJECTS_MAX];
	for (size_t i = 0; i < runs; ++i)
	{
		size_t j = i;
		while (j > 0 && compare_bytes(ses->runs.items[order[j - 1]].folder, ses->runs.items[i].folder) > 0)
		{
			order[j] = order[j - 1];
			--j;
		}
		order[j] = i;
	}
	for (size_t i = 0; i < runs; ++i)
	{
		char folder_key[RT_KEY_BUFFER];
		char run_key[RT_KEY_BUFFER];
		const rt_run_override* run = &ses->runs.items[order[i]];
		note(&ok, sys_settings_set_text(ini, dd_string_cstr("Projects"),
		                                dd_string_cstr(numbered(folder_key, "Folder", i + 1)), run->folder));
		note(&ok, sys_settings_set_text(ini, dd_string_cstr("Projects"),
		                                dd_string_cstr(numbered(run_key, "Run", i + 1)), run->command));
	}
	note(&ok, sys_settings_set_i32(ini, dd_string_cstr("Projects"), dd_string_cstr("Count"), (int32_t)runs));

	note(&ok, sys_settings_set_bool(ini, dd_string_cstr("View"), dd_string_cstr("WordWrap"), s->word_wrap));
	note(&ok, sys_settings_set_bool(ini, dd_string_cstr("View"), dd_string_cstr("Navigate"), s->navigate));
	note(&ok, rt_settings_save_spell_check(ini, s->spell_check));

	const dd_string startup_folder = text_or_none(&ses->startup_folder, 0);
	if (startup_folder.len != 0)
		note(&ok, sys_settings_set_text(ini, dd_string_cstr("Recent"), dd_string_cstr("Folder"), startup_folder));
	const dd_string startup_document = text_or_none(&ses->startup_document, 0);
	note(&ok, sys_settings_set_text(ini, dd_string_cstr("Recent"), dd_string_cstr("Document"), startup_document));

	for (size_t i = 0; i < RT_RECENT_FOLDERS; ++i)
	{
		char folder_key[RT_KEY_BUFFER];
		char document_key[RT_KEY_BUFFER];
		note(&ok, sys_settings_set_text(ini, dd_string_cstr("RecentFolders"),
		                                dd_string_cstr(numbered(folder_key, "Folder", i + 1)),
		                                text_or_none(&ses->recent_folders, i)));
		note(&ok, sys_settings_set_text(ini, dd_string_cstr("RecentFolders"),
		                                dd_string_cstr(numbered(document_key, "Document", i + 1)),
		                                text_or_none(&ses->recent_documents, i)));
	}
	for (size_t i = 0; i < RT_RECENT_FILES_SAVED; ++i)
	{
		char key[RT_KEY_BUFFER];
		note(&ok,
		     sys_settings_set_text(ini, dd_string_cstr("RecentFiles"), dd_string_cstr(numbered(key, "File", i + 1)),
		                           text_or_none(&ses->recent_files, i)));
	}

	if (ok) return DD_OK;
	set_error(error, DD_IO, "rethinkify.ini could not be written.");
	return DD_IO;
}

bool rt_settings_save_spell_check(sys_settings* ini, const rt_spell_mode mode)
{
	const char* text = mode == RT_SPELL_ENABLED ? "1" : mode == RT_SPELL_DISABLED ? "0" : "auto";
	return sys_settings_set_text(ini, dd_string_cstr("View"), dd_string_cstr("SpellCheck"), dd_string_cstr(text));
}

bool rt_settings_save_send_crash_reports(sys_settings* ini, const bool on)
{
	return sys_settings_set_bool(ini, dd_string_cstr("Help"), dd_string_cstr("SendCrashReports"), on);
}

bool rt_settings_read_update_check(const sys_settings* ini, const dd_slice_u8 storage, uint32_t* day,
                                   dd_string* version)
{
	dd_string text = ld_string_make(NULL, 0);
	if (!read_text(ini, "Help", "LastUpdateCheck", storage.p, storage.len, &text)) return false;
	uint64_t value = 0;
	size_t i = 0;
	for (; i < text.len && text.p[i] >= '0' && text.p[i] <= '9'; ++i)
	{
		value = value * 10 + (uint64_t)(text.p[i] - '0');
		if (value > UINT32_MAX) return false;
	}
	if (i == 0 || (i < text.len && text.p[i] != ' ')) return false;
	*day = (uint32_t)value;
	*version = i < text.len ? ld_string_make(text.p + i + 1, text.len - i - 1) : ld_string_make(NULL, 0);
	return true;
}

bool rt_settings_save_update_check(sys_settings* ini, const uint32_t day, const dd_string version)
{
	char text[RT_KEY_BUFFER];
	const int32_t n = version.len == 0 ? snprintf(text, sizeof text, "%u", (unsigned)day)
	                                   : snprintf(text, sizeof text, "%u %.*s", (unsigned)day, (int)version.len,
	                                              (const char*)version.p);
	if (n < 0 || (size_t)n >= sizeof text) return false;
	return sys_settings_set_text(ini, dd_string_cstr("Help"), dd_string_cstr("LastUpdateCheck"), dd_string_cstr(text));
}
