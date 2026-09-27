// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_disk.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_gitignore.h"
#include "rt_index.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_rindex.h"
#include "rt_search.h"
#include "rt_sys.h"
#include "rt_tree.h"
#include "rt_workspace.h"

#include "rt_ui.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/text/compare.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RT_DISK_REQUEST_MAGIC UINT32_C(0x51524452) /* RDRQ: a listing's request */
#define RT_DISK_CHUNK (64 * 1024)
// More repositories than this in a workspace: each repository's walk reads RT_DISK_REPO_FILES_CAP files before its folders go lazy
#define RT_DISK_REPOS_CAPPED_OVER 20
#define RT_DISK_REPO_FILES_CAP 3000u
#define RT_DISK_DEPTH_MAX 128u
// The reads of a file another program is writing, before rt_disk_read_file gives up on it
#define RT_DISK_READ_TRIES 3

static dd_status start_listing(void);

void rt_disk_refresh(void)
{
	rt_app* app = rt_state();
	rt_search_note_changed();
	if (app->search.query.len != 0) (void)rt_search_request(app->search.query);
	if (app->workspace.root.len == 0) return;
	// Neither an old build nor an earlier walk can answer this refresh.
	app->index.generation = 0;
	app->rindex.generation = 0;
	app->projects.generation = 0;
	if (rt_workspace_scan(app->workspace.root) != DD_OK)
		rt_flow_message(dd_string_cstr("Could not rescan the workspace repositories."));
	if (rt_job_running(&app->jobs, RT_JOB_GIT)) app->workspace.status_again = true;
	else (void)rt_workspace_status();
	if (rt_job_running(&app->jobs, RT_JOB_DISK)) app->disk.list_again = true;
	else if (start_listing() != DD_OK) rt_flow_message(dd_string_cstr("Could not refresh the file list."));
}

// ---- Reading files ---------------------------------------------------------------------------------------------------------

dd_status rt_disk_read_file(const dd_string path, const uint64_t max_bytes, dd_arena* arena, dd_view_u8* bytes,
                            bool* too_large)
{
	*bytes = dd_view_u8_make(NULL, 0);
	*too_large = false;

	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_error se;
	memset(&se, 0, sizeof se);
	dd_status st = sys_file_open(rt_sys_text(path), mode, &file, &se);
	if (st != DD_OK) return st;

	// A file another program writes as it is read can come out shorter or longer than its size: such a read is a prefix of
	// no version of the file, so it is read again, and after RT_DISK_READ_TRIES the read fails with DD_CHANGED.
	const dd_arena_mark start = dd_arena_save(arena);
	st = DD_CHANGED;
	for (int attempt = 0; attempt < RT_DISK_READ_TRIES && st == DD_CHANGED; ++attempt)
	{
		dd_arena_restore(arena, start);
		uint64_t size = 0;
		st = sys_file_size(&file, &size, &se);
		if (st != DD_OK) break;
		if (size > max_bytes)
		{
			*too_large = true;
			break;
		}

		const size_t want = (size_t)size;
		uint8_t* data = dd_arena_alloc_uninit(arena, want + 1, 1);
		if (data == NULL)
		{
			st = DD_NO_MEMORY;
			break;
		}
		size_t got = 0;
		while (got < want && st == DD_OK)
		{
			size_t done = 0;
			st = sys_file_read_at(&file, got, rt_sys_storage(dd_slice_u8_make(data + got, want - got)), &done, &se);
			if (st == DD_OK && done == 0) break;
			got += done;
		}
		if (st != DD_OK) break;
		// One byte past the size tells a file that grew from one that is whole.
		size_t past = 0;
		st = sys_file_read_at(&file, want, rt_sys_storage(dd_slice_u8_make(data + want, 1)), &past, &se);
		if (st != DD_OK) break;
		if (got != want || past != 0)
		{
			st = DD_CHANGED;
			continue;
		}
		*bytes = dd_view_u8_make(data, got);
	}
	sys_file_close(&file);
	if (st != DD_OK || *too_large) dd_arena_restore(arena, start);
	return *too_large ? DD_OK : st;
}

// ---- The listing -----------------------------------------------------------------------------------------------------------

