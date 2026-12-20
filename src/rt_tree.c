// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The Files tab (view_list_files.h): the folder tree of the workspace as the sidebar's stock tree over the rows
// of the listing. The rows, the filter and the open folders follow C++ file_list_view::populate; the file operations follow
// app_state's rename_item, create_new_folder, delete_item and move_items, against the disk, the open documents and the
// listing.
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
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_projview.h"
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

static uint8_t ascii_upper(uint8_t c)
{
	return c >= 'a' && c <= 'z' ? (uint8_t)(c - 'a' + 'A') : c;
}

// Whether s is word, compared without case; word is upper case.
static bool equal_upper(dd_string s, const char* word)
{
	const size_t n = strlen(word);
	if (s.len != n) return false;
	for (size_t i = 0; i < n; ++i)
		if (ascii_upper(s.p[i]) != (uint8_t)word[i]) return false;
	return true;
}

static bool equal_bytes(dd_string a, dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

// The same bytes as a sys string, for the system's calls on paths.
static dd_string to_sys(dd_string s)
{
	return (dd_string){s.p, s.len};
}

static dd_string leaf_of(dd_string rel)
{
	if (rel.len == 0) return rel;
	size_t at = rel.len;
	while (at > 0 && rel.p[at - 1] != '/') --at;
	return dd_string_make(rel.p + at, rel.len - at);
}

static dd_string parent_of(dd_string rel)
{
	if (rel.len == 0) return rel;
	size_t at = rel.len;
	while (at > 0 && rel.p[at - 1] != '/') --at;
	return at > 0 ? dd_string_make(rel.p, at - 1) : dd_string_make(NULL, 0);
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
	uint8_t* joined = dd_arena_alloc(arena, folder.len + sep + name.len, 1);
	if (joined == NULL) return false;
	if (folder.len != 0) memcpy(joined, folder.p, folder.len);
	if (sep != 0) joined[folder.len] = '/';
	if (name.len != 0) memcpy(joined + folder.len + sep, name.p, name.len);
	*out = dd_string_make(joined, folder.len + sep + name.len);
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

static bool exists_on_disk(dd_string path)
{
	sys_file_info info;
	dd_error error;
	memset(&info, 0, sizeof info);
	memset(&error, 0, sizeof error);
	return sys_path_info(to_sys(path), &info, &error) == DD_OK;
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

static size_t find_row(const rt_tree_state* t, uint64_t key)
{
	if (key == 0) return SIZE_MAX;
	for (size_t i = 0; i < t->row_count; ++i)
		if (t->rows[i].key == key) return i;
	return SIZE_MAX;
}

static bool filter_active(const rt_sidebar_state* s)
{
	return s->filter_category < RT_CODE_COUNT || s->filter_day != 0;
}

// Whether the entry at i is a file the sidebar's filter shows: its category, and its day of modification.
static bool file_matches(const rt_sidebar_state* s, const listing* l, size_t i)
{
	const rt_workspace_file* rec = &l->recs[i];
	if ((rec->flags & RT_WORKSPACE_ENTRY_FOLDER) != 0) return false;
	if (s->filter_category < RT_CODE_COUNT && rt_code_category_of(rec_name(l, i)) != s->filter_category) return false;
	return s->filter_day == 0 || rt_code_ticks_to_day((uint64_t)rec->modified) == s->filter_day;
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

	const rt_sidebar_state* sidebar = &rt_state()->sidebar;
	const bool filtering = filter_active(sidebar);
	const size_t room = l.count + (root_project != 0 ? 1u : 0u);
	uint32_t* depth = dd_arena_array(&t->build, room, sizeof *depth, _Alignof(uint32_t));
	uint32_t* ends = dd_arena_array(&t->build, room, sizeof *ends, _Alignof(uint32_t));
	uint32_t* matches = dd_arena_array(&t->build, l.count + 1, sizeof *matches, _Alignof(uint32_t));
	rt_tree_row* rows = dd_arena_array(&t->build, room, sizeof *rows, _Alignof(rt_tree_row));
	if (depth == NULL || ends == NULL || matches == NULL || rows == NULL) return DD_NO_MEMORY;

	// The depth of each entry, and how many files a filter shows before each entry
	size_t open = 0;
	matches[0] = 0;
	for (size_t i = 0; i < l.count; ++i)
	{
		while (open > 0 && ends[open - 1] < i) --open;
		depth[i] = (uint32_t)open;
		const rt_workspace_file* rec = &l.recs[i];
		const bool folder = (rec->flags & RT_WORKSPACE_ENTRY_FOLDER) != 0;
		if (folder && rec->below > 0) ends[open++] = (uint32_t)(i + rec->below);
		matches[i + 1] = matches[i] + (!folder && file_matches(sidebar, &l, i) ? 1u : 0u);
	}

	size_t n = 0;
	if (root_project != 0 && (!filtering || matches[l.count] != 0))
	{
		const uint64_t key = key_of(root);
		const bool expanded = filtering || t->collapsed_root != key;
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
		// The entries a folder holds are the ones after it, up to end
		size_t end = i + rec->below + 1;
		if (end > l.count) end = l.count;
		if (filtering)
		{
			const size_t shown = folder ? matches[end] - matches[i + 1] : matches[i + 1] - matches[i];
			if (shown == 0) continue;
		}
		const uint64_t key = key_of(rec_path(&l, i));
		const bool open_folder = folder && is_open(t, key);
		uint32_t flags = 0;
		if (folder) flags |= RT_TREE_ROW_FOLDER;
		if (folder && (rec->flags & RT_WORKSPACE_ENTRY_LAZY) != 0) flags |= RT_TREE_ROW_LAZY;
		if (open_folder) flags |= RT_TREE_ROW_EXPANDED;
		const uint32_t project = folder ? project_number(folders, folder_count, rec_path(&l, i)) : 0;
		rows[n++] = (rt_tree_row){key, (uint32_t)i, depth[i] + (root_project != 0 ? 1u : 0u), flags, project};
		// A folder shut hides its entries; a filter shows the ones that match, in any folder
		if (!filtering && folder && !open_folder) i += rec->below;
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

static void add_mark(ld_string_buf* b, dd_string mark)
{
	if (ld_string_buf_text(b).len != 0) ld_string_buf_add(b, dd_string_cstr(" "));
	ld_string_buf_add(b, mark);
}

// The git marks of an entry as one badge, as C++ row_cells gives them: a repository's branch and its counts, a folder's
// counts (or a dot where only files new to git lie below), an untracked folder's U, and a file's counts with its letter,
// unless it is a counted modification. In the build arena.
static dd_string git_badge(rt_tree_state* t, const listing* l, size_t entry)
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
	rt_repo_status status;
	memset(&status, 0, sizeof status);
	const bool top = folder && own.len == 0;
	const bool known = top && rt_workspace_repo_status(repo_index, &status) && status.known;
	ld_string_buf b = ld_string_buf_make(dd_arena_bytes(&t->build, TREE_BADGE + (known ? status.branch.len : 0)));
	if (top)
	{
		if (known) add_mark(&b, status.branch);
		rt_folder_status total;
		memset(&total, 0, sizeof total);
		if (rt_workspace_folder_status(repo_index, dd_string_make(NULL, 0), &total))
		{
			add_count(&b, "+", total.added);
			add_count(&b, "\xE2\x88\x92", total.removed);
		}
		if (known && status.changed + status.untracked > 0) add_count(&b, "", status.changed + status.untracked);
		return ld_string_buf_text(&b);
	}
	if (folder)
	{
		dd_string with_slash;
		rt_file_status untracked;
		memset(&untracked, 0, sizeof untracked);
		if (join_rel(&t->build, own, dd_string_make(NULL, 0), &with_slash) &&
		    rt_workspace_file_status(repo_index, with_slash, &untracked) && untracked.code == 'U')
			return dd_string_cstr("U");
		rt_folder_status sub;
		memset(&sub, 0, sizeof sub);
		if (!rt_workspace_folder_status(repo_index, own, &sub)) return dd_string_make(NULL, 0);
		add_count(&b, "+", sub.added);
		add_count(&b, "\xE2\x88\x92", sub.removed);
		if (sub.added + sub.removed == 0) add_mark(&b, dd_string_cstr("\xE2\x80\xA2"));
		return ld_string_buf_text(&b);
	}
	rt_file_status file;
	memset(&file, 0, sizeof file);
	if (!rt_workspace_file_status(repo_index, own, &file)) return dd_string_make(NULL, 0);
	add_count(&b, "+", file.added);
	add_count(&b, "\xE2\x88\x92", file.removed);
	const bool counted = (int64_t)file.added + file.removed > 0;
	if (!(file.code == 'M' && counted))
	{
		const uint8_t letter = (uint8_t)file.code;
		add_mark(&b, dd_string_make(&letter, 1));
	}
	return ld_string_buf_text(&b);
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

// The rename asked of the control for the row with key: the tree takes the keyboard with that row its cursor, and the
// control's Rename puts the row's name in an edit in place, whose commit is UI_EV_RENAME.
static dd_status start_rename(uint64_t key)
{
	rt_sidebar_view* v = side_view();
	ui_window* w = rt_ui_window();
	if (w == NULL || !ui_view_shown(&v->view)) return DD_NOT_FOUND;
	v->files.items.focus = key;
	v->files.items.anchor = key;
	ui_reveal(&v->view, RT_SIDE_FILES, key);
	(void)ui_focus(&v->view, RT_SIDE_FILES);
	return ui_command_run(w, UI_CMD_RENAME, key, UI_VIA_KEY);
}

static dd_string project_badge(rt_tree_state* t, const rt_project* p, dd_string title, dd_string git)
{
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

void rt_tree_bind(void)
{
	rt_tree_state* t = tree();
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
	bool rename_bound = false;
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
		r->badge = row->entry < l.count ? git_badge(t, &l, row->entry) : dd_string_make(NULL, 0);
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
		if (t->rename_key != 0 && row->key == t->rename_key) rename_bound = true;
	}
	// A record's title is renamed in place, so the tree binds with the rename's fields
	if (rt_sidebar_bind(RT_SIDE_FILES, records, (uint32_t)count, RT_SIDE_FIELDS_RENAME, &t->records) != DD_OK) return;
	t->record_count = count;
	if (rename_bound)
	{
		const uint64_t key = t->rename_key;
		t->rename_key = 0;
		(void)start_rename(key);
	}
	if (t->reveal_key != 0 && find_row(t, t->reveal_key) != SIZE_MAX && ui_view_shown(&side_view()->view))
	{
		ui_reveal(&side_view()->view, RT_SIDE_FILES, t->reveal_key);
		t->reveal_key = 0;
	}
}

// Opens the row at index: a folder opens or shuts (a lazy one is read first), and a file opens in the editor, which takes the
// keyboard when entered (C++ on_item_selected).
static void open_row(rt_tree_state* t, size_t index, bool entered)
{
	const listing l = listing_now();
	const rt_tree_row row = t->rows[index];
	size_t project_index;
	if (entered && rt_tree_project_of(row.key, &project_index))
	{
		(void)rt_projview_run(project_index, RT_PROJECT_RUN);
		return;
	}
	if (row.entry >= l.count) return;
	const dd_string rel = rec_path(&l, row.entry);
	if ((row.flags & RT_TREE_ROW_FOLDER) != 0)
	{
		const bool open = (row.flags & RT_TREE_ROW_EXPANDED) != 0;
		if (!open && (row.flags & RT_TREE_ROW_LAZY) != 0) (void)rt_disk_expand(rel);
		set_open(t, row.key, !open);
		rt_flow_invalidate(RT_INVALID_LISTS);
		return;
	}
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
	if (e->in.selection.count > 1 || (t->rows[index].flags & RT_TREE_ROW_FOLDER) != 0) return;
	open_row(t, index, false);
}

// The relative paths of the records selected, or of the cursor's row when none is: what Copy and a drag carry. In the call
// arena.
static size_t selected_rels(rt_tree_state* t, dd_string** out, bool allow_root)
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
		else if (allow_root && (t->rows[cursor].flags & RT_TREE_ROW_ROOT) != 0) rels[k++] = (dd_string){0};
	}
	else
		for (size_t i = 0; i < t->record_count && i < t->row_count; ++i)
			if ((t->records[i].state & UI_ITEM_SELECTED) != 0)
			{
				if (t->rows[i].entry < l.count) rels[k++] = rec_path(&l, t->rows[i].entry);
				else if (allow_root && (t->rows[i].flags & RT_TREE_ROW_ROOT) != 0) rels[k++] = (dd_string){0};
			}
	*out = rels;
	return k;
}

static bool rel_is_folder(rt_tree_state* t, dd_string rel)
{
	const size_t index = find_row(t, key_of(rel));
	return index != SIZE_MAX && (t->rows[index].flags & RT_TREE_ROW_FOLDER) != 0;
}

// Copies the paths of the selected rows, one to a line (C++ copies the rows' text as paths).
static void copy_rows(rt_tree_state* t)
{
	dd_string* rels = NULL;
	const size_t n = selected_rels(t, &rels, true);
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

// The folder a drop on the record with key goes to, relative to the root: the folder it is, or the one holding the file it
// is, or the root under no record (C++ get_save_folder).
static dd_string drop_folder_of(rt_tree_state* t, uint64_t key)
{
	const size_t index = find_row(t, key);
	if (index == SIZE_MAX) return dd_string_make(NULL, 0);
	const listing l = listing_now();
	if (t->rows[index].entry >= l.count) return dd_string_make(NULL, 0);
	const dd_string rel = rec_path(&l, t->rows[index].entry);
	return (t->rows[index].flags & RT_TREE_ROW_FOLDER) != 0 ? rel : parent_of(rel);
}

// Whether every dropped path lies in the workspace, as the tree's own rows do: those move; files from outside are copied.
static bool all_inside(rt_tree_state* t, dd_view_string paths)
{
	for (size_t i = 0; i < paths.len; ++i)
	{
		dd_string rel;
		if (!relative_of(rt_flow_root(), paths.p[i], &t->call, &rel)) return false;
	}
	return paths.len != 0;
}

// The effect a drop of paths on the record with key would have: a move of the tree's rows where each may go there, a copy
// of files from outside, else none.
static uint32_t drop_effect(rt_tree_state* t, dd_view_string paths, uint64_t key)
{
	if (paths.len == 0 || rt_flow_root().len == 0) return UI_EFFECT_NONE;
	const dd_string folder = drop_folder_of(t, key);
	if (!all_inside(t, paths)) return UI_EFFECT_COPY;
	for (size_t i = 0; i < paths.len; ++i)
	{
		dd_string rel;
		if (!relative_of(rt_flow_root(), paths.p[i], &t->call, &rel) ||
		    !rt_tree_may_drop(rel, rel_is_folder(t, rel), folder))
			return UI_EFFECT_NONE;
	}
	return UI_EFFECT_MOVE;
}

static uint32_t on_drag(rt_tree_state* t, ui_reply* reply)
{
	dd_string* rels = NULL;
	const size_t n = selected_rels(t, &rels, false);
	if (n == 0 || reply == NULL) return UI_DEFAULT;
	for (size_t i = 0; i < n; ++i)
	{
		dd_string abs;
		if (absolute_of(rt_flow_root(), rels[i], &t->call, &abs)) (void)ui_reply_path(reply, abs);
	}
	ui_reply_effect(reply, UI_EFFECT_MOVE | UI_EFFECT_COPY);
	return UI_ANSWERED;
}

// Moves the documents open at old_abs, or below it, to the same place under new_abs (C++ retarget_item).
static void retarget_documents(rt_tree_state* t, dd_string old_abs, dd_string new_abs)
{
	rt_docs* docs = &rt_state()->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = docs->slot[i];
		dd_string rest;
		if (doc == NULL || !is_under(old_abs, rt_doc_path(doc), &rest)) continue;
		dd_string target = new_abs;
		if (rest.len != 0)
		{
			const size_t len = new_abs.len + 1 + rest.len;
			uint8_t* joined = dd_arena_alloc(&t->call, len, 1);
			if (joined == NULL) continue;
			memcpy(joined, new_abs.p, new_abs.len);
			joined[new_abs.len] = rt_path_separator();
			memcpy(joined + new_abs.len + 1, rest.p, rest.len);
			target = dd_string_make(joined, len);
		}
		(void)rt_doc_set_path(doc, target);
	}
}

// The folders open at old_rel, or below it, stay open at the same place under new_rel: their keys follow their paths.
static void rekey_open(rt_tree_state* t, dd_string old_rel, dd_string new_rel)
{
	const listing l = listing_now();
	for (size_t i = 0; i < t->row_count; ++i)
	{
		const rt_tree_row row = t->rows[i];
		if ((row.flags & RT_TREE_ROW_EXPANDED) == 0 || row.entry >= l.count) continue;
		dd_string rest;
		if (!is_under(old_rel, rec_path(&l, row.entry), &rest)) continue;
		const size_t len = new_rel.len + (rest.len != 0 ? 1 + rest.len : 0);
		uint8_t* joined = dd_arena_alloc(&t->call, len > 0 ? len : 1, 1);
		if (joined == NULL) return;
		if (new_rel.len != 0) memcpy(joined, new_rel.p, new_rel.len);
		if (rest.len != 0)
		{
			joined[new_rel.len] = '/';
			memcpy(joined + new_rel.len + 1, rest.p, rest.len);
		}
		set_open(t, row.key, false);
		set_open(t, key_of(dd_string_make(joined, len)), true);
	}
}

static void refresh_repo_status(dd_string path)
{
	rt_repo repo;
	if (rt_workspace_repo_of(path, &repo)) (void)rt_workspace_status_repo(repo.path);
}

// Renames the row with key to name in its folder (C++ rename_item).
void rt_tree_rename(uint64_t key, dd_string name)
{
	rt_tree_state* t = tree();
	reset_call(t);
	const size_t index = find_row(t, key);
	if (index == SIZE_MAX) return;
	const listing l = listing_now();
	if (t->rows[index].entry >= l.count) return;
	const dd_string old_rel = rec_path(&l, t->rows[index].entry);
	const dd_string old_name = leaf_of(old_rel);
	if (name.len == 0 || equal_bytes(name, old_name)) return;
	if (!rt_tree_is_valid_name(name))
	{
		say(t, dd_string_cstr("'"), name, dd_string_cstr("' is not a valid name."));
		return;
	}
	const dd_string root = rt_flow_root();
	dd_string new_rel;
	dd_string old_abs;
	dd_string new_abs;
	if (!join_rel(&t->call, parent_of(old_rel), name, &new_rel) || !absolute_of(root, old_rel, &t->call, &old_abs) ||
	    !absolute_of(root, new_rel, &t->call, &new_abs))
	{
		say(t, dd_string_cstr("'"), old_name, dd_string_cstr("' could not be renamed."));
		return;
	}
	// A change of case alone is the same name to Windows, and still a rename
	if (rt_path_compare(old_abs, new_abs) != 0 && exists_on_disk(new_abs))
	{
		say(t, dd_string_cstr("A file or folder named '"), name, dd_string_cstr("' already exists."));
		return;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	if (sys_path_rename(to_sys(old_abs), to_sys(new_abs), &error) != DD_OK)
	{
		say(t, dd_string_cstr("Failed to rename '"), old_name, dd_string_cstr("'."));
		return;
	}
	retarget_documents(t, old_abs, new_abs);
	rekey_open(t, old_rel, new_rel);
	t->cursor = key_of(new_rel);
	(void)rt_disk_list();
	refresh_repo_status(new_abs);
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
	const dd_status status = sys_delete_items(paths, SYS_DELETE_TRASH, NULL, NULL, &out, &error);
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

// Makes a folder named "new-folder", or "new-folder-2" and so on, in the folder the cursor is in, and asks for its rename
// once the listing binds it (C++ create_new_folder).
static dd_status new_folder(rt_tree_state* t)
{
	reset_call(t);
	dd_string parent = dd_string_make(NULL, 0);
	const size_t index = find_row(t, t->cursor);
	if (index != SIZE_MAX && (t->rows[index].flags & RT_TREE_ROW_ROOT) == 0)
	{
		const listing l = listing_now();
		if (t->rows[index].entry >= l.count) return DD_NOT_FOUND;
		const dd_string rel = rec_path(&l, t->rows[index].entry);
		parent = (t->rows[index].flags & RT_TREE_ROW_FOLDER) != 0 ? rel : parent_of(rel);
	}
	const dd_string root = rt_flow_root();
	dd_string rel = dd_string_make(NULL, 0);
	dd_string abs = dd_string_make(NULL, 0);
	bool free_name = false;
	for (size_t n = 1; n <= TREE_UNIQUE_MAX && !free_name; ++n)
	{
		dd_string name = dd_string_cstr("new-folder");
		if (n > 1)
		{
			ld_string_buf b = ld_string_buf_make(dd_arena_bytes(&t->call, 32));
			ld_string_buf_add(&b, dd_string_cstr("new-folder-"));
			ld_string_buf_add_u64(&b, (uint64_t)n);
			name = ld_string_buf_text(&b);
		}
		if (!join_rel(&t->call, parent, name, &rel) || !absolute_of(root, rel, &t->call, &abs)) return DD_NO_MEMORY;
		free_name = !exists_on_disk(abs);
	}
	if (!free_name) return DD_IO;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (sys_dir_create(to_sys(abs), &error) != DD_OK)
	{
		say(t, dd_string_cstr("The folder could not be created."), dd_string_make(NULL, 0), dd_string_make(NULL, 0));
		return DD_IO;
	}
	set_open(t, key_of(parent.len != 0 ? parent : root), true);
	t->cursor = key_of(rel);
	t->rename_key = t->cursor;
	return rt_disk_list();
}

// Moves the tree's own rows or copies files from outside into the folder under target_key.
static uint32_t drop_items(rt_tree_state* t, dd_view_string paths, uint64_t target_key)
{
	const dd_string root = rt_flow_root();
	if (paths.len == 0 || root.len == 0) return UI_EFFECT_NONE;
	const dd_string folder = drop_folder_of(t, target_key);
	if (all_inside(t, paths))
	{
		bool moved_any = false;
		dd_string last_rel = dd_string_make(NULL, 0);
		dd_string last_abs = dd_string_make(NULL, 0);
		for (size_t i = 0; i < paths.len; ++i)
		{
			dd_string rel;
			if (!relative_of(root, paths.p[i], &t->call, &rel)) continue;
			const bool is_folder = rel_is_folder(t, rel);
			if (!rt_tree_may_drop(rel, is_folder, folder)) continue;
			const dd_string name = leaf_of(rel);
			dd_string new_rel;
			dd_string new_abs;
			if (!join_rel(&t->call, folder, name, &new_rel) || !absolute_of(root, new_rel, &t->call, &new_abs))
				continue;
			if (exists_on_disk(new_abs))
			{
				say(t, dd_string_cstr("An item named '"), name, dd_string_cstr("' already exists there."));
				continue;
			}
			sys_transfer_options opts;
			memset(&opts, 0, sizeof opts);
			opts.fail_if_exists = true;
			sys_transfer_result out;
			dd_error error;
			memset(&out, 0, sizeof out);
			memset(&error, 0, sizeof error);
			if (sys_move_item(to_sys(paths.p[i]), to_sys(new_abs), &opts, &t->call, &out, &error) != DD_OK)
			{
				say(t, dd_string_cstr("'"), name, dd_string_cstr("' could not be moved."));
				continue;
			}
			retarget_documents(t, paths.p[i], new_abs);
			rekey_open(t, rel, new_rel);
			last_rel = new_rel;
			last_abs = new_abs;
			moved_any = true;
		}
		if (!moved_any) return UI_EFFECT_NONE;
		set_open(t, key_of(folder.len != 0 ? folder : root), true);
		t->cursor = key_of(last_rel);
		(void)rt_disk_list();
		refresh_repo_status(last_abs);
		return UI_EFFECT_MOVE;
	}
	bool copied_any = false;
	bool skipped_folder = false;
	dd_string last_abs = dd_string_make(NULL, 0);
	for (size_t i = 0; i < paths.len; ++i)
	{
		sys_file_info info;
		dd_error error;
		memset(&info, 0, sizeof info);
		memset(&error, 0, sizeof error);
		if (sys_path_info(to_sys(paths.p[i]), &info, &error) != DD_OK) continue;
		if (info.kind == SYS_KIND_DIRECTORY)
		{
			skipped_folder = true;
			continue;
		}
		const dd_string name = rt_path_leaf(paths.p[i]);
		dd_string new_rel;
		dd_string new_abs;
		if (!join_rel(&t->call, folder, name, &new_rel) || !absolute_of(root, new_rel, &t->call, &new_abs)) continue;
		if (exists_on_disk(new_abs))
		{
			say(t, dd_string_cstr("A file named '"), name, dd_string_cstr("' already exists there."));
			continue;
		}
		sys_transfer_options opts;
		memset(&opts, 0, sizeof opts);
		opts.fail_if_exists = true;
		sys_transfer_result out;
		memset(&out, 0, sizeof out);
		memset(&error, 0, sizeof error);
		if (sys_copy_file(to_sys(paths.p[i]), to_sys(new_abs), &opts, &t->call, &out, &error) != DD_OK)
		{
			say(t, dd_string_cstr("Failed to copy '"), name, dd_string_cstr("'."));
			continue;
		}
		last_abs = new_abs;
		copied_any = true;
	}
	if (skipped_folder)
		say(t, dd_string_cstr("Folders from outside are not copied."), dd_string_make(NULL, 0),
		    dd_string_make(NULL, 0));
	if (!copied_any) return UI_EFFECT_NONE;
	set_open(t, key_of(folder.len != 0 ? folder : root), true);
	(void)rt_disk_list();
	refresh_repo_status(last_abs);
	return UI_EFFECT_COPY;
}

uint32_t rt_tree_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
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
	case UI_EV_RENAME: rt_tree_rename(e->item, e->in.text); return UI_DONE;
	case UI_EV_CONTEXT:
		t->cursor = e->item;
		rt_flow_set_focus(RT_FOCUS_LIST);
		if (view != NULL) rt_menu_open_side(view, RT_SIDE_FILES, e->item, e->in.point);
		return UI_DONE;
	case UI_Q_DRAG: return on_drag(t, reply);
	case UI_Q_DROP:
		if (reply == NULL) return UI_DEFAULT;
		ui_reply_effect(reply, drop_effect(t, e->in.drop.paths, e->item));
		return UI_ANSWERED;
	case UI_EV_DROP:
	{
		const uint32_t effect = drop_items(t, e->in.drop.paths, e->item);
		if (reply != NULL)
		{
			ui_reply_effect(reply, effect);
			return UI_ANSWERED;
		}
		return UI_DONE;
	}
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

dd_status rt_tree_rename_target(void)
{
	rt_tree_state* t = tree();
	const size_t row = find_row(t, t->cursor);
	if (row == SIZE_MAX || (t->rows[row].flags & RT_TREE_ROW_ROOT) != 0) return DD_NOT_FOUND;
	return start_rename(t->cursor);
}

dd_status rt_tree_new_folder(void)
{
	return new_folder(tree());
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
	if (!rt_tree_target(&abs, &folder)) return DD_NOT_FOUND;
	dd_error error;
	memset(&error, 0, sizeof error);
	return sys_reveal_path(abs, &error);
}

dd_status rt_tree_copy_target_path(bool relative)
{
	dd_string abs;
	bool folder;
	if (!rt_tree_target(&abs, &folder)) return DD_NOT_FOUND;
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
	rt_tree_state* t = tree();
	reset_call(t);
	const dd_string root = rt_flow_root();
	if (root.len == 0 || path.len == 0) return;
	const bool at_root = rt_path_compare(root, path) == 0;
	dd_string rel = {0};
	if (!at_root && !relative_of(root, path, &t->call, &rel)) return;
	t->collapsed_root = 0;
	const listing l = listing_now();
	// The folders above it open, and a lazy one is read first, as C++ expand_path_to and list_folder do
	for (size_t k = 0; k < rel.len; ++k)
	{
		if (rel.p[k] != '/') continue;
		const dd_string ancestor = dd_string_make(rel.p, k);
		set_open(t, key_of(ancestor), true);
		for (size_t i = 0; i < l.count; ++i)
			if ((l.recs[i].flags & RT_WORKSPACE_ENTRY_LAZY) != 0 && equal_bytes(rec_path(&l, i), ancestor))
			{
				(void)rt_disk_expand(ancestor);
				break;
			}
	}
	const uint64_t key = key_of(at_root ? root : rel);
	t->cursor = key;
	t->reveal_key = key;
	rt_sidebar_view* v = side_view();
	v->files.items.focus = key;
	v->files.items.anchor = key;
	if (ui_view_shown(&v->view)) ui_reveal(&v->view, RT_SIDE_FILES, key);
	rt_flow_invalidate(RT_INVALID_LISTS);
}

// Whether the stem of name (its part before the first dot) is a device name Windows reserves (C++ is_reserved_device_name).
static bool reserved_device(dd_string name)
{
	size_t stem = 0;
	while (stem < name.len && name.p[stem] != '.') ++stem;
	const dd_string word = dd_string_make(name.p, stem);
	if (equal_upper(word, "CON") || equal_upper(word, "PRN") || equal_upper(word, "AUX") || equal_upper(word, "NUL"))
		return true;
	return word.len == 4 && word.p[3] >= '1' && word.p[3] <= '9' &&
	       (equal_upper(dd_string_make(word.p, 3), "COM") || equal_upper(dd_string_make(word.p, 3), "LPT"));
}

bool rt_tree_is_valid_name(dd_string name)
{
	if (name.len == 0 || name.len > 255) return false;
	if ((name.len == 1 && name.p[0] == '.') || (name.len == 2 && name.p[0] == '.' && name.p[1] == '.')) return false;
	const uint8_t last = name.p[name.len - 1];
	if (last == '.' || last == ' ') return false;
	for (size_t i = 0; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		if (c < 0x20) return false;
		if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
			return false;
	}
	return !reserved_device(name);
}

bool rt_tree_may_drop(dd_string item, bool item_folder, dd_string folder)
{
	if (item.len == 0) return false;
	if (item_folder && is_under(item, folder, NULL)) return false;
	return rt_path_compare(parent_of(item), folder) != 0;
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
