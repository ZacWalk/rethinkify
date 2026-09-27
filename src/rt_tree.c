// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_tree.h"

#include "libdesktop/platform/clipboard.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/buffer.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_disk.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_main.h"
#include "rt_menu.h"
#include "rt_palette.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_sidebar.h"
#include "rt_ui.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include <stdlib.h>
#include <string.h>

enum
{
	TREE_NAME_MAX = 255,
	TREE_UNIQUE_MAX = 10000,
	TREE_BADGE = 96, // the most of a badge's bytes beside a branch's name
};

// The listing the rows are built from: its block, its records, and their number.
typedef struct listing
{
	const dd_block* block;
	const rt_workspace_file* recs;
	size_t count;
} listing;

// The tree's arenas are set up on first use: the state is zero until the window starts.
static rt_tree_state* tree(void)
{
	rt_tree_state* t = &rt_state()->tree;
	if (!t->ready)
	{
		dd_arena_init_growable(&t->text, rt_alloc(), 4096);
		dd_arena_init_growable(&t->build, rt_alloc(), 64 * 1024);
		t->build_mark = dd_arena_save(&t->build);
		dd_arena_init_growable(&t->call, rt_alloc(), 4096);
		t->call_mark = dd_arena_save(&t->call);
		t->ready = true;
	}
	return t;
}

// What a call returned is given back: the call arena restarts at its mark.
static void reset_call(rt_tree_state* t)
{
	dd_arena_restore(&t->call, t->call_mark);
}

static bool equal_bytes(dd_string a, dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

static dd_string leaf_of(dd_string rel)
{
	if (rel.len == 0) return rel;
	size_t at = rel.len;
	while (at > 0 && rel.p[at - 1] != '/') --at;
	return dd_string_make(rel.p + at, rel.len - at);
}

// The key of a path in the rows: its hash, which a rebuild keeps. Never zero, which is none.
static uint64_t key_of(dd_string rel)
{
	const uint64_t key = rt_path_key(rel);
	return key != 0 ? key : 1;
}

// Whether path is folder or below it, by rt_path_compare. rest is what lies below folder, without its separator.
static bool is_under(dd_string folder, dd_string path, dd_string* rest)
{
	if (folder.len == 0)
	{
		if (rest != NULL) *rest = path;
		return true;
	}
	if (path.len < folder.len || rt_path_compare(dd_string_make(path.p, folder.len), folder) != 0) return false;
	if (rest != NULL) *rest = dd_string_make(NULL, 0);
	if (path.len == folder.len) return true;
	size_t at = folder.len;
	if (!rt_path_is_separator(folder.p[folder.len - 1]))
	{
		if (!rt_path_is_separator(path.p[at])) return false;
		++at;
	}
	if (rest != NULL) *rest = dd_string_make(path.p + at, path.len - at);
	return true;
}

// The path of an absolute path under root, relative to it with '/' between parts, in arena. False when it is not under root,
// or is root itself.
static bool relative_of(dd_string root, dd_string path, dd_arena* arena, dd_string* out)
{
	dd_string rest;
	if (!is_under(root, path, &rest) || rest.len == 0) return false;
	uint8_t* copy = dd_arena_alloc(arena, rest.len, 1);
	if (copy == NULL) return false;
	for (size_t i = 0; i < rest.len; ++i) copy[i] = rt_path_is_separator(rest.p[i]) ? (uint8_t)'/' : rest.p[i];
	*out = dd_string_make(copy, rest.len);
	return true;
}

// The absolute path of a relative one under root: each part joined to root in turn, in arena.
static bool absolute_of(dd_string root, dd_string rel, dd_arena* arena, dd_string* out)
{
	dd_string current = root;
	size_t start = 0;
	while (start <= rel.len)
	{
		size_t end = start;
		while (end < rel.len && rel.p[end] != '/') ++end;
		if (end > start && rt_path_join(arena, current, dd_string_make(rel.p + start, end - start), &current) != DD_OK)
			return false;
		start = end + 1;
	}
	*out = current;
	return true;
}

// The relative path of a folder and a name, in arena.
static bool join_rel(dd_arena* arena, dd_string folder, dd_string name, dd_string* out)
{
	const size_t sep = folder.len != 0 ? 1 : 0;
	size_t length;
	if (!dd_add_size(folder.len, sep, &length) || !dd_add_size(length, name.len, &length)) return false;
	uint8_t* joined = dd_arena_alloc(arena, length, 1);
	if (joined == NULL) return false;
	if (folder.len != 0) memcpy(joined, folder.p, folder.len);
	if (sep != 0) joined[folder.len] = '/';
	if (name.len != 0) memcpy(joined + folder.len + sep, name.p, name.len);
	*out = dd_string_make(joined, length);
	return true;
}

// Copies text into the text arena, so that it outlives the call.
static dd_string keep_text(rt_tree_state* t, dd_string text)
{
	uint8_t* kept = dd_arena_alloc(&t->text, text.len > 0 ? text.len : 1, 1);
	if (kept == NULL) return dd_string_make(NULL, 0);
	if (text.len != 0) memcpy(kept, text.p, text.len);
	return dd_string_make(kept, text.len);
}

// Says a message in the status bar: a, b and c, in the call arena.
static void say(rt_tree_state* t, dd_string a, dd_string b, dd_string c)
{
	const size_t len = a.len + b.len + c.len;
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(&t->call, len > 0 ? len : 1));
	ld_string_buf_add(&out, a);
	ld_string_buf_add(&out, b);
	ld_string_buf_add(&out, c);
	rt_flow_message(ld_string_buf_text(&out));
}