// The request a listing reads: the workspace folder, its repositories and the folders the tree has expanded, all as paths
// from the folder with '/' between parts. The repositories are in the table's order, so a repository's index is its position.
typedef struct listing_request
{
	dd_block block;
	uint32_t repo_count;
	uint32_t expanded_count;
	uint32_t table_generation;
	uint32_t reserved;
	dd_ref root;      // the workspace folder, as it is on disk
	dd_span repos;    // a dd_ref per repository
	dd_span expanded; // a dd_ref per expanded folder
} listing_request;

typedef struct request_draft
{
	dd_string root;
	const dd_string* repos;
	size_t repo_count;
	const dd_string* expanded;
	size_t expanded_count;
	uint32_t table_generation;
} request_draft;

static void layout_request(dd_packer* p, const void* draft)
{
	const request_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(listing_request), _Alignof(listing_request));
	const dd_ref root = dd_pack_string(p, d->root);
	const dd_span repos = dd_pack_array(p, d->repo_count, sizeof(dd_ref), _Alignof(dd_ref));
	const dd_span expanded = dd_pack_array(p, d->expanded_count, sizeof(dd_ref), _Alignof(dd_ref));
	listing_request* hdr = dd_packer_at(p, head);
	dd_ref* repo_refs = dd_packer_records(p, repos);
	dd_ref* expanded_refs = dd_packer_records(p, expanded);
	if (hdr != NULL)
	{
		hdr->repo_count = (uint32_t)d->repo_count;
		hdr->expanded_count = (uint32_t)d->expanded_count;
		hdr->table_generation = d->table_generation;
		hdr->root = root;
		hdr->repos = repos;
		hdr->expanded = expanded;
	}
	for (size_t i = 0; i < d->repo_count; ++i)
	{
		const dd_ref ref = dd_pack_string(p, d->repos[i]);
		if (repo_refs != NULL) repo_refs[i] = ref;
	}
	for (size_t i = 0; i < d->expanded_count; ++i)
	{
		const dd_ref ref = dd_pack_string(p, d->expanded[i]);
		if (expanded_refs != NULL) expanded_refs[i] = ref;
	}
}

// How a folder's entries are listed (C++ load_index and load_folders): a plain folder with its .gitignore rules; the
// workspace's own folder, whose repositories are walked, whose groups are walked one level and whose other folders stay
// lazy; a group of repositories; and a lazy folder the tree has expanded, listed one level with no rules.
typedef enum disk_mode
{
	DISK_FULL,
	DISK_WORKSPACE,
	DISK_GROUP,
	DISK_ONE_LEVEL,
} disk_mode;

typedef struct disk_walk
{
	const listing_request* request;
	dd_arena* arena;             // the entries and the strings they name: they live until the pack
	dd_arena* scratch;           // a folder's listing while it is read: each folder restores it
	rt_workspace_entry* entries; // in tree order: a folder, then the entries below it
	size_t count;
	size_t entry_cap;
	size_t files_walked; // the files of the repository being walked, for the cap
	size_t cap;          // the files a repository's walk may read before its folders go lazy; zero for none
} disk_walk;

// One entry of a folder, as it is gathered: its name and paths, and how the walk treats it.
typedef struct disk_child
{
	dd_string name;
	dd_string rel; // its path from the root
	dd_string abs; // its path on disk
	uint64_t size;
	int64_t modified;
	bool folder;
	bool walk;      // a folder whose entries the walk lists
	bool repo;      // a repository folder
	disk_mode mode; // how the walk lists it
} disk_child;

static bool ignored(const rt_ignore_rules* rules, const dd_string rel, const bool folder)
{
	return rules != NULL && rt_ignore_matches(rules, rel, folder);
}

static bool ends_with_icase(const dd_string name, const char* suffix)
{
	const size_t n = strlen(suffix);
	return name.len >= n && txt_icmp(dd_string_make(name.p + (name.len - n), n), dd_string_cstr(suffix)) == 0;
}

// rel and name joined by '/', in arena: a child's path from the root.
static dd_status join_rel(dd_arena* arena, const dd_string rel, const dd_string name, dd_string* out)
{
	const size_t sep = rel.len != 0 ? 1 : 0;
	const size_t len = rel.len + sep + name.len;
	const dd_slice_u8 buf = dd_arena_bytes(arena, len);
	if (buf.p == NULL && len != 0) return DD_NO_MEMORY;
	if (rel.len != 0) memcpy(buf.p, rel.p, rel.len);
	if (sep != 0) buf.p[rel.len] = '/';
	if (name.len != 0) memcpy(buf.p + rel.len + sep, name.p, name.len);
	*out = dd_string_make(buf.p, len);
	return DD_OK;
}

