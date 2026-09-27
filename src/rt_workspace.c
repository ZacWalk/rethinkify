// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_workspace.h"
#include "rt_sort.h"

#include "rt_app.h"
#include "rt_changes.h"
#include "rt_flow.h"
#include "rt_git.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_review.h"
#include "rt_seams.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/pool.h"
#include "libdesktop/text/compare.h"

#include <stdio.h>
#include <string.h>

#define RT_WORKSPACE_MAGIC UINT32_C(0x50535752)   /* RWSP: a repository table, a status batch or a run's repositories */
#define RT_WORKSPACE_LISTING UINT32_C(0x54534C52) /* RLST: the workspace's listing */
#define RT_WORKSPACE_LAYOUT 1u
#define RT_WORKSPACE_CHUNK (64 * 1024)
#define RT_WORKSPACE_PATH_BUF (8 * 1024)
#define RT_WORKSPACE_NONE SIZE_MAX
#define RT_WORKSPACE_GIT_TIMEOUT_MS 30000u

// ---- Paths and folders ------------------------------------------------------------------------------------------------------

// Whether an entry named name is in folder, as a file or a folder.
static bool entry_exists(const dd_string folder, const char* name)
{
	uint8_t block[RT_WORKSPACE_PATH_BUF];
	dd_arena scratch;
	dd_arena_init(&scratch, ld_slice_u8_make(block, sizeof block));
	dd_string path;
	if (rt_path_join(&scratch, folder, dd_string_cstr(name), &path) != DD_OK) return false;
	sys_path_state state;
	memset(&state, 0, sizeof state);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (sys_path_state_get(path, &state, &error) != DD_OK) return false;
	return state.presence == SYS_PRESENCE_FOUND;
}

bool rt_workspace_is_artifact_folder(const dd_string name)
{
	static const char* const skipped[] = {".git",    ".hg",         ".svn",   "node_modules", ".venv",
	                                      "venv",    "__pycache__", ".vs",    ".next",        ".nuxt",
	                                      ".gradle", "CMakeFiles",  "_deps",  "target",       "obj",
	                                      ".corext", ".coral",      ".cargo", ".cache",       "x64"};
	for (size_t i = 0; i < sizeof skipped / sizeof skipped[0]; ++i)
		if (txt_icmp(name, dd_string_cstr(skipped[i])) == 0) return true;
	return false;
}

bool rt_workspace_is_repository(const dd_string folder)
{
	if (folder.len == 0) return false;
	return entry_exists(folder, ".git") || entry_exists(folder, "CMakePresets.json") ||
	       entry_exists(folder, "CMakeUserPresets.json") || entry_exists(folder, "CMakeLists.txt") ||
	       entry_exists(folder, "Cargo.toml");
}

bool rt_workspace_is_repository_group(const dd_string folder)
{
	if (folder.len == 0 || rt_workspace_is_repository(folder)) return false;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_WORKSPACE_CHUNK);
	const dd_block* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	bool group = false;
	if (rt_listing(folder, &scratch, &listing, &error) == DD_OK)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; !group && i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0) continue;
			const dd_string name = sys_listing_name(listing, &entries[i]);
			if (rt_workspace_is_artifact_folder(name)) continue;
			dd_string child;
			if (rt_path_join(&scratch, folder, name, &child) != DD_OK) continue;
			group = rt_workspace_is_repository(child);
		}
	}
	rt_block_free(listing);
	dd_arena_free(&scratch);
	return group;
}

// ---- The repository table -----------------------------------------------------------------------------------------------------

// A repository's record in the table: refs into the block, and counts.
typedef struct repo_record
{
	dd_ref path;
	dd_ref name;
	dd_ref branch;
	dd_ref head_oid;
	dd_ref upstream;
	dd_ref error;
	dd_span files;   // rt_file_status records
	dd_span folders; // rt_folder_status records
	int32_t ahead;
	int32_t behind;
	uint32_t git;
	uint32_t known;
	uint32_t changed;
	uint32_t untracked;
	uint32_t file_count;
	uint32_t folder_count;
} repo_record;

typedef struct table_header
{
	dd_block block;
	uint32_t count;
	uint32_t partial;    // a status batch or a run's repositories: not a table of the workspace
	uint32_t generation; // the scan or status run the table answers
	uint32_t reserved;
	dd_span repos; // repo_record array
} table_header;

// A repository as a table is packed from. Its strings and arrays lie in the arena, or in the block they were read from.
typedef struct draft_repo
{
	dd_string path;
	dd_string name;
	bool git;
	bool known;
	dd_string branch;
	dd_string head_oid;
	dd_string upstream;
	dd_string error;
	int32_t ahead;
	int32_t behind;
	uint32_t changed;
	uint32_t untracked;
	const rt_status_file* files;
	size_t file_count;
	const rt_status_folder* folders;
	size_t folder_count;
} draft_repo;

typedef struct table_draft
{
	const draft_repo* repos;
	size_t count;
	bool partial;
	uint32_t generation;
} table_draft;

static void layout_table(dd_packer* p, const void* draft)
{
	const table_draft* t = draft;
	const dd_ref head = dd_pack_space(p, sizeof(table_header), _Alignof(table_header));
	const dd_span recs = dd_pack_array(p, t->count, sizeof(repo_record), _Alignof(repo_record));
	table_header* hdr = dd_packer_at(p, head);
	repo_record* slots = dd_packer_records(p, recs);
	if (hdr != NULL)
	{
		hdr->count = (uint32_t)t->count;
		hdr->partial = t->partial ? 1u : 0u;
		hdr->generation = t->generation;
		hdr->repos = recs;
	}
	for (size_t i = 0; i < t->count; ++i)
	{
		const draft_repo* r = &t->repos[i];
		repo_record rec;
		memset(&rec, 0, sizeof rec);
		rec.path = dd_pack_string(p, r->path);
		rec.name = dd_pack_string(p, r->name);
		rec.branch = dd_pack_string(p, r->branch);
		rec.head_oid = dd_pack_string(p, r->head_oid);
		rec.upstream = dd_pack_string(p, r->upstream);
		rec.error = dd_pack_string(p, r->error);
		rec.ahead = r->ahead;
		rec.behind = r->behind;
		rec.git = r->git ? 1u : 0u;
		rec.known = r->known ? 1u : 0u;
		rec.changed = r->changed;
		rec.untracked = r->untracked;
		rec.file_count = (uint32_t)r->file_count;
		rec.folder_count = (uint32_t)r->folder_count;

		rec.files = dd_pack_array(p, r->file_count, sizeof(rt_file_status), _Alignof(rt_file_status));
		rt_file_status* files = dd_packer_records(p, rec.files);
		for (size_t f = 0; f < r->file_count; ++f)
		{
			rt_file_status out;
			out.path = dd_pack_string(p, r->files[f].path);
			out.code = r->files[f].code;
			out.added = r->files[f].added;
			out.removed = r->files[f].removed;
			if (files != NULL) files[f] = out;
		}

		rec.folders = dd_pack_array(p, r->folder_count, sizeof(rt_folder_status), _Alignof(rt_folder_status));
		rt_folder_status* folders = dd_packer_records(p, rec.folders);
		for (size_t f = 0; f < r->folder_count; ++f)
		{
			rt_folder_status out;
			out.path = dd_pack_string(p, r->folders[f].path);
			out.files = r->folders[f].files;
			out.added = r->folders[f].added;
			out.removed = r->folders[f].removed;
			if (folders != NULL) folders[f] = out;
		}
		if (slots != NULL) slots[i] = rec;
	}
}