static listing listing_now(void)
{
	listing l = {rt_workspace_files(), NULL, 0};
	if (l.block != NULL) l.recs = rt_workspace_files_in(l.block, &l.count);
	return l;
}

static dd_string rec_path(const listing* l, size_t i)
{
	return dd_block_string(l->block, l->recs[i].path);
}

static dd_string rec_name(const listing* l, size_t i)
{
	return dd_block_string(l->block, l->recs[i].name);
}

static bool is_open(const rt_tree_state* t, uint64_t key)
{
	for (size_t i = 0; i < t->expanded_count; ++i)
		if (t->expanded[i] == key) return true;
	return false;
}

// Shows the folder of key open or shut.
static void set_open(rt_tree_state* t, uint64_t key, bool open)
{
	const dd_string root = rt_flow_root();
	if (root.len != 0 && key == key_of(root))
	{
		t->collapsed_root = open ? 0 : key;
		return;
	}
	for (size_t i = 0; i < t->expanded_count; ++i)
		if (t->expanded[i] == key)
		{
			if (!open) t->expanded[i] = t->expanded[--t->expanded_count];
			return;
		}
	if (!open) return;
	if (t->expanded_count == t->expanded_cap)
	{
		const size_t cap = t->expanded_cap != 0 ? t->expanded_cap * 2 : 32;
		uint64_t* grown = dd_arena_alloc(&t->text, cap * sizeof *grown, _Alignof(uint64_t));
		if (grown == NULL) return;
		if (t->expanded_count != 0) memcpy(grown, t->expanded, t->expanded_count * sizeof *grown);
		t->expanded = grown;
		t->expanded_cap = cap;
	}
	t->expanded[t->expanded_count++] = key;
}

// The first entry identifies the workspace. A dot records a collapsed project root, which otherwise starts open.
dd_status rt_tree_save_layout(sys_settings* ini)
{
	const listing l = listing_now();
	const dd_string root = rt_flow_root();
	if (root.len == 0 || l.block == NULL) return DD_OK;
	rt_tree_state* t = tree();
	dd_arena_mark mark = dd_arena_save(&t->call);
	dd_string* paths = dd_arena_array(&t->call, t->expanded_count + 2, sizeof *paths, _Alignof(dd_string));
	if (paths == NULL) return DD_NO_MEMORY;
	size_t n = 0;
	paths[n++] = root;
	if (t->collapsed_root == key_of(root)) paths[n++] = dd_string_cstr(".");
	for (size_t i = 0; i < l.count && n < t->expanded_count + 2; ++i)
	{
		if ((l.recs[i].flags & RT_WORKSPACE_ENTRY_FOLDER) == 0) continue;
		const dd_string rel = rec_path(&l, i);
		if (is_open(t, key_of(rel))) paths[n++] = rel;
	}
	const bool ok = sys_settings_set_list(ini, dd_string_cstr("View"), dd_string_cstr("ExpandedFolders"),
	                                      (dd_view_string){paths, n});
	dd_arena_restore(&t->call, mark);
	return ok ? DD_OK : DD_IO;
}

dd_status rt_tree_restore_layout(const sys_settings* ini, dd_string root)
{
	rt_disk_state* disk = &rt_state()->disk;
	dd_view_string paths = {0};
	const dd_status status = sys_settings_get_list(ini, dd_string_cstr("View"), dd_string_cstr("ExpandedFolders"),
	                                               &disk->expanded_text, &paths);
	if (status == DD_NOT_FOUND) return DD_OK;
	if (status != DD_OK) return status;
	if (paths.len == 0 || rt_path_compare(root, paths.p[0]) != 0) return DD_OK;
	rt_tree_state* t = tree();
	// Seed lazy descent before the first listing rather than requesting a new listing for each folder.
	disk->expanded = dd_arena_array(&disk->expanded_text, paths.len, sizeof *disk->expanded, _Alignof(dd_string));
	if (disk->expanded == NULL) return DD_NO_MEMORY;
	disk->expanded_cap = paths.len;
	for (size_t i = 1; i < paths.len; ++i)
	{
		const dd_string rel = paths.p[i];
		if (dd_string_eq(rel, dd_string_cstr("."))) t->collapsed_root = key_of(root);
		else if (rel.len != 0)
		{
			set_open(t, key_of(rel), true);
			disk->expanded[disk->expanded_count++] = rel;
		}
	}
	return DD_OK;
}

static size_t find_row(const rt_tree_state* t, uint64_t key)
{
	if (key == 0) return SIZE_MAX;
	for (size_t i = 0; i < t->row_count; ++i)
		if (t->rows[i].key == key) return i;
	return SIZE_MAX;
}

typedef struct project_folder
{
	dd_string rel;
	uint32_t number;
} project_folder;

static int project_folder_order(const void* a, const void* b)
{
	return rt_path_compare(((const project_folder*)a)->rel, ((const project_folder*)b)->rel);
}

static uint32_t project_number(const project_folder* folders, size_t count, dd_string rel)
{
	if (count == 0) return 0;
	const project_folder key = {rel, 0};
	const project_folder* match = bsearch(&key, folders, count, sizeof *folders, project_folder_order);
	return match != NULL ? match->number : 0;
}