// path relative to root, with '/' between its parts, in arena: the empty string for the root itself.
static dd_status relative_of(dd_arena* arena, const dd_string root, const dd_string path, dd_string* out)
{
	size_t start = 0;
	if (rt_path_contains(root, path))
	{
		start = root.len;
		while (start < path.len && rt_path_is_separator(path.p[start])) ++start;
	}
	const size_t len = path.len - start;
	if (len == 0)
	{
		*out = dd_string_make(NULL, 0);
		return DD_OK;
	}
	const dd_slice_u8 buf = dd_arena_bytes(arena, len);
	if (buf.p == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < len; ++i)
	{
		const uint8_t c = path.p[start + i];
		buf.p[i] = rt_path_is_separator(c) ? (uint8_t)'/' : c;
	}
	*out = dd_string_make(buf.p, len);
	return DD_OK;
}

// Whether folder holds rel, or is it: the empty folder is the repository at the root, which holds every entry.
static bool contains_rel(const dd_string folder, const dd_string rel)
{
	if (folder.len == 0) return true;
	if (rel.len < folder.len || memcmp(rel.p, folder.p, folder.len) != 0) return false;
	return rel.len == folder.len || rel.p[folder.len] == '/';
}

// The repository index an entry at rel is in: the innermost repository that holds it, or none.
static uint32_t repo_of(const listing_request* request, const dd_string rel)
{
	size_t count = 0;
	const dd_ref* repos = dd_block_array(&request->block, request->repos, sizeof(dd_ref), _Alignof(dd_ref), &count);
	uint32_t best = RT_WORKSPACE_NO_REPO;
	size_t best_length = 0;
	bool found = false;
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string repo = dd_block_string(&request->block, repos[i]);
		if (!contains_rel(repo, rel) || (found && repo.len <= best_length)) continue;
		best = (uint32_t)i;
		best_length = repo.len;
		found = true;
	}
	return best;
}

static bool is_expanded(const listing_request* request, const dd_string rel)
{
	size_t count = 0;
	const dd_ref* expanded = dd_block_array(&request->block, request->expanded, sizeof(dd_ref), _Alignof(dd_ref),
	                                        &count);
	for (size_t i = 0; i < count; ++i)
		if (dd_string_eq(dd_block_string(&request->block, expanded[i]), rel)) return true;
	return false;
}

// Whether the workspace is a folder of repositories (C++ workspace::is_workspace): the folder itself is no repository, and a
// folder of its own is one, or a group of them.
static bool is_workspace(const dd_string root)
{
	if (rt_workspace_is_repository(root)) return false;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_DISK_CHUNK);
	const dd_block* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_pack pack = dd_pack_alloc(rt_alloc());
	bool found = false;
	if (sys_listing_list(root, false, &scratch, &pack, &listing, &error) == DD_OK)
	{
		size_t n = 0;
		const sys_entry* entries = sys_listing_entries(listing, &n);
		for (size_t i = 0; !found && i < n; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0) continue;
			const dd_string name = sys_listing_name(listing, &entries[i]);
			if (rt_workspace_is_artifact_folder(name)) continue;
			dd_string path;
			if (rt_path_join(&scratch, root, name, &path) != DD_OK) continue;
			found = rt_workspace_is_repository(path) || rt_workspace_is_repository_group(path);
		}
	}
	rt_block_free(listing);
	dd_arena_free(&scratch);
	return found;
}

static dd_status add_entry(disk_walk* w, const rt_workspace_entry* entry, size_t* index)
{
	if (w->count == w->entry_cap)
	{
		const size_t next = w->entry_cap == 0 ? 256 : w->entry_cap * 2;
		rt_workspace_entry* grown = dd_arena_array(w->arena, next, sizeof *grown, _Alignof(rt_workspace_entry));
		if (grown == NULL) return DD_NO_MEMORY;
		if (w->count != 0) memcpy(grown, w->entries, w->count * sizeof *grown);
		w->entries = grown;
		w->entry_cap = next;
	}
	w->entries[w->count] = *entry;
	*index = w->count;
	++w->count;
	return DD_OK;
}