static dd_status pack_table(const table_draft* draft, const dd_block** out)
{
	*out = rt_pack(layout_table, draft, RT_WORKSPACE_MAGIC, RT_WORKSPACE_LAYOUT);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

static const repo_record* record_at(const dd_block* table, const size_t index)
{
	if (table == NULL) return NULL;
	const table_header* hdr = (const table_header*)table;
	size_t count = 0;
	const repo_record* recs = dd_block_array(table, hdr->repos, sizeof *recs, _Alignof(repo_record), &count);
	return index < count ? &recs[index] : NULL;
}

static const dd_block* current_table(void)
{
	return rt_state()->workspace.repos;
}

static int32_t compare_bytes(const dd_string a, const dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int32_t c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	if (c != 0) return c;
	return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

bool rt_workspace_repo_at(const size_t index, rt_repo* out)
{
	const dd_block* table = current_table();
	const repo_record* rec = record_at(table, index);
	if (rec == NULL) return false;
	out->path = dd_block_string(table, rec->path);
	out->name = dd_block_string(table, rec->name);
	out->git = rec->git != 0;
	out->files = rec->file_count;
	out->changed = rec->changed;
	return true;
}

bool rt_workspace_repo_status(const size_t index, rt_repo_status* out)
{
	const dd_block* table = current_table();
	const repo_record* rec = record_at(table, index);
	if (rec == NULL) return false;
	out->known = rec->known != 0;
	out->branch = dd_block_string(table, rec->branch);
	out->head_oid = dd_block_string(table, rec->head_oid);
	out->upstream = dd_block_string(table, rec->upstream);
	out->error = dd_block_string(table, rec->error);
	out->ahead = rec->ahead;
	out->behind = rec->behind;
	out->changed = rec->changed;
	out->untracked = rec->untracked;
	return true;
}

// Git's own lookup: the entry of the path, or of the untracked folder that holds it.
// The status entries of a repository's last status run, in the table's order: their number, and the entry at file.
size_t rt_workspace_status_count(const size_t index)
{
	const dd_block* table = current_table();
	const repo_record* rec = record_at(table, index);
	if (rec == NULL) return 0;
	size_t count = 0;
	(void)dd_block_array(table, rec->files, sizeof(rt_file_status), _Alignof(rt_file_status), &count);
	return count;
}

bool rt_workspace_status_at(const size_t index, const size_t file, dd_string* path, uint32_t* code)
{
	const dd_block* table = current_table();
	const repo_record* rec = record_at(table, index);
	if (rec == NULL) return false;
	size_t count = 0;
	const rt_file_status* files = dd_block_array(table, rec->files, sizeof *files, _Alignof(rt_file_status), &count);
	if (files == NULL || file >= count) return false;
	*path = dd_block_string(table, files[file].path);
	*code = files[file].code;
	return true;
}

bool rt_workspace_file_status(const size_t index, const dd_string path, rt_file_status* out)
{
	const dd_block* table = current_table();
	const repo_record* rec = record_at(table, index);
	if (rec == NULL) return false;
	size_t count = 0;
	const rt_file_status* files = dd_block_array(table, rec->files, sizeof *files, _Alignof(rt_file_status), &count);
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int32_t c = compare_bytes(dd_block_string(table, files[mid].path), path);
		if (c == 0)
		{
			*out = files[mid];
			return true;
		}
		if (c < 0) lo = mid + 1;
		else hi = mid;
	}
	for (size_t i = 0; i < count; ++i)
	{
		if (files[i].code != 'U') continue;
		const dd_string folder = dd_block_string(table, files[i].path);
		if (folder.len == 0 || folder.p[folder.len - 1] != '/') continue;
		if (path.len > folder.len && memcmp(path.p, folder.p, folder.len) == 0)
		{
			*out = files[i];
			return true;
		}
	}
	return false;
}

bool rt_workspace_folder_status(const size_t index, const dd_string path, rt_folder_status* out)
{
	const dd_block* table = current_table();
	const repo_record* rec = record_at(table, index);
	if (rec == NULL) return false;
	size_t count = 0;
	const rt_folder_status* folders = dd_block_array(table, rec->folders, sizeof *folders, _Alignof(rt_folder_status),
	                                                 &count);
	for (size_t i = 0; i < count; ++i)
	{
		if (compare_bytes(dd_block_string(table, folders[i].path), path) != 0) continue;
		*out = folders[i];
		return true;
	}
	return false;
}

uint32_t rt_workspace_repo_index_of(const dd_string path)
{
	uint32_t best = RT_WORKSPACE_NO_REPO;
	size_t best_length = 0;
	const dd_block* table = current_table();
	const size_t count = rt_state()->workspace.repo_count;
	for (size_t i = 0; i < count; ++i)
	{
		const repo_record* rec = record_at(table, i);
		if (rec == NULL) continue;
		const dd_string repo = dd_block_string(table, rec->path);
		if (repo.len > best_length && rt_path_contains(repo, path))
		{
			best = (uint32_t)i;
			best_length = repo.len;
		}
	}
	return best;
}

bool rt_workspace_repo_of(const dd_string path, rt_repo* out)
{
	const uint32_t index = rt_workspace_repo_index_of(path);
	return index != RT_WORKSPACE_NO_REPO && rt_workspace_repo_at(index, out);
}

// ---- Scans -----------------------------------------------------------------------------------------------------------------------

// A repository a scan found: its path, and its name as the tree shows it.
typedef struct found_repo
{
	dd_string path;
	dd_string name;
} found_repo;

static dd_status add_found(found_repo** list, size_t* count, size_t* cap, dd_arena* arena, found_repo item)
{
	if (*count == *cap)
	{
		const size_t next = *cap == 0 ? 16 : *cap * 2;
		found_repo* grown = dd_arena_array(arena, next, sizeof *grown, _Alignof(found_repo));
		if (grown == NULL) return DD_NO_MEMORY;
		if (*count != 0) memcpy(grown, *list, *count * sizeof *grown);
		*list = grown;
		*cap = next;
	}
	(*list)[(*count)++] = item;
	return DD_OK;
}

// The repositories directly in group (a folder that is not one), named "group/name", into the list.
static dd_status find_in_group(const dd_string group, const dd_string group_name, const bool git_only, dd_arena* arena,
                               found_repo** list, size_t* count, size_t* cap)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_block* listing = NULL;
	if (rt_listing(group, arena, &listing, &error) != DD_OK) return DD_OK;
	size_t n = 0;
	const sys_entry* entries = sys_listing_entries(listing, &n);
	dd_status status = DD_OK;
	for (size_t i = 0; status == DD_OK && i < n; ++i)
	{
		if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0) continue;
		const dd_string name = sys_listing_name(listing, &entries[i]);
		if (rt_workspace_is_artifact_folder(name)) continue;
		dd_string path;
		status = rt_path_join(arena, group, name, &path);
		if (status != DD_OK || !(git_only ? entry_exists(path, ".git") : rt_workspace_is_repository(path))) continue;
		const dd_slice_u8 joined = dd_arena_bytes(arena, group_name.len + 1 + name.len);
		if (joined.p == NULL)
		{
			status = DD_NO_MEMORY;
			break;
		}
		memcpy(joined.p, group_name.p, group_name.len);
		joined.p[group_name.len] = '/';
		memcpy(joined.p + group_name.len + 1, name.p, name.len);
		status = add_found(list, count, cap, arena, (found_repo){path, ld_string_make(joined.p, joined.len)});
	}
	rt_block_free(listing);
	return status;
}