dd_status rt_tree_populate(void)
{
	rt_tree_state* t = tree();
	dd_arena_restore(&t->build, t->build_mark);
	t->rows = NULL;
	t->row_count = 0;
	t->projects = rt_state()->projects.block;
	const listing l = listing_now();
	const dd_string root = rt_flow_root();
	const size_t project_count = root.len != 0 ? rt_projects_count() : 0;
	if (l.count == 0 && project_count == 0) return DD_OK;

	project_folder* folders = project_count != 0
	                              ? dd_arena_array(&t->build, project_count, sizeof *folders, _Alignof(project_folder))
	                              : NULL;
	if (project_count != 0 && folders == NULL) return DD_NO_MEMORY;
	size_t folder_count = 0;
	uint32_t root_project = 0;
	for (size_t i = 0; i < project_count; ++i)
	{
		rt_project p;
		dd_string rel;
		if (!rt_projects_block_at(t->projects, i, &p) || !is_under(root, p.folder, &rel)) continue;
		if (rel.len == 0) root_project = (uint32_t)(i + 1);
		else folders[folder_count++] = (project_folder){rel, (uint32_t)(i + 1)};
	}
	if (folder_count > 1) qsort(folders, folder_count, sizeof *folders, project_folder_order);
	if (l.count == 0 && root_project == 0) return DD_OK;

	const size_t room = l.count + (root_project != 0 ? 1u : 0u);
	uint32_t* depth = dd_arena_array(&t->build, room, sizeof *depth, _Alignof(uint32_t));
	uint32_t* ends = dd_arena_array(&t->build, room, sizeof *ends, _Alignof(uint32_t));
	rt_tree_row* rows = dd_arena_array(&t->build, room, sizeof *rows, _Alignof(rt_tree_row));
	if (depth == NULL || ends == NULL || rows == NULL) return DD_NO_MEMORY;

	// The depth of each entry
	size_t open = 0;
	for (size_t i = 0; i < l.count; ++i)
	{
		while (open > 0 && ends[open - 1] < i) --open;
		depth[i] = (uint32_t)open;
		const rt_workspace_file* rec = &l.recs[i];
		const bool folder = (rec->flags & RT_WORKSPACE_ENTRY_FOLDER) != 0;
		if (folder && rec->below > 0) ends[open++] = (uint32_t)(i + rec->below);
	}

	size_t n = 0;
	if (root_project != 0)
	{
		const uint64_t key = key_of(root);
		const bool expanded = t->collapsed_root != key;
		const uint32_t flags = RT_TREE_ROW_FOLDER | RT_TREE_ROW_ROOT | (expanded ? RT_TREE_ROW_EXPANDED : 0u);
		rows[n++] = (rt_tree_row){key, UINT32_MAX, 0, flags, root_project};
		if (!expanded)
		{
			t->rows = rows;
			t->row_count = n;
			return DD_OK;
		}
	}
	for (size_t i = 0; i < l.count; ++i)
	{
		const rt_workspace_file* rec = &l.recs[i];
		const bool folder = (rec->flags & RT_WORKSPACE_ENTRY_FOLDER) != 0;
		const uint64_t key = key_of(rec_path(&l, i));
		const bool open_folder = folder && is_open(t, key);
		uint32_t flags = 0;
		if (folder) flags |= RT_TREE_ROW_FOLDER;
		if (folder && (rec->flags & RT_WORKSPACE_ENTRY_LAZY) != 0) flags |= RT_TREE_ROW_LAZY;
		if (open_folder) flags |= RT_TREE_ROW_EXPANDED;
		const uint32_t project = folder ? project_number(folders, folder_count, rec_path(&l, i)) : 0;
		rows[n++] = (rt_tree_row){key, (uint32_t)i, depth[i] + (root_project != 0 ? 1u : 0u), flags, project};
		// A folder shut hides the entries after it that it holds
		if (folder && !open_folder) i += rec->below;
	}
	t->rows = rows;
	t->row_count = n;
	return DD_OK;
}

size_t rt_tree_row_count(void)
{
	return tree()->row_count;
}

bool rt_tree_row_at(size_t index, rt_tree_row_view* out)
{
	const rt_tree_state* t = tree();
	if (index >= t->row_count) return false;
	const listing l = listing_now();
	const rt_tree_row* row = &t->rows[index];
	const bool root = (row->flags & RT_TREE_ROW_ROOT) != 0;
	rt_project project;
	if (root && (t->projects != rt_state()->projects.block ||
	             !rt_projects_block_at(t->projects, (size_t)row->project - 1, &project)))
		return false;
	if (!root && row->entry >= l.count) return false;
	out->key = row->key;
	out->path = root ? (dd_string){0} : rec_path(&l, row->entry);
	out->name = root ? project.name : rec_name(&l, row->entry);
	out->depth = row->depth;
	out->folder = (row->flags & RT_TREE_ROW_FOLDER) != 0;
	out->lazy = (row->flags & RT_TREE_ROW_LAZY) != 0;
	out->expanded = (row->flags & RT_TREE_ROW_EXPANDED) != 0;
	return true;
}

bool rt_tree_project_of(uint64_t key, size_t* index)
{
	const rt_tree_state* t = tree();
	const size_t row = find_row(t, key);
	if (row == SIZE_MAX || t->rows[row].project == 0 || t->projects != rt_state()->projects.block) return false;
	*index = (size_t)t->rows[row].project - 1;
	return true;
}

// Appends a count with a sign to b: "+3", or U+2212 "−3" for a removal, a space before it when b holds a mark already.
static void add_count(ld_string_buf* b, const char* sign, int64_t value)
{
	if (value <= 0) return;
	if (ld_string_buf_text(b).len != 0) ld_string_buf_add(b, dd_string_cstr(" "));
	ld_string_buf_add(b, dd_string_cstr(sign));
	ld_string_buf_add_u64(b, (uint64_t)value);
}

static dd_string count_text(dd_arena* arena, const char* sign, int64_t count)
{
	if (count <= 0) return (dd_string){0};
	ld_string_buf b = ld_string_buf_make(dd_arena_bytes(arena, 16));
	add_count(&b, sign, count);
	return ld_string_buf_text(&b);
}