// The rules a folder's own .gitignore adds to parent, based at the folder's path from the root (C++ load_folders): own holds
// the copy when the folder has one, and has_own says so.
static dd_status read_ignore(disk_walk* w, const dd_string abs, const dd_string rel, const rt_ignore_rules* parent,
                             rt_ignore_rules* own, bool* has_own)
{
	static const rt_ignore_rules none = {0};
	*has_own = false;
	dd_string path;
	dd_status status = rt_path_join(w->scratch, abs, dd_string_cstr(".gitignore"), &path);
	if (status != DD_OK) return status;
	dd_view_u8 bytes = dd_view_u8_make(NULL, 0);
	bool too_large = false;
	status = rt_disk_read_file(path, RT_DOCUMENT_LOAD_MAX, w->arena, &bytes, &too_large);
	if (status != DD_OK || too_large || bytes.len == 0) return DD_OK;
	status = rt_ignore_copy(own, parent != NULL ? parent : &none);
	if (status == DD_OK) status = rt_ignore_add_text(own, dd_string_make(bytes.p, bytes.len), rel);
	if (status != DD_OK)
	{
		rt_ignore_free(own);
		return status;
	}
	*has_own = true;
	return DD_OK;
}

// Folders first, then files; each by name, case-insensitive (C++ sort_children).
static int compare_children(const void* a, const void* b)
{
	const disk_child* l = a;
	const disk_child* r = b;
	if (l->folder != r->folder) return l->folder ? -1 : 1;
	return txt_icmp(l->name, r->name);
}

// The entries of a folder the walk lists, gathered into the arena and sorted. An unreadable folder lists nothing.
static dd_status gather(disk_walk* w, const dd_string abs, const dd_string rel, const rt_ignore_rules* rules,
                        const disk_mode mode, const bool capped, const size_t depth, disk_child** out,
                        size_t* out_count)
{
	*out = NULL;
	*out_count = 0;
	const dd_arena_mark mark = dd_arena_save(w->scratch);
	const dd_block* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_pack pack = dd_pack_alloc(rt_alloc());
	if (sys_listing_list(abs, false, w->scratch, &pack, &listing, &error) != DD_OK)
	{
		dd_arena_restore(w->scratch, mark);
		return DD_OK;
	}
	size_t n = 0;
	const sys_entry* entries = sys_listing_entries(listing, &n);

	// A .NET project's bin folder is build output (C++ load_folders), and so is all of a CMake build tree
	bool dotnet = false;
	bool cmake_cache = false;
	bool cmake_lists = false;
	if (mode == DISK_FULL)
	{
		for (size_t i = 0; i < n; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) != 0) continue;
			const dd_string name = sys_listing_name(listing, &entries[i]);
			dotnet = dotnet || ends_with_icase(name, ".csproj") || ends_with_icase(name, ".fsproj");
			cmake_cache = cmake_cache || txt_icmp(name, dd_string_cstr("CMakeCache.txt")) == 0;
			cmake_lists = cmake_lists || txt_icmp(name, dd_string_cstr("CMakeLists.txt")) == 0;
		}
		if (cmake_cache && !cmake_lists) n = 0;
	}

	disk_child* kids = NULL;
	dd_status status = DD_OK;
	if (n != 0)
	{
		kids = dd_arena_array(w->arena, n, sizeof *kids, _Alignof(disk_child));
		if (kids == NULL) status = DD_NO_MEMORY;
	}
	size_t k = 0;
	for (size_t i = 0; status == DD_OK && i < n; ++i)
	{
		const dd_string listed = sys_listing_name(listing, &entries[i]);
		const bool is_folder = (entries[i].flags & SYS_STATE_DIRECTORY) != 0;
		const bool is_link = (entries[i].flags & SYS_STATE_LINK) != 0;
		if (mode == DISK_ONE_LEVEL)
		{
			if (txt_icmp(listed, dd_string_cstr(".git")) == 0) continue;
		}
		else if (is_folder && rt_workspace_is_artifact_folder(listed))
		{
			continue;
		}
		if (is_folder && mode == DISK_FULL && dotnet && txt_icmp(listed, dd_string_cstr("bin")) == 0) continue;

		disk_child c;
		memset(&c, 0, sizeof c);
		c.name = dd_arena_string(w->arena, listed);
		if (c.name.p == NULL)
		{
			status = DD_NO_MEMORY;
			break;
		}
		status = join_rel(w->arena, rel, listed, &c.rel);
		if (status != DD_OK) break;
		status = rt_path_join(w->arena, abs, listed, &c.abs);
		if (status != DD_OK) break;

		if (is_folder)
		{
			if (ignored(rules, c.rel, true)) continue;
			c.folder = true;
			// A link is never followed, and a tree deeper than the limit is left lazy
			if (!is_link && depth + 1 < RT_DISK_DEPTH_MAX)
			{
				switch (mode)
				{
				case DISK_FULL:
					c.walk = !capped;
					c.mode = DISK_FULL;
					break;
				case DISK_WORKSPACE:
					if (rt_workspace_is_repository(c.abs))
					{
						c.walk = true;
						c.repo = true;
						c.mode = DISK_FULL;
					}
					else if (rt_workspace_is_repository_group(c.abs))
					{
						c.walk = true;
						c.mode = DISK_GROUP;
					}
					break;
				case DISK_GROUP:
					if (rt_workspace_is_repository(c.abs))
					{
						c.walk = true;
						c.repo = true;
						c.mode = DISK_FULL;
					}
					break;
				case DISK_ONE_LEVEL:
				default: break;
				}
			}
		}
		else
		{
			if (mode != DISK_ONE_LEVEL && ignored(rules, c.rel, false)) continue;
			c.size = entries[i].size;
			c.modified = entries[i].modified;
		}
		kids[k++] = c;
	}
	rt_block_free(listing);
	dd_arena_restore(w->scratch, mark);
	if (k > 1) qsort(kids, k, sizeof *kids, compare_children);
	*out = kids;
	*out_count = k;
	return status;
}