// A Git root stands alone. Build markers describe projects, and do not hide Git checkouts below them.
static dd_status find_repositories(const dd_string root, dd_arena* arena, found_repo** out, size_t* count)
{
	found_repo* list = NULL;
	size_t cap = 0;
	dd_status status = DD_OK;
	*count = 0;
	*out = NULL;
	if (root.len == 0) return DD_OK;

	const bool root_git = entry_exists(root, ".git");
	const bool root_project = root_git || rt_workspace_is_repository(root);
	if (root_project)
	{
		const dd_string name = dd_arena_string(arena, rt_path_leaf(root));
		const dd_string path = dd_arena_string(arena, root);
		if (name.p == NULL || path.p == NULL) return DD_NO_MEMORY;
		status = add_found(&list, count, &cap, arena, (found_repo){path, name});
		if (status != DD_OK || root_git)
		{
			*out = list;
			return status;
		}
	}

	const dd_block* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (rt_listing(root, arena, &listing, &error) != DD_OK)
	{
		*out = list;
		return DD_OK;
	}
	size_t n = 0;
	const sys_entry* entries = sys_listing_entries(listing, &n);
	for (size_t i = 0; status == DD_OK && i < n; ++i)
	{
		if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0) continue;
		const dd_string folder_name = sys_listing_name(listing, &entries[i]);
		if (rt_workspace_is_artifact_folder(folder_name)) continue;
		dd_string folder;
		status = rt_path_join(arena, root, folder_name, &folder);
		if (status != DD_OK) break;
		const bool git = entry_exists(folder, ".git");
		const bool project = git || (!root_project && rt_workspace_is_repository(folder));
		if (project)
		{
			const dd_string name = dd_arena_string(arena, folder_name);
			if (name.p == NULL)
			{
				status = DD_NO_MEMORY;
				break;
			}
			status = add_found(&list, count, &cap, arena, (found_repo){folder, name});
			if (status != DD_OK || git) continue;
		}
		status = find_in_group(folder, folder_name, root_project || project, arena, &list, count, &cap);
	}
	rt_block_free(listing);
	if (status != DD_OK) return status;

	// Name order, case-insensitive: insertion sort keeps the list stable, and a workspace holds few repositories
	for (size_t i = 1; i < *count; ++i)
	{
		const found_repo item = list[i];
		size_t j = i;
		while (j > 0 && txt_icmp(list[j - 1].name, item.name) > 0)
		{
			list[j] = list[j - 1];
			--j;
		}
		list[j] = item;
	}
	*out = list;
	return DD_OK;
}

dd_status rt_workspace_scan(const dd_string root)
{
	rt_workspace_state* ws = &rt_state()->workspace;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_WORKSPACE_CHUNK);

	found_repo* found = NULL;
	size_t count = 0;
	dd_status status = find_repositories(root, &scratch, &found, &count);

	draft_repo* drafts = dd_arena_array(&scratch, count, sizeof *drafts, _Alignof(draft_repo));
	if (status == DD_OK && count != 0 && drafts == NULL) status = DD_NO_MEMORY;
	for (size_t i = 0; status == DD_OK && i < count; ++i)
	{
		memset(&drafts[i], 0, sizeof drafts[i]);
		drafts[i].path = found[i].path;
		drafts[i].name = found[i].name;
		drafts[i].git = entry_exists(found[i].path, ".git");
	}

	const dd_block* table = NULL;
	if (status == DD_OK)
	{
		const table_draft t = {drafts, count, false, ws->generation + 1};
		status = pack_table(&t, &table);
	}
	if (status == DD_OK)
	{
		// The root is copied before the text it may be a view of is freed
		dd_arena text;
		dd_arena_init_growable(&text, rt_alloc(), RT_WORKSPACE_CHUNK);
		const dd_string copy = dd_arena_string(&text, root);
		if (copy.p == NULL && root.len != 0)
		{
			dd_arena_free(&text);
			status = DD_NO_MEMORY;
		}
		else
		{
			dd_arena_free(&ws->text);
			ws->text = text;
			ws->root = copy;
		}
	}
	if (status == DD_OK)
	{
		rt_block_free(ws->repos);
		ws->repos = table;
		ws->repo_count = count;
		ws->generation += 1;
	}
	else
	{
		rt_block_free(table);
	}
	dd_arena_free(&scratch);
	return status;
}