static void git_marks(dd_arena* arena, rt_side_record* row, int64_t added, int64_t removed, uint32_t code)
{
	row->added = count_text(arena, "+", added);
	row->removed = count_text(arena, "\xE2\x88\x92", removed);
	row->tint = rt_rgb(90, 207, 146);
	if (code == 0 || (code == 'M' && (added > 0 || removed > 0))) return;
	const uint8_t letter = (uint8_t)code;
	const dd_string mark = dd_arena_string(arena, dd_string_make(&letter, 1));
	if (added > 0 || removed > 0) row->badge = mark;
	else if (code == 'D' || code == '!') row->removed = mark;
	else
	{
		row->added = mark;
		if (code != 'U' && code != 'A') row->tint = rt_level_colour(1);
	}
}

dd_status rt_tree_changes(dd_string folder, dd_arena* arena, ui_binding* out, bool* incomplete)
{
	const size_t repos = rt_state()->workspace.repo_count;
	*incomplete = false;
	size_t capacity = 0;
	for (size_t i = 0; i < repos; ++i)
	{
		rt_repo repo;
		if (!rt_workspace_repo_at(i, &repo) || !repo.git ||
		    (!is_under(repo.path, folder, NULL) && !is_under(folder, repo.path, NULL)))
			continue;
		rt_repo_status status;
		if (!rt_workspace_repo_status(i, &status) || !status.known) *incomplete = true;
		const size_t n = rt_workspace_status_count(i);
		if (n > UINT32_MAX - capacity) return DD_LIMIT;
		capacity += n;
	}
	rt_side_record* rows = capacity == 0 ? NULL
	                                     : dd_arena_array(arena, capacity, sizeof *rows, _Alignof(rt_side_record));
	if (capacity != 0 && rows == NULL) return DD_NO_MEMORY;
	uint32_t count = 0;
	for (size_t i = 0; i < repos; ++i)
	{
		rt_repo repo;
		if (!rt_workspace_repo_at(i, &repo) || !repo.git) continue;
		dd_string prefix = {0};
		if (!is_under(repo.path, folder, &prefix) && !is_under(folder, repo.path, NULL)) continue;
		const size_t n = rt_workspace_status_count(i);
		for (size_t j = 0; j < n; ++j)
		{
			dd_string path;
			uint32_t code;
			if (!rt_workspace_status_at(i, j, &path, &code) || !is_under(prefix, path, NULL)) continue;
			dd_string absolute;
			const dd_status status = rt_path_join(arena, repo.path, path, &absolute);
			if (status != DD_OK) return status;
			dd_string title;
			if (!is_under(folder, absolute, &title) || title.len == 0) continue;
			rt_file_status file;
			if (!rt_workspace_file_status(i, path, &file)) continue;
			rt_side_record* row = &rows[count++];
			*row = (rt_side_record){.key = key_of(absolute),
			                        .title = title,
			                        .icon = RT_ICON_DOCUMENT,
			                        .deleted = code == 'D'};
			git_marks(arena, row, file.added, file.removed, code);
			if (arena->failed) return DD_NO_MEMORY;
		}
	}
	*out = rt_file_binding(rows, count);
	return DD_OK;
}

static dd_string repo_badge(rt_tree_state* t, uint32_t index, rt_side_record* row)
{
	rt_repo_status status;
	if (index == RT_WORKSPACE_NO_REPO || !rt_workspace_repo_status(index, &status) || !status.known)
		return (dd_string){0};
	rt_folder_status total;
	if (rt_workspace_folder_status(index, (dd_string){0}, &total))
		git_marks(&t->build, row, total.added, total.removed, 0);
	ld_string_buf b = ld_string_buf_make(dd_arena_bytes(&t->build, TREE_BADGE + status.branch.len));
	ld_string_buf_add(&b, status.branch);
	add_count(&b, "", (int64_t)status.changed + status.untracked);
	return ld_string_buf_text(&b);
}

static dd_string git_badge(rt_tree_state* t, const listing* l, size_t entry, rt_side_record* row)
{
	const rt_workspace_file* rec = &l->recs[entry];
	if (rec->repo == RT_WORKSPACE_NO_REPO) return dd_string_make(NULL, 0);
	const uint32_t repo_index = rec->repo;
	rt_repo repo;
	if (!rt_workspace_repo_at(repo_index, &repo)) return dd_string_make(NULL, 0);
	const dd_string root = rt_flow_root();
	dd_string repo_rel = dd_string_make(NULL, 0);
	if (!equal_bytes(repo.path, root) && !relative_of(root, repo.path, &t->build, &repo_rel))
		return dd_string_make(NULL, 0);
	dd_string own = rec_path(l, entry);
	if (repo_rel.len != 0 && !is_under(repo_rel, own, &own)) return dd_string_make(NULL, 0);

	const bool folder = (rec->flags & RT_WORKSPACE_ENTRY_FOLDER) != 0;
	if (folder && own.len == 0) return repo_badge(t, repo_index, row);
	if (folder)
	{
		dd_string with_slash;
		rt_file_status untracked;
		memset(&untracked, 0, sizeof untracked);
		if (join_rel(&t->build, own, dd_string_make(NULL, 0), &with_slash) &&
		    rt_workspace_file_status(repo_index, with_slash, &untracked) && untracked.code == 'U')
		{
			git_marks(&t->build, row, 0, 0, 'U');
			return (dd_string){0};
		}
		rt_folder_status sub;
		memset(&sub, 0, sizeof sub);
		if (!rt_workspace_folder_status(repo_index, own, &sub)) return dd_string_make(NULL, 0);
		git_marks(&t->build, row, sub.added, sub.removed, 0);
		if (sub.added == 0 && sub.removed == 0) row->added = dd_string_cstr("\xE2\x80\xA2");
		return (dd_string){0};
	}
	rt_file_status file;
	memset(&file, 0, sizeof file);
	if (!rt_workspace_file_status(repo_index, own, &file)) return dd_string_make(NULL, 0);
	git_marks(&t->build, row, file.added, file.removed, file.code);
	return row->badge;
}