// Lists the folder at abs, whose path from the root is rel, under the rules of parent, and adds its entries in tree order:
// each folder followed by the entries below it.
static dd_status walk_folder(disk_walk* w, const dd_string abs, const dd_string rel, const rt_ignore_rules* parent,
                             const disk_mode mode, const size_t depth, const uint32_t repo)
{
	rt_ignore_rules own;
	memset(&own, 0, sizeof own);
	bool has_own = false;
	const rt_ignore_rules* rules = parent;
	dd_status status = DD_OK;
	if (mode == DISK_FULL)
	{
		status = read_ignore(w, abs, rel, parent, &own, &has_own);
		if (status != DD_OK) return status;
		if (has_own) rules = &own;
	}
	// A folder's own children are capped when the repository has read its share of files (C++ per_repo_file_cap)
	const bool capped = mode == DISK_FULL && w->cap != 0 && w->files_walked >= w->cap;
	disk_child* kids = NULL;
	size_t n = 0;
	status = gather(w, abs, rel, rules, mode, capped, depth, &kids, &n);
	for (size_t i = 0; status == DD_OK && i < n; ++i)
	{
		const disk_child* c = &kids[i];
		bool descend = c->walk;
		disk_mode child_mode = c->mode;
		// A lazy folder the tree has expanded is listed one level
		if (c->folder && !descend && is_expanded(w->request, c->rel))
		{
			descend = true;
			child_mode = DISK_ONE_LEVEL;
		}

		rt_workspace_entry entry;
		memset(&entry, 0, sizeof entry);
		entry.path = c->rel;
		entry.name = c->name;
		entry.size = c->size;
		entry.modified = c->modified;
		// Only a folder can start a nested checkout. Files inherit their parent's repository.
		entry.repo = c->folder ? repo_of(w->request, c->rel) : repo;
		entry.flags = c->folder ? RT_WORKSPACE_ENTRY_FOLDER : 0u;
		if (c->folder && !descend) entry.flags |= RT_WORKSPACE_ENTRY_LAZY;
		if (!c->folder && mode == DISK_FULL) ++w->files_walked;

		size_t index = 0;
		status = add_entry(w, &entry, &index);
		if (status != DD_OK) break;
		if (descend)
		{
			// Each repository's walk counts its own files
			if (c->repo) w->files_walked = 0;
			status = walk_folder(w, c->abs, c->rel, rules, child_mode, depth + 1, entry.repo);
		}
		if (status == DD_OK) w->entries[index].below = (uint32_t)(w->count - index - 1);
	}
	if (has_own) rt_ignore_free(&own);
	return status;
}