void rt_workspace_reset(void)
{
	rt_workspace_state* ws = &rt_state()->workspace;
	ws->status_again = false;
	rt_block_free(ws->repos);
	ws->repos = NULL;
	ws->repo_count = 0;
	rt_workspace_set_files(NULL);
	dd_arena_free(&ws->text);
	dd_arena_init_growable(&ws->text, rt_alloc(), RT_WORKSPACE_CHUNK);
	ws->root = ld_string_make(NULL, 0);
	// A run in flight answers the table it read, which is gone: its result is dropped
	ws->generation += 1;
}

// ---- Reading git status -----------------------------------------------------------------------------------------------------

static bool starts_with(const dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && memcmp(text.p, prefix, n) == 0;
}

static dd_string text_from(const dd_string text, const size_t off)
{
	return ld_string_make(text.p + off, text.len - off);
}

static dd_string text_sub(const dd_string text, const size_t off, const size_t len)
{
	return ld_string_make(text.p + off, len);
}

static size_t index_of(const dd_string text, const uint8_t c, const size_t from)
{
	for (size_t i = from; i < text.len; ++i)
		if (text.p[i] == c) return i;
	return RT_WORKSPACE_NONE;
}

// The last '/' before index before, or none.
static ptrdiff_t last_slash_before(const dd_string path, const size_t before)
{
	for (size_t i = before; i-- > 0;)
		if (path.p[i] == '/') return (ptrdiff_t)i;
	return -1;
}

// git's count of a number field: the digits after an optional sign, zero when there are none or they overflow
// (workspace.cpp's parse_count). The sign is dropped, so a removal reads as a positive count.
static int32_t parse_count(dd_string text)
{
	if (text.len != 0 && (text.p[0] == '+' || text.p[0] == '-')) text = text_from(text, 1);
	int64_t value = 0;
	size_t i = 0;
	for (; i < text.len && text.p[i] >= '0' && text.p[i] <= '9'; ++i)
	{
		value = value * 10 + (text.p[i] - '0');
		if (value > INT32_MAX) return 0;
	}
	return i == 0 ? 0 : (int32_t)value;
}

// The text after a number of space-separated fields; empty when there are fewer.
static dd_string after_fields(dd_string text, const int32_t fields)
{
	for (int32_t i = 0; i < fields; ++i)
	{
		const size_t space = index_of(text, ' ', 0);
		if (space == RT_WORKSPACE_NONE) return ld_string_make(NULL, 0);
		text = text_from(text, space + 1);
	}
	return text;
}

// What a row shows of an entry's two status letters: the working tree's where it changed, else the index's.
static uint32_t entry_code(const dd_string text)
{
	if (text.len < 4) return 'M';
	const uint8_t code = text.p[3] != '.' ? text.p[3] : text.p[2];
	return code == '.' ? 'M' : code;
}

static dd_status copy_text(dd_arena* arena, const dd_string text, dd_string* out)
{
	if (text.len == 0)
	{
		*out = ld_string_make(NULL, 0);
		return DD_OK;
	}
	const dd_string copy = dd_arena_string(arena, text);
	if (copy.p == NULL) return DD_NO_MEMORY;
	*out = copy;
	return DD_OK;
}

dd_status rt_status_unquote(const dd_string text, dd_arena* arena, dd_string* out)
{
	if (text.len < 2 || text.p[0] != '"' || text.p[text.len - 1] != '"') return copy_text(arena, text, out);

	const uint8_t* in = text.p + 1;
	const size_t n = text.len - 2;
	if (n == 0)
	{
		*out = ld_string_make(NULL, 0);
		return DD_OK;
	}
	const dd_slice_u8 buf = dd_arena_bytes(arena, n);
	if (buf.p == NULL) return DD_NO_MEMORY;
	size_t o = 0;
	for (size_t i = 0; i < n; ++i)
	{
		if (in[i] != '\\' || i + 1 == n)
		{
			buf.p[o++] = in[i];
			continue;
		}
		const uint8_t c = in[++i];
		if (c >= '0' && c <= '7')
		{
			// Three octal digits: one byte of the path's UTF-8
			uint32_t value = 0;
			for (int32_t k = 0; k < 3 && i < n && in[i] >= '0' && in[i] <= '7'; ++k, ++i)
				value = value * 8 + (uint32_t)(in[i] - '0');
			--i;
			buf.p[o++] = (uint8_t)value;
			continue;
		}
		switch (c)
		{
		case 't': buf.p[o++] = '\t'; break;
		case 'n': buf.p[o++] = '\n'; break;
		case 'r': buf.p[o++] = '\r'; break;
		case 'a': buf.p[o++] = '\a'; break;
		case 'b': buf.p[o++] = '\b'; break;
		case 'f': buf.p[o++] = '\f'; break;
		case 'v': buf.p[o++] = '\v'; break;
		default: buf.p[o++] = c; break;
		}
	}
	*out = ld_string_make(buf.p, o);
	return DD_OK;
}

static dd_status push_file(rt_status_file** list, size_t* count, size_t* cap, dd_arena* arena, rt_status_file item)
{
	if (*count == *cap)
	{
		const size_t next = *cap == 0 ? 64 : *cap * 2;
		rt_status_file* grown = dd_arena_grow(arena, *list, *cap * sizeof **list, next * sizeof **list,
		                                      _Alignof(rt_status_file));
		if (grown == NULL) return DD_NO_MEMORY;
		*list = grown;
		*cap = next;
	}
	(*list)[(*count)++] = item;
	return DD_OK;
}