// Whether an open document with unsaved work is the file at rel: C++ draws its row in red, which a record has no field
// for, so its name is marked with a dot instead.
static bool is_modified(rt_tree_state* t, dd_string rel)
{
	const dd_string root = rt_flow_root();
	rt_docs* docs = &rt_state()->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = docs->slot[i];
		dd_string doc_rel;
		if (doc == NULL || !txt_buffer_is_modified(rt_doc_buffer(doc))) continue;
		if (relative_of(root, rt_doc_path(doc), &t->build, &doc_rel) && rt_path_compare(doc_rel, rel) == 0) return true;
	}
	return false;
}

static dd_string modified_title(rt_tree_state* t, dd_string name)
{
	ld_string_buf b = ld_string_buf_make(dd_arena_bytes(&t->build, name.len + 4));
	ld_string_buf_add(&b, name);
	ld_string_buf_add(&b, dd_string_cstr(" \xE2\x97\x8F"));
	return ld_string_buf_text(&b);
}

static rt_sidebar_view* side_view(void)
{
	return &rt_state()->sidebar.view;
}

static dd_string project_badge(rt_tree_state* t, const rt_project* p, dd_string title, dd_string git)
{
	if (p->kind == RT_PROJECT_DD) return git;
	const dd_string name = equal_bytes(title, p->name) ? (dd_string){0} : p->name;
	const dd_slice_u8 bytes = dd_arena_bytes(&t->build, name.len + p->detail.len + git.len + 6);
	if (bytes.p == NULL) return git;
	ld_string_buf b = ld_string_buf_make(bytes);
	ld_string_buf_add(&b, name);
	if (name.len != 0 && p->detail.len != 0) ld_string_buf_add(&b, dd_string_cstr(" - "));
	ld_string_buf_add(&b, p->detail);
	if ((name.len != 0 || p->detail.len != 0) && git.len != 0) ld_string_buf_add(&b, dd_string_cstr(" - "));
	ld_string_buf_add(&b, git);
	return ld_string_buf_text(&b);
}

// Marks the records of the rows selected in before as selected, matching by key: records[j] belongs to rows[j]. A rebuild gives each
// record its state from the cursor alone, so the selection the control holds, which lives in the bound records' state bytes, is put
// back here: a status refresh must not undo a multi-selection.
void rt_tree_keep_selection(const rt_side_record* before, const size_t before_count, const rt_tree_row* rows,
                            const size_t row_count, rt_side_record* records)
{
	for (size_t i = 0; i < before_count; ++i)
	{
		if ((before[i].state & UI_ITEM_SELECTED) == 0) continue;
		for (size_t j = 0; j < row_count; ++j)
		{
			if (rows[j].key != before[i].key) continue;
			records[j].state |= UI_ITEM_SELECTED;
			break;
		}
	}
}

void rt_tree_bind(void)
{
	rt_tree_state* t = tree();
	// The records bound last hold the control's selection, and the rebuild below replaces them
	const rt_side_record* before = t->records;
	const size_t before_count = t->record_count;
	const dd_status status = rt_tree_populate();
	t->records = NULL;
	t->record_count = 0;
	if (status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("Build Files tree"), dd_status_name(status));
		return;
	}
	const listing l = listing_now();
	const size_t count = t->row_count;
	rt_side_record* records = count != 0 ? dd_arena_array(&t->build, count, sizeof *records, _Alignof(rt_side_record))
	                                     : NULL;
	if (count != 0 && records == NULL) return;
	for (size_t i = 0; i < count; ++i)
	{
		const rt_tree_row* row = &t->rows[i];
		rt_side_record* r = &records[i];
		memset(r, 0, sizeof *r);
		r->key = row->key;
		const dd_string rel = row->entry < l.count ? rec_path(&l, row->entry) : dd_string_make(NULL, 0);
		const dd_string name = row->entry < l.count ? rec_name(&l, row->entry) : dd_string_make(NULL, 0);
		const bool folder = (row->flags & RT_TREE_ROW_FOLDER) != 0;
		r->title = !folder && is_modified(t, rel) ? modified_title(t, name) : name;
		if (row->entry < l.count) r->badge = git_badge(t, &l, row->entry, r);
		else if ((row->flags & RT_TREE_ROW_ROOT) != 0)
			r->badge = repo_badge(t, rt_workspace_repo_index_of(rt_flow_root()), r);
		r->depth = row->depth;
		r->icon = folder ? RT_ICON_FOLDER : RT_ICON_DOCUMENT;
		if (row->project != 0)
		{
			rt_project project;
			if (rt_projects_block_at(t->projects, (size_t)row->project - 1, &project))
			{
				if ((row->flags & RT_TREE_ROW_ROOT) != 0) r->title = project.name;
				r->badge = project_badge(t, &project, r->title, r->badge);
				r->icon = RT_ICON_CONSOLE;
			}
		}
		r->has_children = folder;
		const bool at = row->key == t->cursor;
		r->state = rt_sidebar_item_state(at, at, (row->flags & RT_TREE_ROW_EXPANDED) != 0);
	}
	rt_tree_keep_selection(before, before_count, t->rows, t->row_count, records);
	rt_sidebar_view* v = side_view();
	if (t->cursor != 0 && find_row(t, t->cursor) != SIZE_MAX && v->files.items.focus != t->cursor)
	{
		v->files.items.focus = t->cursor;
		v->files.items.anchor = t->cursor;
	}
	if (rt_sidebar_bind(RT_SIDE_FILES, records, (uint32_t)count, &t->records) != DD_OK) return;
	t->record_count = count;
	if (t->reveal_key != 0 && find_row(t, t->reveal_key) != SIZE_MAX && ui_view_shown(&v->view) &&
	    v->pages.shown == (uint32_t)RT_TAB_FILES)
	{
		ui_reveal(&v->view, RT_SIDE_FILES, t->reveal_key);
		t->reveal_key = 0;
	}
}