// The listing of the workspace the request names, in tree order (C++ load_index): a plain folder as load_folders walks it,
// a workspace as its repositories are walked, its groups one level and its other folders left lazy.
static dd_status build_listing(const listing_request* request, dd_arena* arena, dd_arena* scratch,
                               rt_workspace_entry** entries, size_t* count)
{
	const dd_string root = dd_block_string(&request->block, request->root);
	disk_walk w;
	memset(&w, 0, sizeof w);
	w.request = request;
	w.arena = arena;
	w.scratch = scratch;
	const bool workspace = request->repo_count > RT_DISK_REPOS_CAPPED_OVER || is_workspace(root);
	w.cap = workspace && request->repo_count > RT_DISK_REPOS_CAPPED_OVER ? RT_DISK_REPO_FILES_CAP : 0;
	const dd_string none = dd_string_make(NULL, 0);
	const uint32_t root_repo = repo_of(request, none);
	dd_status status = DD_OK;
	if (workspace)
	{
		rt_ignore_rules root_rules;
		memset(&root_rules, 0, sizeof root_rules);
		status = rt_ignore_load(root, &root_rules);
		if (status == DD_OK)
		{
			status = walk_folder(&w, root, none, &root_rules, DISK_WORKSPACE, 0, root_repo);
			rt_ignore_free(&root_rules);
		}
	}
	else
	{
		status = walk_folder(&w, root, none, NULL, DISK_FULL, 0, root_repo);
	}
	*entries = w.entries;
	*count = w.count;
	return status;
}

// RT_JOB_DISK: lists the workspace the request names and delivers the listing. The worker reads the disk and nothing of the UI.
static void listing_work(void* ctx, const rt_ticket ticket)
{
	const rt_input* input = ctx;
	const listing_request* request = (const listing_request*)input->block;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_DISK_CHUNK);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_DISK_CHUNK);
	rt_workspace_entry* entries = NULL;
	size_t count = 0;
	const dd_status status = build_listing(request, &arena, &scratch, &entries, &count);
	const dd_block* files = NULL;
	if (status == DD_OK) (void)rt_workspace_pack_listing(entries, count, &files);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
	rt_job_deliver(&rt_state()->jobs, ticket, files);
}

// Starts a listing of the workspace as the table and the expanded folders stand now. The request is the ring slot's input,
// which the take releases.
static dd_status start_listing(void)
{
	rt_app* app = rt_state();
	rt_disk_state* ds = &app->disk;
	const rt_workspace_state* ws = &app->workspace;
	if (ws->root.len == 0) return DD_OK;

	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_DISK_CHUNK);
	dd_status status = DD_OK;
	dd_string* repos = NULL;
	if (ws->repo_count != 0)
	{
		repos = dd_arena_array(&arena, ws->repo_count, sizeof *repos, _Alignof(dd_string));
		if (repos == NULL) status = DD_NO_MEMORY;
	}
	for (size_t i = 0; status == DD_OK && i < ws->repo_count; ++i)
	{
		rt_repo repo;
		if (!rt_workspace_repo_at(i, &repo))
		{
			status = DD_INVALID_ARGUMENT;
			break;
		}
		status = relative_of(&arena, ws->root, repo.path, &repos[i]);
	}
	const request_draft draft = {ws->root, repos, ws->repo_count, ds->expanded, ds->expanded_count, ws->generation};
	const dd_block* request = NULL;
	if (status == DD_OK)
	{
		request = rt_pack(layout_request, &draft, RT_DISK_REQUEST_MAGIC, 1u);
		if (request == NULL) status = DD_NO_MEMORY;
	}
	dd_arena_free(&arena);
	if (status != DD_OK) return status;

	rt_input* slot = &ds->inputs[ds->started % RT_JOB_QUEUE_MAX];
	// The run started RT_JOB_QUEUE_MAX runs ago still holds the slot until its take: this run is refused, nothing is overwritten
	if (!rt_input_is_free(slot))
	{
		rt_block_free(request);
		return DD_LIMIT;
	}
	rt_input_init(slot, request);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_DISK);
	status = rt_job_run_input(&app->jobs, ticket, slot, listing_work, slot);
	if (status != DD_OK)
	{
		rt_input_release(slot);
		return status;
	}
	++ds->started;
	ds->list_again = false;
	ds->generation = ticket.generation;
	ds->table_generation = ws->generation;
	return DD_OK;
}

dd_status rt_disk_list(void)
{
	return start_listing();
}