dd_status rt_status_parse_line(rt_status_draft* draft, dd_string text, dd_arena* arena)
{
	if (text.len != 0 && text.p[text.len - 1] == '\r') text.len -= 1;

	if (starts_with(text, "# branch.head ")) return copy_text(arena, text_from(text, 14), &draft->branch);
	if (starts_with(text, "# branch.oid "))
	{
		const dd_string oid = text_from(text, 13);
		if (dd_string_eq(oid, dd_string_cstr("(initial)")))
		{
			draft->head_oid = ld_string_make(NULL, 0);
			return DD_OK;
		}
		return copy_text(arena, oid, &draft->head_oid);
	}
	if (starts_with(text, "# branch.upstream ")) return copy_text(arena, text_from(text, 18), &draft->upstream);
	if (starts_with(text, "# branch.ab "))
	{
		const dd_string counts = text_from(text, 12);
		const size_t space = index_of(counts, ' ', 0);
		draft->ahead = parse_count(space == RT_WORKSPACE_NONE ? counts : text_sub(counts, 0, space));
		if (space != RT_WORKSPACE_NONE) draft->behind = parse_count(text_from(counts, space + 1));
		return DD_OK;
	}

	// Ordinary changes, renames and copies, and unmerged paths; then untracked files
	if (text.len >= 2 && text.p[1] == ' ' && (text.p[0] == '1' || text.p[0] == '2' || text.p[0] == 'u'))
	{
		const uint8_t kind = text.p[0];
		++draft->changed;
		dd_string path = after_fields(text, kind == '1' ? 8 : kind == '2' ? 9 : 10);
		// A rename gives its path, then a tab, then the path it had
		if (kind == '2')
		{
			const size_t tab = index_of(path, '\t', 0);
			if (tab != RT_WORKSPACE_NONE) path = text_sub(path, 0, tab);
		}
		if (path.len == 0) return DD_OK;
		rt_status_file item;
		memset(&item, 0, sizeof item);
		item.code = kind == 'u' ? '!' : entry_code(text);
		item.added = -1;
		item.removed = -1;
		dd_status status = rt_status_unquote(path, arena, &item.path);
		if (status != DD_OK) return status;
		return push_file(&draft->files, &draft->file_count, &draft->file_cap, arena, item);
	}
	if (starts_with(text, "? "))
	{
		++draft->untracked;
		rt_status_file item;
		memset(&item, 0, sizeof item);
		item.code = 'U';
		item.added = -1;
		item.removed = -1;
		dd_status status = rt_status_unquote(text_from(text, 2), arena, &item.path);
		if (status != DD_OK) return status;
		return push_file(&draft->files, &draft->file_count, &draft->file_cap, arena, item);
	}
	return DD_OK;
}

dd_status rt_status_count_line(rt_status_draft* draft, const dd_string text, dd_arena* arena)
{
	const size_t first = index_of(text, '\t', 0);
	if (first == RT_WORKSPACE_NONE) return DD_OK;
	const size_t second = index_of(text, '\t', first + 1);
	if (second == RT_WORKSPACE_NONE) return DD_OK;

	const dd_string added = text_sub(text, 0, first);
	const dd_string removed = text_sub(text, first + 1, second - first - 1);
	rt_status_file item;
	memset(&item, 0, sizeof item);
	item.code = 'M';
	item.added = dd_string_eq(added, dd_string_cstr("-")) ? -1 : parse_count(added);
	item.removed = dd_string_eq(removed, dd_string_cstr("-")) ? -1 : parse_count(removed);
	dd_status status = rt_status_unquote(text_from(text, second + 1), arena, &item.path);
	if (status != DD_OK) return status;
	return push_file(&draft->counts, &draft->count_count, &draft->count_cap, arena, item);
}

static int32_t compare_files(const void* a, const void* b)
{
	return compare_bytes(((const rt_status_file*)a)->path, ((const rt_status_file*)b)->path);
}

static int32_t compare_folders(const void* a, const void* b)
{
	return compare_bytes(((const rt_status_folder*)a)->path, ((const rt_status_folder*)b)->path);
}

// The index of the first file whose path is not before path.
static size_t lower_bound_file(const rt_status_file* files, const size_t count, const dd_string path)
{
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (compare_bytes(files[mid].path, path) < 0) lo = mid + 1;
		else hi = mid;
	}
	return lo;
}

// The folders above a path, its own included, as ends: the length of each folder's path, nearest first. The last one is
// zero, the repository's own folder; the walk ends there.
static ptrdiff_t first_folder_end(const dd_string path)
{
	if (path.len != 0 && path.p[path.len - 1] == '/') return (ptrdiff_t)path.len - 1;
	return last_slash_before(path, path.len);
}

dd_status rt_status_finish(rt_status_draft* draft, dd_arena* arena)
{
	if (draft->file_count > 1) rt_sort(draft->files, draft->file_count, sizeof *draft->files, compare_files);
	for (size_t c = 0; c < draft->count_count; ++c)
	{
		const rt_status_file* count = &draft->counts[c];
		const size_t i = lower_bound_file(draft->files, draft->file_count, count->path);
		if (i < draft->file_count && compare_bytes(draft->files[i].path, count->path) == 0)
		{
			draft->files[i].added = count->added;
			draft->files[i].removed = count->removed;
		}
	}

	// Each file adds itself to every folder above it, the repository's own included: a folder is named by its path
	// without its trailing '/', and the repository's by the empty path
	size_t touches = 0;
	for (size_t f = 0; f < draft->file_count; ++f)
	{
		const dd_string path = draft->files[f].path;
		for (ptrdiff_t end = first_folder_end(path);; end = last_slash_before(path, (size_t)end))
		{
			++touches;
			if (end <= 0) break;
		}
	}
	rt_status_folder* folders = NULL;
	if (touches != 0)
	{
		folders = dd_arena_array(arena, touches, sizeof *folders, _Alignof(rt_status_folder));
		if (folders == NULL) return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t f = 0; f < draft->file_count; ++f)
	{
		const rt_status_file* file = &draft->files[f];
		const uint32_t added = file->added > 0 ? (uint32_t)file->added : 0;
		const uint32_t removed = file->removed > 0 ? (uint32_t)file->removed : 0;
		for (ptrdiff_t end = first_folder_end(file->path);; end = last_slash_before(file->path, (size_t)end))
		{
			const size_t len = end < 0 ? 0 : (size_t)end;
			folders[n++] = (rt_status_folder){text_sub(file->path, 0, len), 1, added, removed};
			if (end <= 0) break;
		}
	}
	if (n > 1) rt_sort(folders, n, sizeof *folders, compare_folders);
	size_t out = 0;
	for (size_t i = 0; i < n; ++i)
	{
		if (out != 0 && compare_bytes(folders[out - 1].path, folders[i].path) == 0)
		{
			folders[out - 1].files += folders[i].files;
			folders[out - 1].added += folders[i].added;
			folders[out - 1].removed += folders[i].removed;
			continue;
		}
		folders[out++] = folders[i];
	}
	draft->folders = folders;
	draft->folder_count = out;
	return DD_OK;
}