static void expand_row(rt_tree_state* t, uint64_t key, bool open);

// Opens the row at index: a folder opens or shuts (a lazy one is read first), and a file opens in the editor, which takes the
// keyboard when entered (C++ on_item_selected).
static void open_row(rt_tree_state* t, size_t index, bool entered)
{
	const listing l = listing_now();
	const rt_tree_row row = t->rows[index];
	if ((row.flags & RT_TREE_ROW_FOLDER) != 0)
	{
		expand_row(t, row.key, (row.flags & RT_TREE_ROW_EXPANDED) == 0);
		return;
	}
	if (row.entry >= l.count) return;
	const dd_string rel = rec_path(&l, row.entry);
	dd_string abs;
	if (absolute_of(rt_flow_root(), rel, &t->call, &abs) && rt_flow_open_path(abs, 0, 0) == DD_OK && !entered)
		rt_flow_set_focus(RT_FOCUS_LIST);
}

// The folder with key opened or shut by its chevron, or the keys that do so: a lazy one is read first.
static void expand_row(rt_tree_state* t, uint64_t key, bool open)
{
	const size_t index = find_row(t, key);
	if (index == SIZE_MAX || (t->rows[index].flags & RT_TREE_ROW_FOLDER) == 0) return;
	if (open && (t->rows[index].flags & RT_TREE_ROW_LAZY) != 0)
	{
		const listing l = listing_now();
		if (t->rows[index].entry < l.count) (void)rt_disk_expand(rec_path(&l, t->rows[index].entry));
	}
	set_open(t, key, open);
	rt_flow_invalidate(RT_INVALID_LISTS);
}

// The control moved its cursor: a file the cursor reaches opens, as C++ does, unless the move extends a selection.
static void select_row(rt_tree_state* t, const ui_event* e)
{
	const uint64_t key = e->in.selection.focus != 0 ? e->in.selection.focus : e->item;
	const size_t index = find_row(t, key);
	if (index == SIZE_MAX) return;
	t->cursor = key;
	if (e->in.selection.count > 1) return;
	if ((t->rows[index].flags & RT_TREE_ROW_FOLDER) != 0)
	{
		if (rt_state()->flow.navigating) rt_flow_show_folder(rt_tree_path_of(key));
		return;
	}
	open_row(t, index, false);
}

// The relative paths Copy uses: the selected records or, when none are selected, the cursor's row. In the call
// arena.
static size_t selected_rels(rt_tree_state* t, dd_string** out)
{
	*out = NULL;
	const listing l = listing_now();
	size_t n = 0;
	for (size_t i = 0; i < t->record_count && i < t->row_count; ++i)
		if ((t->records[i].state & UI_ITEM_SELECTED) != 0) ++n;
	const size_t cursor = find_row(t, t->cursor);
	if (n == 0 && cursor == SIZE_MAX) return 0;
	dd_string* rels = dd_arena_array(&t->call, n != 0 ? n : 1, sizeof *rels, _Alignof(dd_string));
	if (rels == NULL) return 0;
	size_t k = 0;
	if (n == 0)
	{
		if (t->rows[cursor].entry < l.count) rels[k++] = rec_path(&l, t->rows[cursor].entry);
		else if ((t->rows[cursor].flags & RT_TREE_ROW_ROOT) != 0) rels[k++] = (dd_string){0};
	}
	else
		for (size_t i = 0; i < t->record_count && i < t->row_count; ++i)
			if ((t->records[i].state & UI_ITEM_SELECTED) != 0)
			{
				if (t->rows[i].entry < l.count) rels[k++] = rec_path(&l, t->rows[i].entry);
				else if ((t->rows[i].flags & RT_TREE_ROW_ROOT) != 0) rels[k++] = (dd_string){0};
			}
	*out = rels;
	return k;
}

// Copies the paths of the selected rows, one to a line (C++ copies the rows' text as paths).
static void copy_rows(rt_tree_state* t)
{
	dd_string* rels = NULL;
	const size_t n = selected_rels(t, &rels);
	if (n == 0) return;
	const dd_string root = rt_flow_root();
	size_t cap = 0;
	for (size_t i = 0; i < n; ++i) cap += root.len + 1 + rels[i].len + 2;
	ld_string_buf b = ld_string_buf_make(dd_arena_bytes(&t->call, cap > 0 ? cap : 1));
	for (size_t i = 0; i < n; ++i)
	{
		dd_string abs;
		if (!absolute_of(root, rels[i], &t->call, &abs)) continue;
		if (i != 0) ld_string_buf_add(&b, dd_string_cstr("\r\n"));
		ld_string_buf_add(&b, abs);
	}
	pf_clip_data data;
	memset(&data, 0, sizeof data);
	data.text = ld_string_buf_text(&b);
	(void)pf_clipboard_set(&data);
}