dd_status rt_disk_expand(const dd_string relative)
{
	rt_disk_state* ds = &rt_state()->disk;
	if (relative.len == 0) return DD_OK;
	bool known = false;
	for (size_t i = 0; i < ds->expanded_count && !known; ++i) known = dd_string_eq(ds->expanded[i], relative);
	if (!known)
	{
		if (ds->expanded_count == ds->expanded_cap)
		{
			const size_t next = ds->expanded_cap == 0 ? 16 : ds->expanded_cap * 2;
			dd_string* grown = dd_arena_array(&ds->expanded_text, next, sizeof *grown, _Alignof(dd_string));
			if (grown == NULL) return DD_NO_MEMORY;
			if (ds->expanded_count != 0) memcpy(grown, ds->expanded, ds->expanded_count * sizeof *grown);
			ds->expanded = grown;
			ds->expanded_cap = next;
		}
		const dd_string copy = dd_arena_string(&ds->expanded_text, relative);
		if (copy.p == NULL) return DD_NO_MEMORY;
		ds->expanded[ds->expanded_count++] = copy;
	}
	return start_listing();
}

static dd_status rebuild_indexes(const dd_block* files, const dd_string root)
{
	if (files == NULL || root.len == 0) return DD_OK;
	size_t count = 0;
	const rt_workspace_file* records = rt_workspace_files_in(files, &count);
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_DISK_CHUNK);
	rt_source* list = count != 0 ? dd_arena_array(&arena, count, sizeof *list, _Alignof(rt_source)) : NULL;
	dd_status status = count != 0 && list == NULL ? DD_NO_MEMORY : DD_OK;
	size_t n = 0;
	for (size_t i = 0; i < count && status == DD_OK; ++i)
	{
		if ((records[i].flags & RT_WORKSPACE_ENTRY_FOLDER) != 0) continue;
		const dd_string rel = dd_block_string(files, records[i].path);
		if (rt_code_language_of(rel) == RT_LANG_NONE) continue;
		dd_string abs = {0};
		status = rt_path_join(&arena, root, rel, &abs);
		if (status != DD_OK) break;
		list[n].path = abs;
		list[n].size = records[i].size;
		++n;
	}
	if (status == DD_OK)
	{
		const rt_source_view sources = {list, n};
		status = rt_index_build(sources);
		if (status == DD_OK) status = rt_rindex_build(sources);
		if (status == DD_OK) rt_state()->rindex.paired_index = rt_state()->index.generation;
	}
	dd_arena_free(&arena);
	return status;
}

// RT_JOB_DISK: a listing has arrived. It replaces the workspace's listing when it is the newest, and it was read from the
// workspace's table as it stands; otherwise it is freed.
void rt_disk_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	if (rt_job_is_current(&app->jobs, ticket) && app->disk.list_again)
	{
		app->disk.list_again = false;
		rt_block_free(result);
		if (start_listing() != DD_OK) rt_flow_message(dd_string_cstr("Could not refresh the file list."));
		return;
	}
	if (result == NULL || !rt_job_is_current(&app->jobs, ticket) ||
	    app->disk.table_generation != app->workspace.generation)
	{
		rt_block_free(result);
		return;
	}
	app->rindex.paired_index = 0;
	rt_workspace_set_files(result);
	rt_search_note_changed();
	if (app->jobs.started)
	{
		const dd_status status = rebuild_indexes(result, app->workspace.root);
		if (status != DD_OK)
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("workspace index sources"), dd_status_name(status));
		(void)rt_projects_detect();
	}
	rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_STATUS);
}

// Makes folder the workspace: scans its repositories, lists it and reads the repositories' status. An empty
// folder forgets the workspace.
dd_status rt_disk_set_root(const dd_string folder)
{
	rt_app* app = rt_state();
	rt_disk_state* ds = &app->disk;
	ds->list_again = false;
	app->index.generation = 0;
	app->rindex.generation = 0;
	dd_arena_free(&ds->expanded_text);
	dd_arena_init_growable(&ds->expanded_text, rt_alloc(), RT_DISK_CHUNK);
	ds->expanded = NULL;
	ds->expanded_count = 0;
	ds->expanded_cap = 0;
	rt_workspace_set_files(NULL);
	rt_search_note_changed();
	if (app->search.query.len != 0) (void)rt_search_request(app->search.query);
	if (folder.len == 0)
	{
		rt_workspace_reset();
		return DD_OK;
	}
	if (app->ini != NULL && !app->flow.started && rt_tree_restore_layout(app->ini, folder) != DD_OK)
		rt_flow_message(dd_string_cstr("Could not restore expanded folders."));
	const dd_status status = rt_workspace_scan(folder);
	if (status != DD_OK) return status;
	(void)start_listing();
	(void)rt_workspace_status();
	return DD_OK;
}