// The lines of one git run, read into the draft as they arrive.
typedef struct line_sink
{
	rt_status_draft* draft;
	dd_arena* arena;
	dd_status status;
	dd_string diagnostic;
} line_sink;

static void status_line(void* ctx, const dd_string line)
{
	line_sink* sink = ctx;
	if (sink->status == DD_OK) sink->status = rt_status_parse_line(sink->draft, line, sink->arena);
}

static void count_line(void* ctx, const dd_string line)
{
	line_sink* sink = ctx;
	if (sink->status == DD_OK) sink->status = rt_status_count_line(sink->draft, line, sink->arena);
}

static void diagnostic_line(void* ctx, const dd_string line)
{
	line_sink* sink = ctx;
	if (sink->status != DD_OK || sink->diagnostic.len != 0 || line.len == 0) return;
	sink->status = copy_text(sink->arena, ld_string_sub(line, 0, line.len > 240 ? 240 : line.len), &sink->diagnostic);
}

// Runs git with args in folder, its lines going to on_line.
static dd_status run_git(const dd_string git, const dd_string folder, const dd_slice_string args,
                         void (*on_line)(void* ctx, dd_string line), line_sink* sink, dd_arena* scratch, int32_t* code,
                         dd_error* error)
{
	const dd_view_string view = {args.p, args.len};
	rt_proc_request request;
	memset(&request, 0, sizeof request);
	request.program = git;
	request.args = view;
	request.folder = folder;
	request.on_line = on_line;
	request.ctx = sink;
	request.timeout_ms = RT_WORKSPACE_GIT_TIMEOUT_MS;
	if (on_line == status_line) request.on_error_line = diagnostic_line;
	const rt_seams* seams = rt_seams_get();
	*code = -1;
	return seams->run_process(seams->ctx, &request, scratch, code, error);
}

static dd_status status_failure(rt_status_draft* draft, dd_arena* arena, dd_string message)
{
	memset(draft, 0, sizeof *draft);
	return copy_text(arena, message, &draft->error);
}

dd_status rt_workspace_read_status(const dd_string git, const dd_string repo, dd_arena* arena, dd_arena* scratch,
                                   rt_status_draft* draft, bool* known)
{
	memset(draft, 0, sizeof *draft);
	*known = false;
	if (git.len == 0) return status_failure(draft, arena, dd_string_cstr("Git executable not found."));

	// The status run: a run that did not start, or that git failed, leaves the repository unknown
	dd_slice_string args;
	dd_status status = rt_git_status_arguments(repo, arena, &args);
	if (status != DD_OK) return status;
	line_sink status_sink = {.draft = draft, .arena = arena};
	dd_error error = {0};
	int32_t code = -1;
	const dd_status started = run_git(git, repo, args, status_line, &status_sink, scratch, &code, &error);
	if (started == DD_NO_MEMORY) return DD_NO_MEMORY;
	if (status_sink.status == DD_NO_MEMORY) return DD_NO_MEMORY;
	if (started != DD_OK || code != 0 || status_sink.status != DD_OK)
	{
		if (started == DD_TIMEOUT) return status_failure(draft, arena, dd_string_cstr("Git status timed out."));
		if (status_sink.diagnostic.len != 0) return status_failure(draft, arena, status_sink.diagnostic);
		char message[96];
		if (started != DD_OK)
		{
			const dd_string why = error.text[0] != 0 ? dd_string_cstr(error.text) : dd_status_name(started);
			(void)snprintf(message, sizeof message, "Could not run Git status: %.*s", (int)why.len, (const char*)why.p);
		}
		else (void)snprintf(message, sizeof message, "Git status failed (exit code %" PRId32 ").", code);
		return status_failure(draft, arena, dd_string_cstr(message));
	}

	// The lines each file changed by, which git diff counts; the status stands even when that run fails. A repository with
	// no change to a tracked file has none to count, and most of a folder's repositories are such.
	if (draft->changed == 0)
	{
		status = rt_status_finish(draft, arena);
		*known = status == DD_OK;
		return status;
	}
	status = rt_git_numstat_arguments(repo, arena, &args);
	if (status != DD_OK) return status;
	line_sink count_sink = {.draft = draft, .arena = arena};
	int32_t counted = -1;
	const dd_status count_status = run_git(git, repo, args, count_line, &count_sink, scratch, &counted, NULL);
	if (count_status == DD_NO_MEMORY) return DD_NO_MEMORY;
	if (count_sink.status != DD_OK) return count_sink.status;
	// An unborn branch has no HEAD for numstat. Keep the paths, but not partial line counts.
	if (count_status != DD_OK || counted != 0) draft->count_count = 0;

	status = rt_status_finish(draft, arena);
	if (status != DD_OK) return status;
	*known = true;
	return DD_OK;
}

// ---- Status runs (RT_JOB_GIT) -------------------------------------------------------------------------------------------------