// Disposes of the item at rel, which the user confirmed, to the wastebasket (C++ delete_item).
static void delete_path(rt_tree_state* t, dd_string rel, bool folder)
{
	reset_call(t);
	dd_string abs;
	if (!absolute_of(rt_flow_root(), rel, &t->call, &abs)) return;
	const dd_view_string paths = {&abs, 1};
	sys_transfer_result out;
	dd_error error;
	memset(&out, 0, sizeof out);
	memset(&error, 0, sizeof error);
	const dd_status status = sys_delete_items(paths, SYS_DELETE_TRASH, NULL, &t->call, &out, &error);
	if (status != DD_OK)
	{
		const dd_string name = leaf_of(rel);
		if (folder) say(t, dd_string_cstr("The folder '"), name, dd_string_cstr("' could not be deleted."));
		else say(t, dd_string_cstr("'"), name, dd_string_cstr("' could not be deleted."));
		return;
	}
	if (t->cursor == key_of(rel)) t->cursor = 0;
	(void)rt_disk_list();
}

uint32_t rt_tree_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)reply;
	rt_tree_state* t = tree();
	reset_call(t);
	switch (e->type)
	{
	case UI_EV_SELECT: select_row(t, e); return UI_DONE;
	case UI_EV_OPEN:
	{
		const uint64_t key = e->item != 0 ? e->item : t->cursor;
		const size_t index = find_row(t, key);
		if (index != SIZE_MAX) open_row(t, index, true);
		return UI_DONE;
	}
	case UI_EV_EXPAND:
	case UI_EV_COLLAPSE: expand_row(t, e->item, e->type == UI_EV_EXPAND); return UI_DONE;
	case UI_EV_CONTEXT:
		t->cursor = e->item;
		rt_flow_set_focus(RT_FOCUS_LIST);
		if (view != NULL) rt_menu_open_side(view, RT_SIDE_FILES, e->item, e->in.point);
		return UI_DONE;
	case UI_EV_COMMAND:
		if (e->id == UI_CMD_COPY)
		{
			copy_rows(t);
			return UI_DONE;
		}
		return UI_DEFAULT;
	default: return UI_DEFAULT;
	}
}

void rt_tree_collapse_all(void)
{
	tree()->expanded_count = 0;
	rt_flow_invalidate(RT_INVALID_LISTS);
}

dd_string rt_tree_path_of(uint64_t key)
{
	rt_tree_state* t = tree();
	reset_call(t);
	const size_t index = find_row(t, key);
	if (index == SIZE_MAX) return dd_string_make(NULL, 0);
	if ((t->rows[index].flags & RT_TREE_ROW_ROOT) != 0) return rt_flow_root();
	const listing l = listing_now();
	const size_t entry = t->rows[index].entry;
	dd_string abs = dd_string_make(NULL, 0);
	if (entry >= l.count || !absolute_of(rt_flow_root(), rec_path(&l, entry), &t->call, &abs))
		return dd_string_make(NULL, 0);
	return abs;
}

bool rt_tree_target(dd_string* path, bool* is_folder)
{
	rt_tree_state* t = tree();
	reset_call(t);
	*path = dd_string_make(NULL, 0);
	*is_folder = false;
	const size_t index = find_row(t, t->cursor);
	if (index != SIZE_MAX)
	{
		if ((t->rows[index].flags & RT_TREE_ROW_ROOT) != 0)
		{
			*path = rt_flow_root();
			*is_folder = true;
			return path->len != 0;
		}
		const listing l = listing_now();
		const size_t entry = t->rows[index].entry;
		if (entry >= l.count || !absolute_of(rt_flow_root(), rec_path(&l, entry), &t->call, path)) return false;
		*is_folder = (t->rows[index].flags & RT_TREE_ROW_FOLDER) != 0;
		return true;
	}
	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc == NULL || rt_doc_path(doc).len == 0) return false;
	*path = rt_doc_path(doc);
	return true;
}

static void on_delete_answer(void* ctx, const rt_answer answer)
{
	(void)ctx;
	rt_tree_state* t = tree();
	const dd_string rel = t->ask_rel;
	const bool folder = t->ask_folder;
	t->asking = false;
	if (answer == RT_ANSWER_YES) delete_path(t, rel, folder);
}

bool rt_tree_command_target(dd_string* path, bool* is_folder)
{
	dd_string selected = dd_string_make(NULL, 0);
	bool selected_folder = false;
	if (rt_state()->flow.focus == RT_FOCUS_LIST && rt_tree_target(&selected, &selected_folder) && selected.len > 0)
	{
		*path = selected;
		*is_folder = selected_folder;
		return true;
	}
	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	*path = doc != NULL ? rt_doc_path(doc) : dd_string_make(NULL, 0);
	*is_folder = false;
	return path->len > 0 && rt_path_is_usable(*path);
}

dd_status rt_tree_delete_target(void)
{
	rt_tree_state* t = tree();
	if (t->asking) return DD_EXISTS;
	const size_t index = find_row(t, t->cursor);
	if (index == SIZE_MAX) return DD_NOT_FOUND;
	const listing l = listing_now();
	if (t->rows[index].entry >= l.count) return DD_NOT_FOUND;
	const dd_string path = rec_path(&l, t->rows[index].entry);
	const dd_string kept = keep_text(t, path);
	if (kept.len != path.len) return DD_NO_MEMORY;
	t->ask_rel = kept;
	t->ask_folder = (t->rows[index].flags & RT_TREE_ROW_FOLDER) != 0;
	const dd_string name = leaf_of(kept);
	const dd_string wastebasket = rt_host_is_windows() ? dd_string_cstr("Recycle Bin") : dd_string_cstr("Trash");
	reset_call(t);
	ld_string_buf m = ld_string_buf_make(dd_arena_bytes(&t->call, 256 + name.len));
	if (t->ask_folder) ld_string_buf_add(&m, dd_string_cstr("Move the folder '"));
	else ld_string_buf_add(&m, dd_string_cstr("Move '"));
	ld_string_buf_add(&m, name);
	if (t->ask_folder) ld_string_buf_add(&m, dd_string_cstr("' and everything in it to the "));
	else ld_string_buf_add(&m, dd_string_cstr("' to the "));
	ld_string_buf_add(&m, wastebasket);
	ld_string_buf_add(&m, dd_string_cstr("?"));
	t->asking = true;
	if (!rt_main_ask(ld_string_buf_text(&m), RT_ASK_YES_NO, on_delete_answer, NULL))
	{
		t->asking = false;
		return DD_LIMIT;
	}
	return DD_OK;
}