// Copies a record's status into d, its arrays made in arena. The strings stay views of the block they lie in.
static dd_status draft_status_of(const dd_block* block, const repo_record* rec, dd_arena* arena, draft_repo* d)
{
	d->known = rec->known != 0;
	d->branch = dd_block_string(block, rec->branch);
	d->head_oid = dd_block_string(block, rec->head_oid);
	d->upstream = dd_block_string(block, rec->upstream);
	d->error = dd_block_string(block, rec->error);
	d->ahead = rec->ahead;
	d->behind = rec->behind;
	d->changed = rec->changed;
	d->untracked = rec->untracked;

	size_t n = 0;
	const rt_file_status* files = dd_block_array(block, rec->files, sizeof *files, _Alignof(rt_file_status), &n);
	rt_status_file* out_files = n != 0 ? dd_arena_array(arena, n, sizeof *out_files, _Alignof(rt_status_file)) : NULL;
	if (n != 0 && out_files == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < n; ++i)
	{
		out_files[i].path = dd_block_string(block, files[i].path);
		out_files[i].code = files[i].code;
		out_files[i].added = files[i].added;
		out_files[i].removed = files[i].removed;
	}
	d->files = out_files;
	d->file_count = n;

	size_t m = 0;
	const rt_folder_status* folders = dd_block_array(block, rec->folders, sizeof *folders, _Alignof(rt_folder_status),
	                                                 &m);
	rt_status_folder* out_folders = m != 0 ? dd_arena_array(arena, m, sizeof *out_folders, _Alignof(rt_status_folder))
	                                       : NULL;
	if (m != 0 && out_folders == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < m; ++i)
	{
		out_folders[i].path = dd_block_string(block, folders[i].path);
		out_folders[i].files = folders[i].files;
		out_folders[i].added = folders[i].added;
		out_folders[i].removed = folders[i].removed;
	}
	d->folders = out_folders;
	d->folder_count = m;
	return DD_OK;
}

// Replaces the statuses of the repositories a batch read, keeping every other one as it is, and packs the table again.
static dd_status merge_batch(const dd_block* batch)
{
	rt_workspace_state* ws = &rt_state()->workspace;
	const dd_block* table = ws->repos;
	const size_t count = ws->repo_count;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_WORKSPACE_CHUNK);

	dd_status status = DD_OK;
	draft_repo* drafts = dd_arena_array(&arena, count, sizeof *drafts, _Alignof(draft_repo));
	if (count != 0 && drafts == NULL) status = DD_NO_MEMORY;
	for (size_t i = 0; status == DD_OK && i < count; ++i)
	{
		const repo_record* rec = record_at(table, i);
		if (rec == NULL)
		{
			status = DD_INVALID_ARGUMENT;
			break;
		}
		memset(&drafts[i], 0, sizeof drafts[i]);
		drafts[i].path = dd_block_string(table, rec->path);
		drafts[i].name = dd_block_string(table, rec->name);
		drafts[i].git = rec->git != 0;
		status = draft_status_of(table, rec, &arena, &drafts[i]);
	}

	size_t batch_count = 0;
	const table_header* header = (const table_header*)batch;
	const repo_record* batch_recs = dd_block_array(batch, header->repos, sizeof *batch_recs, _Alignof(repo_record),
	                                               &batch_count);
	for (size_t j = 0; status == DD_OK && j < batch_count; ++j)
	{
		const dd_string path = dd_block_string(batch, batch_recs[j].path);
		for (size_t i = 0; status == DD_OK && i < count; ++i)
		{
			if (compare_bytes(drafts[i].path, path) != 0) continue;
			status = draft_status_of(batch, &batch_recs[j], &arena, &drafts[i]);
			break;
		}
	}

	if (status == DD_OK)
	{
		const table_draft t = {drafts, count, false, ws->generation};
		const dd_block* next = NULL;
		status = pack_table(&t, &next);
		if (status == DD_OK)
		{
			// The drafts' views of the old table end here
			rt_block_free(table);
			ws->repos = next;
		}
	}
	dd_arena_free(&arena);
	return status;
}

// The status reads of a run: one repository each, all at once, each with its own arena.
typedef struct status_reads
{
	dd_string git;
	const dd_block* targets;
	const repo_record* recs;
	draft_repo* drafts;
	dd_arena* arenas;
	dd_status* statuses;
} status_reads;

static void read_target(void* ctx, const size_t index, const uint32_t participant)
{
	(void)participant;
	const status_reads* reads = ctx;
	draft_repo* d = &reads->drafts[index];
	memset(d, 0, sizeof *d);
	d->path = dd_block_string(reads->targets, reads->recs[index].path);
	d->git = true;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_WORKSPACE_CHUNK);
	rt_status_draft read;
	bool known = false;
	reads->statuses[index] = rt_workspace_read_status(reads->git, d->path, &reads->arenas[index], &scratch, &read,
	                                                  &known);
	d->known = known;
	d->branch = read.branch;
	d->head_oid = read.head_oid;
	d->upstream = read.upstream;
	d->error = read.error;
	d->ahead = read.ahead;
	d->behind = read.behind;
	d->changed = read.changed;
	d->untracked = read.untracked;
	d->files = read.files;
	d->file_count = read.file_count;
	d->folders = read.folders;
	d->folder_count = read.folder_count;
	dd_arena_free(&scratch);
}

// The job's work: reads the status of each repository its input names, and delivers the statuses as one batch.
static void status_work(void* ctx, const rt_ticket ticket)
{
	const rt_workspace_run* run = ctx;
	const dd_block* targets = run->input.block;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_WORKSPACE_CHUNK);
	size_t count = 0;
	const table_header* header = (const table_header*)targets;
	const repo_record* recs = dd_block_array(targets, header->repos, sizeof *recs, _Alignof(repo_record), &count);
	draft_repo* drafts = dd_arena_array(&arena, count, sizeof *drafts, _Alignof(draft_repo));
	dd_arena* arenas = dd_arena_array(&arena, count, sizeof *arenas, _Alignof(dd_arena));
	dd_status* statuses = dd_arena_array(&arena, count, sizeof *statuses, _Alignof(dd_status));
	dd_status status = count != 0 && (drafts == NULL || arenas == NULL || statuses == NULL) ? DD_NO_MEMORY : DD_OK;
	const size_t running = status == DD_OK ? count : 0;
	for (size_t i = 0; i < running; ++i) dd_arena_init_growable(&arenas[i], rt_alloc(), RT_WORKSPACE_CHUNK);
	status_reads reads = {run->git, targets, recs, drafts, arenas, statuses};
	sys_pool_run(&rt_state()->jobs.pool, read_target, &reads, running);
	for (size_t i = 0; status == DD_OK && i < running; ++i) status = statuses[i];

	const dd_block* batch = NULL;
	if (status == DD_OK)
	{
		const table_draft t = {drafts, count, true, run->generation};
		(void)pack_table(&t, &batch);
	}
	for (size_t i = 0; i < running; ++i) dd_arena_free(&arenas[i]);
	dd_arena_free(&arena);
	rt_job_deliver(&rt_state()->jobs, ticket, batch);
}

// Starts a status run of the git repositories named: every one when all, else the one at index. The run's repositories
// are packed into a table of its own, which the run's ring slot holds until the take.
static dd_status start_status(const bool all, const size_t index)
{
	rt_app* app = rt_state();
	rt_workspace_state* ws = &app->workspace;
	if (ws->repo_count == 0) return DD_OK;
	(void)rt_git_locate();
	const dd_string git = rt_git_executable();

	const dd_block* table = current_table();
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_WORKSPACE_CHUNK);
	draft_repo* drafts = dd_arena_array(&arena, ws->repo_count, sizeof *drafts, _Alignof(draft_repo));
	dd_status status = drafts == NULL ? DD_NO_MEMORY : DD_OK;
	size_t n = 0;
	for (size_t i = 0; status == DD_OK && i < ws->repo_count; ++i)
	{
		const repo_record* rec = record_at(table, i);
		if (rec == NULL || rec->git == 0 || (!all && i != index)) continue;
		memset(&drafts[n], 0, sizeof drafts[n]);
		drafts[n].path = dd_block_string(table, rec->path);
		drafts[n].git = true;
		++n;
	}
	if (status != DD_OK || n == 0)
	{
		dd_arena_free(&arena);
		return status;
	}

	const dd_block* targets = NULL;
	const table_draft t = {drafts, n, true, ws->generation};
	status = pack_table(&t, &targets);
	dd_arena_free(&arena);
	if (status != DD_OK) return status;

	rt_workspace_run* run = &ws->runs[ws->started % RT_JOB_QUEUE_MAX];
	// The run started RT_JOB_QUEUE_MAX runs ago still holds the slot until its take: this run is refused, nothing is overwritten
	if (!rt_input_is_free(&run->input))
	{
		rt_block_free(targets);
		return DD_LIMIT;
	}
	rt_input_init(&run->input, targets);
	run->git = git;
	run->generation = ws->generation;
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_GIT);
	status = rt_job_run_input(&app->jobs, ticket, &run->input, status_work, run);
	if (status != DD_OK)
	{
		// Refused: the run does not own its input, so the input goes here
		rt_input_release(&run->input);
		return status;
	}
	++ws->started;
	ws->status_again = false;
	return DD_OK;
}

dd_status rt_workspace_status(void)
{
	return start_status(true, 0);
}

dd_status rt_workspace_status_repo(const dd_string repo)
{
	const dd_block* table = current_table();
	const size_t count = rt_state()->workspace.repo_count;
	size_t index = RT_WORKSPACE_NONE;
	for (size_t i = 0; index == RT_WORKSPACE_NONE && i < count; ++i)
	{
		const repo_record* rec = record_at(table, i);
		if (rec != NULL && rt_path_compare(dd_block_string(table, rec->path), repo) == 0) index = i;
	}
	if (index == RT_WORKSPACE_NONE) return DD_OK;

	// While a run is in flight, this one covers every repository: the newer run supersedes the older, and the older run's
	// repositories would otherwise go unread
	return start_status(rt_job_running(&rt_state()->jobs, RT_JOB_GIT), index);
}

void rt_workspace_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	if (rt_job_is_current(&app->jobs, ticket) && app->workspace.status_again)
	{
		app->workspace.status_again = false;
		rt_block_free(result);
		(void)rt_workspace_status();
		return;
	}
	if (result == NULL)
	{
		if (rt_job_is_current(&app->jobs, ticket))
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("workspace status"),
			              dd_string_cstr("Could not build Git status results."));
		return;
	}
	const table_header* header = (const table_header*)result;
	if (rt_job_is_current(&app->jobs, ticket) && header->generation == app->workspace.generation)
	{
		const dd_status status = merge_batch(result);
		if (status == DD_OK)
		{
			// HEAD may have moved even when the document only shows margin markers.
			(void)rt_changes_refresh();
			// The title bar counts the changed files and goes to them, whether or not Review was ever shown.
			rt_review_restart();
			rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_STATUS | RT_INVALID_DOCUMENT);
		}
		else sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("workspace status"), dd_status_name(status));
	}
	rt_block_free(result);
}

// ---- The listing ----------------------------------------------------------------------------------------------------------------

typedef struct listing_header
{
	dd_block block;
	uint32_t count;
	uint32_t reserved;
	dd_span records; // rt_workspace_file array
} listing_header;

typedef struct listing_draft
{
	const rt_workspace_entry* entries;
	size_t count;
} listing_draft;

static void layout_listing(dd_packer* p, const void* draft)
{
	const listing_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(listing_header), _Alignof(listing_header));
	const dd_span recs = dd_pack_array(p, d->count, sizeof(rt_workspace_file), _Alignof(rt_workspace_file));
	listing_header* hdr = dd_packer_at(p, head);
	rt_workspace_file* out = dd_packer_records(p, recs);
	if (hdr != NULL)
	{
		hdr->count = (uint32_t)d->count;
		hdr->records = recs;
	}
	for (size_t i = 0; i < d->count; ++i)
	{
		const rt_workspace_entry* e = &d->entries[i];
		rt_workspace_file f;
		memset(&f, 0, sizeof f);
		f.path = dd_pack_string(p, e->path);
		f.name = dd_pack_string(p, e->name);
		f.size = e->size;
		f.modified = e->modified;
		f.repo = e->repo;
		f.flags = e->flags;
		f.below = e->below;
		if (out != NULL) out[i] = f;
	}
}

dd_status rt_workspace_pack_listing(const rt_workspace_entry* entries, const size_t count, const dd_block** out)
{
	const listing_draft d = {entries, count};
	*out = rt_pack(layout_listing, &d, RT_WORKSPACE_LISTING, RT_WORKSPACE_LAYOUT);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

void rt_workspace_set_files(const dd_block* files)
{
	rt_workspace_state* ws = &rt_state()->workspace;
	rt_block_free(ws->files);
	ws->files = files;
	ws->files_version += 1;
}

const dd_block* rt_workspace_files(void)
{
	return rt_state()->workspace.files;
}

uint32_t rt_workspace_files_version(void)
{
	return rt_state()->workspace.files_version;
}

const rt_workspace_file* rt_workspace_files_in(const dd_block* files, size_t* count)
{
	*count = 0;
	if (files == NULL) return NULL;
	const listing_header* header = (const listing_header*)files;
	return dd_block_array(files, header->records, sizeof(rt_workspace_file), _Alignof(rt_workspace_file), count);
}