dd_status rt_tree_reveal_target(void)
{
	dd_string abs;
	bool folder;
	if (!rt_tree_command_target(&abs, &folder)) return DD_NOT_FOUND;
	dd_error error;
	memset(&error, 0, sizeof error);
	return sys_reveal_path(abs, &error);
}

dd_status rt_tree_copy_target_path(bool relative)
{
	dd_string abs;
	bool folder;
	if (!rt_tree_command_target(&abs, &folder)) return DD_NOT_FOUND;
	// The relative form keeps the separators of the path, as C++ copy_item_path does
	dd_string text = abs;
	dd_string rest;
	if (relative && is_under(rt_flow_root(), abs, &rest) && rest.len != 0) text = rest;
	pf_clip_data data = {.text = text};
	const dd_status status = pf_clipboard_set(&data);
	if (status == DD_OK) say(tree(), dd_string_cstr("Copied "), text, dd_string_make(NULL, 0));
	return status;
}

void rt_tree_select_path(dd_string path)
{
	const dd_string root = rt_flow_root();
	if (root.len == 0 || path.len == 0) return;
	const bool at_root = rt_path_compare(root, path) == 0;
	if (!at_root && !is_under(root, path, NULL)) return;
	rt_tree_state* t = tree();
	reset_call(t);
	dd_string rel = {0};
	if (!at_root && !relative_of(root, path, &t->call, &rel)) return;
	const uint64_t key = key_of(at_root ? root : rel);
	rt_sidebar_view* v = side_view();
	if (t->cursor == key && v->files.items.focus == key && find_row(t, key) != SIZE_MAX)
	{
		if (ui_view_shown(&v->view) && v->pages.shown == (uint32_t)RT_TAB_FILES)
			ui_reveal(&v->view, RT_SIDE_FILES, key);
		return;
	}
	t->collapsed_root = 0;
	const listing l = listing_now();
	// The folders above it open, and a lazy one is read first, as C++ expand_path_to and list_folder do
	for (size_t k = 0; k < rel.len; ++k)
	{
		if (rel.p[k] != '/') continue;
		const dd_string ancestor = dd_string_make(rel.p, k);
		set_open(t, key_of(ancestor), true);
		for (size_t i = 0; i < l.count; ++i)
			if ((l.recs[i].flags & RT_WORKSPACE_ENTRY_LAZY) != 0 && rt_path_compare(rec_path(&l, i), ancestor) == 0)
			{
				(void)rt_disk_expand(rec_path(&l, i));
				break;
			}
	}
	t->cursor = key;
	t->reveal_key = key;
	// The path alone is selected: the rebuild carries over what is still marked (rt_tree_keep_selection)
	for (size_t i = 0; i < t->record_count; ++i) t->records[i].state &= (uint8_t)~UI_ITEM_SELECTED;
	v->files.items.focus = key;
	v->files.items.anchor = key;
	if (ui_view_shown(&v->view) && v->pages.shown == (uint32_t)RT_TAB_FILES && find_row(t, key) != SIZE_MAX)
	{
		ui_reveal(&v->view, RT_SIDE_FILES, key);
		t->reveal_key = 0;
	}
	rt_flow_invalidate(RT_INVALID_LISTS);
}

// The folder above what is shown: the folder whose changes show, else the folder the list's cursor is on, else the file.
static bool parent_target(dd_string* parent)
{
	const dd_string root = rt_flow_root();
	if (root.len == 0 || rt_state()->timeline.shown) return false;
	dd_string from = rt_state()->flow.changes_folder;
	dd_string selected = {0};
	bool folder = false;
	if (from.len == 0 && rt_state()->flow.focus == RT_FOCUS_LIST && rt_tree_target(&selected, &folder) && folder)
		from = selected;
	if (from.len == 0)
	{
		const rt_doc* doc = rt_docs_active(&rt_state()->docs);
		if (doc != NULL) from = rt_doc_path(doc);
	}
	if (from.len == 0 || rt_path_compare(from, root) == 0) return false;
	*parent = rt_path_parent(from);
	return rt_path_compare(root, *parent) == 0 || rt_path_contains(root, *parent);
}

bool rt_tree_can_parent(void)
{
	dd_string parent = {0};
	return parent_target(&parent);
}

void rt_tree_select_parent(void)
{
	dd_string parent = {0};
	if (!parent_target(&parent)) return;
	// What is selected below reuses the arena, and the flow the path, that parent is a view of
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 1024);
	const dd_string path = dd_arena_string(&scratch, parent);
	if (path.len == parent.len)
	{
		rt_flow_set_search(false);
		rt_sidebar_select(RT_TAB_FILES);
		rt_tree_select_path(path);
		if (rt_state()->flow.navigating) rt_flow_show_folder(path);
		rt_flow_set_focus(RT_FOCUS_LIST);
	}
	dd_arena_free(&scratch);
}

void rt_tree_free(void)
{
	rt_tree_state* t = &rt_state()->tree;
	if (t->ready)
	{
		dd_arena_free(&t->text);
		dd_arena_free(&t->build);
		dd_arena_free(&t->call);
	}
	memset(t, 0, sizeof *t);
}
