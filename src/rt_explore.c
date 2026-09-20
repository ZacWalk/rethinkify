// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Explore's state (app_explore.cpp): the request a build reads, snapshotted on the UI thread into one input
// block; the RT_JOB_EXPLORE job that builds the model from it (rt_explore_model.c); the lens, colouring and scope; and
// the agent's explore_info, change_briefing and code_quality answers over a model (app_mcp.cpp).
#include "rt_explore.h"

#include "rt_alloc.h"
#include "rt_app.h"
#include "rt_cmake.h"
#include "rt_code.h"
#include "rt_explore_view.h"
#include "rt_flow.h"
#include "rt_git.h"
#include "rt_index.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_review.h"
#include "rt_sort.h"
#include "rt_ui.h"
#include "rt_workspace.h"

#include "libdesktop/sys/log.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const uint32_t RT_EXPLORE_INPUT_MAGIC = UINT32_C(0x4E495852); // "RXIN"
static const uint32_t RT_EXPLORE_FOCUS_MAGIC = UINT32_C(0x43465852); // "RXFC"
static const uint32_t RT_EXPLORE_INPUT_LAYOUT = 1;

enum
{
	EXPLORE_CHUNK = 256 * 1024,
	BRIEFING_BLAST_MAX = 30,
	BRIEFING_WORST_MAX = 10,
	QUALITY_LIST_MAX = 40,
	QUALITY_CYCLE_FILES_MAX = 20,
	QUALITY_FOLDERS_MIN = 25,
	QUALITY_COMPLEX_MIN = 10,
	QUALITY_LONG_FUNCTION = 30,
	BRIEFING_DEFAULT_FILES = 40,
	QUALITY_DEFAULT_LIMIT = 15,
};

// ---- The input block (RXIN) ----------------------------------------------------------------------------------------------

typedef struct xin_file
{
	dd_ref path;
	dd_ref rel_path;
	dd_ref name;
	uint64_t bytes;
	int64_t modified;
} xin_file;

typedef struct xin_status
{
	dd_ref path;
	uint32_t code;
	int32_t added;
	int32_t removed;
} xin_status;

typedef struct xin_target
{
	dd_ref name;
	dd_ref type;
} xin_target;

typedef struct xin_repo
{
	dd_ref path;
	dd_ref name;
	dd_ref branch;
	dd_span status;  // xin_status
	dd_span targets; // xin_target
	int32_t history; // the repository's index in the copied histories block; -1 for none
	uint32_t changes;
	bool git;
	bool status_known;
} xin_repo;

typedef struct xin_review
{
	dd_ref path;
	int32_t added;
	int32_t removed;
	int32_t complexity_delta;
	uint16_t findings;
	uint8_t worst;
} xin_review;

typedef struct xin_symbols
{
	dd_ref path;
	dd_span names; // dd_ref
} xin_symbols;

typedef struct xin_head
{
	dd_block block;
	dd_ref root_path;
	dd_ref root_name;
	dd_ref active_file;
	dd_ref histories; // a copy of the RGIT block, aligned to 8; empty for none
	dd_span files;    // xin_file
	dd_span repos;    // xin_repo
	dd_span reviews;  // xin_review
	dd_span reviewed; // dd_ref
	dd_span symbols;  // xin_symbols
	uint32_t today;
	bool review_known;
} xin_head;

// The index of repo in histories, or -1 when it is none of its repositories.
static int32_t history_index(const dd_block* histories, const rt_git_repo_info* repo)
{
	if (histories == NULL || repo == NULL)
	{
		return -1;
	}
	const size_t count = rt_git_repo_count(histories);
	for (size_t i = 0; i < count && i < INT32_MAX; ++i)
	{
		if (rt_git_repo_at(histories, i) == repo)
		{
			return (int32_t)i;
		}
	}
	return -1;
}

static void layout_strings(dd_packer* p, dd_span* span, const dd_string* items, size_t count)
{
	*span = dd_pack_array(p, count, sizeof(dd_ref), _Alignof(dd_ref));
	dd_ref* refs = dd_packer_records(p, *span);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_ref r = dd_pack_string(p, items[i]);
		if (refs != NULL)
		{
			refs[i] = r;
		}
	}
}

static void layout_repo(dd_packer* p, const rt_explore_request* req, const rt_explore_repo_snap* r, xin_repo* out)
{
	xin_repo rec;
	memset(&rec, 0, sizeof rec);
	rec.path = dd_pack_string(p, r->path);
	rec.name = dd_pack_string(p, r->name);
	rec.branch = dd_pack_string(p, r->branch);
	rec.history = history_index(req->histories, r->history);
	rec.changes = r->changes;
	rec.git = r->git;
	rec.status_known = r->status_known;
	rec.status = dd_pack_array(p, r->status_count, sizeof(xin_status), _Alignof(xin_status));
	xin_status* status = dd_packer_records(p, rec.status);
	for (size_t k = 0; k < r->status_count; ++k)
	{
		const dd_ref path = dd_pack_string(p, r->status[k].path);
		if (status != NULL)
		{
			status[k].path = path;
			status[k].code = r->status[k].code;
			status[k].added = r->status[k].added;
			status[k].removed = r->status[k].removed;
		}
	}
	rec.targets = dd_pack_array(p, r->target_count, sizeof(xin_target), _Alignof(xin_target));
	xin_target* targets = dd_packer_records(p, rec.targets);
	for (size_t k = 0; k < r->target_count; ++k)
	{
		const dd_ref name = dd_pack_string(p, r->targets[k].name);
		const dd_ref type = dd_pack_string(p, r->targets[k].type);
		if (targets != NULL)
		{
			targets[k].name = name;
			targets[k].type = type;
		}
	}
	if (out != NULL)
	{
		*out = rec;
	}
}

static void layout_request(dd_packer* p, const void* draft)
{
	const rt_explore_request* req = draft;
	const dd_ref at = dd_pack_space(p, sizeof(xin_head), _Alignof(xin_head));
	xin_head h;
	memset(&h, 0, sizeof h);
	h.root_path = dd_pack_string(p, req->root_path);
	h.root_name = dd_pack_string(p, req->root_name);
	h.active_file = dd_pack_string(p, req->active_file);
	h.today = req->today;
	h.review_known = req->review_known;
	if (req->histories != NULL)
	{
		h.histories = dd_pack_space(p, req->histories->size, 8);
		uint8_t* copy = dd_packer_at(p, h.histories);
		if (copy != NULL)
		{
			memcpy(copy, req->histories, req->histories->size);
		}
	}

	h.files = dd_pack_array(p, req->file_count, sizeof(xin_file), _Alignof(xin_file));
	xin_file* files = dd_packer_records(p, h.files);
	for (size_t i = 0; i < req->file_count; ++i)
	{
		const rt_explore_file_snap* f = &req->files[i];
		const dd_ref path = dd_pack_string(p, f->path);
		const dd_ref rel = dd_pack_string(p, f->rel_path);
		const dd_ref name = dd_pack_string(p, f->name);
		if (files != NULL)
		{
			files[i].path = path;
			files[i].rel_path = rel;
			files[i].name = name;
			files[i].bytes = f->bytes;
			files[i].modified = f->modified;
		}
	}

	h.repos = dd_pack_array(p, req->repo_count, sizeof(xin_repo), _Alignof(xin_repo));
	xin_repo* repos = dd_packer_records(p, h.repos);
	for (size_t i = 0; i < req->repo_count; ++i)
	{
		layout_repo(p, req, &req->repos[i], repos != NULL ? &repos[i] : NULL);
	}

	h.reviews = dd_pack_array(p, req->review_count, sizeof(xin_review), _Alignof(xin_review));
	xin_review* reviews = dd_packer_records(p, h.reviews);
	for (size_t i = 0; i < req->review_count; ++i)
	{
		const rt_explore_review_snap* r = &req->reviews[i];
		const dd_ref path = dd_pack_string(p, r->path);
		if (reviews != NULL)
		{
			reviews[i].path = path;
			reviews[i].added = r->added;
			reviews[i].removed = r->removed;
			reviews[i].complexity_delta = r->complexity_delta;
			reviews[i].findings = r->findings;
			reviews[i].worst = r->worst;
		}
	}

	layout_strings(p, &h.reviewed, req->reviewed_paths.p, req->reviewed_paths.len);

	h.symbols = dd_pack_array(p, req->symbols_count, sizeof(xin_symbols), _Alignof(xin_symbols));
	xin_symbols* symbols = dd_packer_records(p, h.symbols);
	for (size_t i = 0; i < req->symbols_count; ++i)
	{
		const rt_explore_symbols_snap* s = &req->symbols_by_path[i];
		xin_symbols rec;
		rec.path = dd_pack_string(p, s->path);
		layout_strings(p, &rec.names, s->names.p, s->names.len);
		if (symbols != NULL)
		{
			symbols[i] = rec;
		}
	}

	xin_head* out = dd_packer_at(p, at);
	if (out != NULL)
	{
		h.block = out->block;
		*out = h;
	}
}

dd_status rt_explore_pack_request(const rt_explore_request* req, const dd_block** out)
{
	*out = rt_pack(layout_request, req, RT_EXPLORE_INPUT_MAGIC, RT_EXPLORE_INPUT_LAYOUT);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

// The records span covers in b; *ok turns false when they do not lie in it.
static const void* records_in(const dd_block* b, dd_span span, size_t size, size_t align, bool* ok)
{
	size_t count = 0;
	const void* p = dd_block_array(b, span, size, align, &count);
	if (span.count != 0 && p == NULL)
	{
		*ok = false;
	}
	return p;
}

static void* arena_records(dd_arena* arena, size_t count, size_t size, size_t align, bool* ok)
{
	if (count == 0)
	{
		return NULL;
	}
	void* p = dd_arena_array(arena, count, size, align);
	if (p == NULL)
	{
		*ok = false;
	}
	return p;
}

static dd_view_string unpack_strings(const dd_block* b, dd_span span, dd_arena* arena, bool* ok, bool* memory)
{
	dd_view_string view = {NULL, 0};
	const dd_ref* refs = records_in(b, span, sizeof(dd_ref), _Alignof(dd_ref), ok);
	if (refs == NULL)
	{
		return view;
	}
	dd_string* items = arena_records(arena, span.count, sizeof *items, _Alignof(dd_string), memory);
	if (items == NULL)
	{
		return view;
	}
	for (uint32_t i = 0; i < span.count; ++i)
	{
		items[i] = dd_block_string(b, refs[i]);
	}
	view.p = items;
	view.len = span.count;
	return view;
}

static void unpack_repo(const dd_block* input, const xin_repo* rec, const dd_block* histories, dd_arena* arena,
                        rt_explore_repo_snap* r, bool* ok, bool* memory)
{
	memset(r, 0, sizeof *r);
	r->path = dd_block_string(input, rec->path);
	r->name = dd_block_string(input, rec->name);
	r->branch = dd_block_string(input, rec->branch);
	r->git = rec->git;
	r->status_known = rec->status_known;
	r->changes = rec->changes;
	if (rec->history >= 0 && histories != NULL)
	{
		r->history = rt_git_repo_at(histories, (size_t)rec->history);
	}
	const xin_status* status = records_in(input, rec->status, sizeof(xin_status), _Alignof(xin_status), ok);
	rt_explore_status_snap* st = NULL;
	if (status != NULL)
	{
		st = arena_records(arena, rec->status.count, sizeof *st, _Alignof(rt_explore_status_snap), memory);
	}
	if (st != NULL)
	{
		for (uint32_t k = 0; k < rec->status.count; ++k)
		{
			st[k].path = dd_block_string(input, status[k].path);
			st[k].code = status[k].code;
			st[k].added = status[k].added;
			st[k].removed = status[k].removed;
		}
		r->status = st;
		r->status_count = rec->status.count;
	}
	const xin_target* targets = records_in(input, rec->targets, sizeof(xin_target), _Alignof(xin_target), ok);
	rt_explore_target_snap* t = NULL;
	if (targets != NULL)
	{
		t = arena_records(arena, rec->targets.count, sizeof *t, _Alignof(rt_explore_target_snap), memory);
	}
	if (t != NULL)
	{
		for (uint32_t k = 0; k < rec->targets.count; ++k)
		{
			t[k].name = dd_block_string(input, targets[k].name);
			t[k].type = dd_block_string(input, targets[k].type);
		}
		r->targets = t;
		r->target_count = rec->targets.count;
	}
}

dd_status rt_explore_unpack_request(const dd_block* input, const dd_block* index, dd_arena* arena,
                                    rt_explore_request* out)
{
	memset(out, 0, sizeof *out);
	if (input == NULL || input->magic != RT_EXPLORE_INPUT_MAGIC || input->version != RT_EXPLORE_INPUT_LAYOUT ||
	    input->size < sizeof(xin_head))
	{
		return DD_MALFORMED;
	}
	const xin_head* h = (const xin_head*)input;
	bool ok = true;
	bool memory = true;
	out->root_path = dd_block_string(input, h->root_path);
	out->root_name = dd_block_string(input, h->root_name);
	out->active_file = dd_block_string(input, h->active_file);
	out->today = h->today;
	out->review_known = h->review_known;
	out->index = index;
	if (h->histories.len != 0)
	{
		const dd_block* histories = (const dd_block*)((const uint8_t*)input + h->histories.off);
		if ((h->histories.off & 7u) != 0 || (uint64_t)h->histories.off + h->histories.len > input->size ||
		    h->histories.len < sizeof(dd_block) || histories->size != h->histories.len)
		{
			return DD_MALFORMED;
		}
		out->histories = histories;
	}

	const xin_file* files = records_in(input, h->files, sizeof(xin_file), _Alignof(xin_file), &ok);
	rt_explore_file_snap* fs = NULL;
	if (files != NULL)
	{
		fs = arena_records(arena, h->files.count, sizeof *fs, _Alignof(rt_explore_file_snap), &memory);
	}
	if (fs != NULL)
	{
		for (uint32_t i = 0; i < h->files.count; ++i)
		{
			fs[i].path = dd_block_string(input, files[i].path);
			fs[i].rel_path = dd_block_string(input, files[i].rel_path);
			fs[i].name = dd_block_string(input, files[i].name);
			fs[i].bytes = files[i].bytes;
			fs[i].modified = files[i].modified;
		}
		out->files = fs;
		out->file_count = h->files.count;
	}

	const xin_repo* repos = records_in(input, h->repos, sizeof(xin_repo), _Alignof(xin_repo), &ok);
	rt_explore_repo_snap* rs = NULL;
	if (repos != NULL)
	{
		rs = arena_records(arena, h->repos.count, sizeof *rs, _Alignof(rt_explore_repo_snap), &memory);
	}
	if (rs != NULL)
	{
		for (uint32_t i = 0; i < h->repos.count; ++i)
		{
			unpack_repo(input, &repos[i], out->histories, arena, &rs[i], &ok, &memory);
		}
		out->repos = rs;
		out->repo_count = h->repos.count;
	}

	const xin_review* reviews = records_in(input, h->reviews, sizeof(xin_review), _Alignof(xin_review), &ok);
	rt_explore_review_snap* rv = NULL;
	if (reviews != NULL)
	{
		rv = arena_records(arena, h->reviews.count, sizeof *rv, _Alignof(rt_explore_review_snap), &memory);
	}
	if (rv != NULL)
	{
		for (uint32_t i = 0; i < h->reviews.count; ++i)
		{
			rv[i].path = dd_block_string(input, reviews[i].path);
			rv[i].added = reviews[i].added;
			rv[i].removed = reviews[i].removed;
			rv[i].complexity_delta = reviews[i].complexity_delta;
			rv[i].findings = reviews[i].findings;
			rv[i].worst = reviews[i].worst;
		}
		out->reviews = rv;
		out->review_count = h->reviews.count;
	}

	out->reviewed_paths = unpack_strings(input, h->reviewed, arena, &ok, &memory);

	const xin_symbols* symbols = records_in(input, h->symbols, sizeof(xin_symbols), _Alignof(xin_symbols), &ok);
	rt_explore_symbols_snap* ss = NULL;
	if (symbols != NULL)
	{
		ss = arena_records(arena, h->symbols.count, sizeof *ss, _Alignof(rt_explore_symbols_snap), &memory);
	}
	if (ss != NULL)
	{
		for (uint32_t i = 0; i < h->symbols.count; ++i)
		{
			ss[i].path = dd_block_string(input, symbols[i].path);
			ss[i].names = unpack_strings(input, symbols[i].names, arena, &ok, &memory);
		}
		out->symbols_by_path = ss;
		out->symbols_count = h->symbols.count;
	}

	if (!ok)
	{
		memset(out, 0, sizeof *out);
		return DD_MALFORMED;
	}
	if (!memory)
	{
		memset(out, 0, sizeof *out);
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

// ---- The request, from the application's state (UI thread) ----------------------------------------------------------

typedef struct focus_block
{
	dd_block block;
	dd_ref path;
} focus_block;

static void layout_focus(dd_packer* p, const void* draft)
{
	const dd_string* path = draft;
	const dd_ref at = dd_pack_space(p, sizeof(focus_block), _Alignof(focus_block));
	const dd_ref text = dd_pack_string(p, *path);
	focus_block* out = dd_packer_at(p, at);
	if (out != NULL)
	{
		out->path = text;
	}
}

dd_string rt_explore_focus_path(void)
{
	const rt_app* app = rt_state();
	const dd_block* focus = app->explore.focus;
	if (focus != NULL)
	{
		return dd_block_string(focus, ((const focus_block*)focus)->path);
	}
	const rt_doc* doc = rt_docs_active(&app->docs);
	return doc != NULL ? rt_doc_path(doc) : (dd_string){0};
}

static dd_status gather_files(dd_arena* arena, dd_string root, rt_explore_request* req)
{
	const dd_block* listing = rt_workspace_files();
	size_t count = 0;
	const rt_workspace_file* entries = listing != NULL ? rt_workspace_files_in(listing, &count) : NULL;
	if (count == 0)
	{
		return DD_OK;
	}
	rt_explore_file_snap* files = dd_arena_array(arena, count, sizeof *files, _Alignof(rt_explore_file_snap));
	if (files == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const rt_workspace_file* e = &entries[i];
		if ((e->flags & RT_WORKSPACE_ENTRY_FOLDER) != 0)
		{
			continue;
		}
		rt_explore_file_snap* f = &files[n];
		f->rel_path = dd_block_string(listing, e->path);
		f->name = dd_block_string(listing, e->name);
		f->bytes = e->size;
		f->modified = e->modified;
		const dd_status st = rt_path_join(arena, root, f->rel_path, &f->path);
		if (st != DD_OK)
		{
			return st;
		}
		++n;
	}
	req->files = files;
	req->file_count = n;
	return DD_OK;
}

// The targets of the CMake read of folder in the projects block, or none.
static dd_status gather_targets(dd_arena* arena, const dd_block* projects, dd_string folder, rt_explore_repo_snap* rs)
{
	const size_t records = projects != NULL ? rt_cmake_record_count(projects) : 0;
	for (size_t i = 0; i < records; ++i)
	{
		const rt_cmake_record* rec = rt_cmake_record_at(projects, i);
		if (rec == NULL || rt_path_compare(dd_block_string(projects, rec->folder), folder) != 0)
		{
			continue;
		}
		size_t count = 0;
		const rt_cmake_target_record* targets = rt_cmake_record_targets(projects, rec, &count);
		if (count == 0)
		{
			return DD_OK;
		}
		rt_explore_target_snap* t = dd_arena_array(arena, count, sizeof *t, _Alignof(rt_explore_target_snap));
		if (t == NULL)
		{
			return DD_NO_MEMORY;
		}
		for (size_t k = 0; k < count; ++k)
		{
			t[k].name = dd_block_string(projects, targets[k].name);
			t[k].type = dd_block_string(projects, targets[k].type);
		}
		rs->targets = t;
		rs->target_count = count;
		return DD_OK;
	}
	return DD_OK;
}

static dd_status gather_status(dd_arena* arena, size_t repo, rt_explore_repo_snap* rs)
{
	const size_t count = rt_workspace_status_count(repo);
	if (count == 0)
	{
		return DD_OK;
	}
	rt_explore_status_snap* st = dd_arena_array(arena, count, sizeof *st, _Alignof(rt_explore_status_snap));
	if (st == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t k = 0; k < count; ++k)
	{
		dd_string path = dd_string_make(NULL, 0);
		uint32_t code = 0;
		if (!rt_workspace_status_at(repo, k, &path, &code))
		{
			continue;
		}
		st[n].path = path;
		st[n].code = code;
		st[n].added = -1;
		st[n].removed = -1;
		rt_file_status fs;
		if (rt_workspace_file_status(repo, path, &fs))
		{
			st[n].added = fs.added;
			st[n].removed = fs.removed;
		}
		++n;
	}
	rs->status = st;
	rs->status_count = n;
	return DD_OK;
}

static dd_status gather_repos(dd_arena* arena, const rt_app* app, rt_explore_request* req)
{
	const size_t count = app->workspace.repo_count;
	if (count == 0)
	{
		return DD_OK;
	}
	rt_explore_repo_snap* repos = dd_arena_array(arena, count, sizeof *repos, _Alignof(rt_explore_repo_snap));
	if (repos == NULL)
	{
		return DD_NO_MEMORY;
	}
	const dd_block* projects = rt_projects_newest_block();
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		rt_repo r;
		if (!rt_workspace_repo_at(i, &r))
		{
			continue;
		}
		rt_explore_repo_snap* rs = &repos[n++];
		rs->path = r.path;
		rs->name = r.name;
		rs->git = r.git;
		rt_repo_status status;
		memset(&status, 0, sizeof status);
		if (rt_workspace_repo_status(i, &status) && status.known)
		{
			rs->status_known = true;
			rs->branch = status.branch;
			rs->changes = status.changed + status.untracked;
		}
		if (req->histories != NULL)
		{
			rs->history = rt_git_repo_named(req->histories, r.path);
		}
		dd_status st = gather_status(arena, i, rs);
		if (st == DD_OK)
		{
			st = gather_targets(arena, projects, r.path, rs);
		}
		if (st != DD_OK)
		{
			return st;
		}
	}
	req->repos = repos;
	req->repo_count = n;
	return DD_OK;
}

static dd_status gather_review(dd_arena* arena, const rt_app* app, rt_explore_request* req)
{
	const rt_review_state* review = &app->review;
	if (review->mark_count != 0)
	{
		dd_string* keys = dd_arena_array(arena, review->mark_count, sizeof *keys, _Alignof(dd_string));
		if (keys == NULL)
		{
			return DD_NO_MEMORY;
		}
		for (size_t i = 0; i < review->mark_count; ++i)
		{
			keys[i] = review->marks[i].key;
		}
		req->reviewed_paths.p = keys;
		req->reviewed_paths.len = review->mark_count;
	}
	if (review->block == NULL)
	{
		return DD_OK;
	}
	req->review_known = true;
	const size_t count = rt_review_entry_count();
	if (count == 0)
	{
		return DD_OK;
	}
	rt_explore_review_snap* reviews = dd_arena_array(arena, count, sizeof *reviews, _Alignof(rt_explore_review_snap));
	if (reviews == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		rt_review_entry_view e;
		if (!rt_review_entry_at(i, &e))
		{
			continue;
		}
		rt_explore_review_snap* r = &reviews[n++];
		r->path = e.path;
		r->added = e.added_lines;
		r->removed = e.removed_lines;
		r->complexity_delta = e.complexity_delta;
		r->findings = e.finding_count > 0 ? (uint16_t)(e.finding_count > UINT16_MAX ? UINT16_MAX : e.finding_count) : 0;
		r->worst = (uint8_t)e.worst;
	}
	req->reviews = reviews;
	req->review_count = n;
	return DD_OK;
}

// The request rebuild_explore_model assembles, pointing at the application's state and at arena. The changed
// symbols of each file are left empty: no C module keeps C++'s _changed_file_symbols yet.
static dd_status gather_request(dd_arena* arena, rt_explore_request* req)
{
	const rt_app* app = rt_state();
	memset(req, 0, sizeof *req);
	const dd_string root = app->workspace.root;
	req->root_path = root;
	req->root_name = rt_path_leaf(root);
	req->active_file = rt_explore_focus_path();
	req->today = (uint32_t)rt_code_today_day();
	req->histories = app->history.histories;
	dd_status st = gather_files(arena, root, req);
	if (st == DD_OK)
	{
		st = gather_repos(arena, app, req);
	}
	if (st == DD_OK)
	{
		st = gather_review(arena, app, req);
	}
	return st;
}

// ---- The job (RT_JOB_EXPLORE) --------------------------------------------------------------------------------------------

static void explore_work(void* ctx, const rt_ticket ticket)
{
	const rt_explore_slot* slot = ctx;
	const dd_block* index = slot->index != NULL ? slot->index->block : NULL;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), EXPLORE_CHUNK);
	rt_explore_request req;
	const dd_block* result = NULL;
	if (rt_explore_unpack_request(slot->input.block, index, &arena, &req) == DD_OK)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, rt_alloc(), EXPLORE_CHUNK);
		if (rt_explore_model_build(&req, &scratch, &result) != DD_OK)
		{
			result = NULL;
		}
		dd_arena_free(&scratch);
	}
	dd_arena_free(&arena);
	rt_job_deliver(&rt_state()->jobs, ticket, result);
}

static void release_index(rt_explore_slot* slot)
{
	if (slot->index != NULL)
	{
		rt_input_release(slot->index);
		slot->index = NULL;
	}
}

dd_status rt_explore_build(void)
{
	rt_app* app = rt_state();
	rt_explore_state* s = &app->explore;
	if (app->workspace.root.len == 0)
	{
		return DD_OK;
	}
	rt_explore_slot* slot = &s->slots[s->started % RT_JOB_QUEUE_MAX];
	// The build started RT_JOB_QUEUE_MAX builds ago still holds the slot until its delivery is handled
	if (!rt_input_is_free(&slot->input) || slot->index != NULL)
	{
		return DD_LIMIT;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), EXPLORE_CHUNK);
	rt_explore_request req;
	const dd_block* block = NULL;
	dd_status st = gather_request(&scratch, &req);
	if (st == DD_OK)
	{
		st = rt_explore_pack_request(&req, &block);
	}
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		return st;
	}

	rt_input_init(&slot->input, block);
	rt_input* index = rt_index_input();
	if (index != NULL && index->block != NULL)
	{
		rt_input_retain(index);
		slot->index = index;
	}
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_EXPLORE);
	slot->generation = ticket.generation;
	st = rt_job_run_input(&app->jobs, ticket, &slot->input, explore_work, slot);
	if (st != DD_OK)
	{
		rt_input_release(&slot->input);
		release_index(slot);
		s->running = rt_job_running(&app->jobs, RT_JOB_EXPLORE);
		return st;
	}
	++s->started;
	s->generation = ticket.generation;
	s->running = true;
	return DD_OK;
}

static void request_trends(rt_app* app)
{
	if (!app->explore.shown || app->explore.lens != RT_LENS_TRENDS || app->trends.trends != NULL ||
	    app->history.histories == NULL || (app->trends.generation != 0 && rt_job_running(&app->jobs, RT_JOB_TRENDS)))
	{
		return;
	}
	const dd_status status = rt_trends_build();
	if (status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("Explore trends"), dd_status_name(status));
	}
}

// The wanted build is dropped: Explore is hidden, or the workspace it was asked for has gone.
static void drop_wanted_build(rt_explore_state* s)
{
	s->build_wanted = false;
	rt_ui_timer_disarm(&s->build_armed, RT_ACT_SHELL_TIMER_EXPLORE);
}

// Starts the wanted build, when one is wanted and Explore still shows. DD_LIMIT (a slot or the queue is busy) keeps it
// wanted for the next ask; any other failure is logged and drops it, so it is never left to be retried for nothing.
static void start_wanted_build(rt_explore_state* s)
{
	if (!s->build_wanted) return;
	if (!s->shown)
	{
		drop_wanted_build(s);
		return;
	}
	const dd_status status = rt_explore_build();
	if (status == DD_LIMIT) return;
	drop_wanted_build(s);
	if (status != DD_OK)
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("Explore model"), dd_status_name(status));
}

void rt_explore_refresh(void)
{
	rt_app* app = rt_state();
	if (app->explore.shown && app->history.generation == 0 && app->workspace.repo_count != 0)
	{
		(void)rt_git_history();
	}
	if (app->explore.shown)
	{
		app->explore.build_wanted = true;
		rt_ui_timer_arm(&app->explore.build_armed, RT_ACT_SHELL_TIMER_EXPLORE, RT_EXPLORE_RETRY_TICK_MS);
		start_wanted_build(&app->explore);
	}
	request_trends(app);
}

void rt_explore_timer(void)
{
	start_wanted_build(&rt_state()->explore);
}

void rt_explore_reset_workspace(void)
{
	rt_app* app = rt_state();
	rt_explore_state* s = &app->explore;
	drop_wanted_build(s);
	s->generation = 0;
	s->running = false;
	rt_block_free(s->model);
	s->model = NULL;
	(void)rt_explore_set_focus((dd_string){0});
	rt_explore_view_zoom_to_folder((dd_string){0});
	app->trends.generation = 0;
	rt_block_free(app->trends.trends);
	app->trends.trends = NULL;
}

void rt_explore_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_explore_state* s = &app->explore;
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		if (s->slots[i].index != NULL && s->slots[i].generation == ticket.generation)
		{
			release_index(&s->slots[i]);
			break;
		}
	}
	if (ticket.generation != s->generation || !rt_job_is_current(&app->jobs, ticket))
	{
		rt_block_free(result);
	}
	else
	{
		s->running = false;
		if (result != NULL)
		{
			rt_block_free(s->model);
			s->model = result;
			rt_explore_view_model_changed();
			rt_flow_invalidate(RT_INVALID_EXPLORE | RT_INVALID_LISTS | RT_INVALID_STATUS);
		}
	}
	// A slot this delivery freed may be the one a wanted build was refused for
	start_wanted_build(s);
}

const dd_block* rt_explore_model(void)
{
	return rt_state()->explore.model;
}

void rt_explore_set_lens(const rt_explore_lens lens)
{
	if ((uint32_t)lens >= RT_LENS_COUNT)
	{
		return;
	}
	rt_app* app = rt_state();
	app->explore.lens = lens;
	request_trends(app);
	rt_flow_invalidate(RT_INVALID_EXPLORE);
}

void rt_explore_set_color(const rt_explore_color color)
{
	if ((uint32_t)color >= RT_COLOR_COUNT)
	{
		return;
	}
	rt_state()->explore.color = color;
	rt_flow_invalidate(RT_INVALID_EXPLORE);
}

void rt_explore_set_dep_scope(const rt_explore_dep_scope scope)
{
	if ((uint32_t)scope >= RT_DEP_SCOPE_COUNT)
	{
		return;
	}
	rt_state()->explore.dep_scope = scope;
	rt_flow_invalidate(RT_INVALID_EXPLORE);
}

dd_status rt_explore_set_focus(const dd_string path)
{
	rt_explore_state* s = &rt_state()->explore;
	const dd_block* block = NULL;
	if (path.len != 0)
	{
		block = rt_pack(layout_focus, &path, RT_EXPLORE_FOCUS_MAGIC, RT_EXPLORE_INPUT_LAYOUT);
		if (block == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	rt_block_free(s->focus);
	s->focus = block;
	return DD_OK;
}

void rt_explore_toggle(void)
{
	rt_flow_record();
	rt_explore_show(!rt_state()->explore.shown);
}

void rt_explore_show(const bool show)
{
	rt_app* app = rt_state();
	if (show && app->timeline.shown) rt_history_show(false);
	rt_explore_state* s = &app->explore;
	if (s->shown == show)
	{
		return;
	}
	s->shown = show;
	if (!show)
	{
		drop_wanted_build(s);
		rt_block_free(s->focus);
		s->focus = NULL;
	}
	else
	{
		if (app->review.generation == 0) rt_review_restart();
		if (app->history.histories == NULL && app->history.generation != 0 && app->workspace.repo_count != 0 &&
		    !rt_job_running(&app->jobs, RT_JOB_HISTORY))
		{
			(void)rt_git_history();
		}
		rt_explore_refresh();
	}
	rt_flow_invalidate(RT_INVALID_ALL);
}

bool rt_explore_shown(void)
{
	return rt_state()->explore.shown;
}

void rt_explore_free(void)
{
	rt_app* app = rt_state();
	rt_explore_state* s = &app->explore;
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		release_index(&s->slots[i]);
	}
	rt_block_free(s->model);
	rt_block_free(s->focus);
	rt_block_free(app->trends.trends);
	s->model = NULL;
	s->focus = NULL;
	app->trends.trends = NULL;
	s->running = false;
}

dd_status rt_explore_counts_of(const dd_block* model, rt_explore_counts* out)
{
	*out = (rt_explore_counts){0};
	const rt_explore_head* h = rt_explore_head_of(model);
	if (h == NULL)
	{
		return DD_NOT_FOUND;
	}
	size_t files = 0;
	size_t hotspots = 0;
	(void)rt_explore_files(model, &files);
	(void)rt_explore_hotspots(model, &hotspots);
	out->files = files;
	out->include_edges = h->total_include_edges;
	out->hotspots = hotspots;

	// The tiles of the /index benchmark's map: layout_treemap(model, 0, {0, 0, 700, 680}, 18, 4)
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	rt_explore_tiles tiles = {0};
	const uint64_t start = sys_monotonic_ns();
	const dd_status st = rt_explore_layout_treemap(model, 0, (rt_explore_rect){0, 0, 700, 680}, 18, 4, &arena, &tiles);
	out->treemap_ms = (double)(sys_monotonic_ns() - start) / 1e6;
	out->tiles = st == DD_OK ? tiles.len : 0;
	dd_arena_free(&arena);
	return st;
}

// ---- JSON helpers ----------------------------------------------------------------------------------------------------

static void m_text(txt_json_writer* j, const char* key, const dd_string value)
{
	txt_json_writer_member_text(j, dd_string_cstr(key), value);
}

static void m_int(txt_json_writer* j, const char* key, const int64_t value)
{
	txt_json_writer_member_integer(j, dd_string_cstr(key), value);
}

static void m_num(txt_json_writer* j, const char* key, const double value)
{
	txt_json_writer_member_number(j, dd_string_cstr(key), value);
}

static void m_bool(txt_json_writer* j, const char* key, const bool value)
{
	txt_json_writer_member_boolean(j, dd_string_cstr(key), value);
}

static void m_key(txt_json_writer* j, const char* key)
{
	txt_json_writer_key(j, dd_string_cstr(key));
}

// printf into arena; *ok turns false when the arena refuses.
static dd_string fmt(dd_arena* arena, bool* ok, const char* format, ...)
{
	va_list args;
	va_start(args, format);
	va_list again;
	va_copy(again, args);
	const int n = vsnprintf(NULL, 0, format, args);
	va_end(args);
	dd_string out = dd_string_make(NULL, 0);
	if (n < 0)
	{
		va_end(again);
		*ok = false;
		return out;
	}
	char* p = dd_arena_alloc_uninit(arena, (size_t)n + 1, 1);
	if (p == NULL)
	{
		va_end(again);
		*ok = false;
		return out;
	}
	(void)vsnprintf(p, (size_t)n + 1, format, again);
	va_end(again);
	return dd_string_make((const uint8_t*)p, (size_t)n);
}

static dd_string lens_name(const rt_explore_lens lens)
{
	switch (lens)
	{
	case RT_LENS_CHANGES: return dd_string_cstr("changes");
	case RT_LENS_DEPENDENCIES: return dd_string_cstr("dependencies");
	case RT_LENS_HOTSPOTS: return dd_string_cstr("hotspots");
	case RT_LENS_TRENDS: return dd_string_cstr("trends");
	case RT_LENS_MAP:
	case RT_LENS_COUNT: return dd_string_cstr("map");
	}
	return dd_string_cstr("map");
}

static dd_string scope_name(const rt_explore_dep_scope scope)
{
	switch (scope)
	{
	case RT_DEP_REPOS: return dd_string_cstr("repos");
	case RT_DEP_TARGETS: return dd_string_cstr("targets");
	case RT_DEP_ACTIVE_FILE: return dd_string_cstr("file");
	case RT_DEP_DSM: return dd_string_cstr("dsm");
	case RT_DEP_INCLUDES:
	case RT_DEP_SCOPE_COUNT: return dd_string_cstr("includes");
	}
	return dd_string_cstr("includes");
}

// The graph a scope shows (graph_for): the matrix's scope shows the includes graph.
static rt_explore_graph_id graph_for(const rt_explore_dep_scope scope)
{
	switch (scope)
	{
	case RT_DEP_REPOS: return RT_GRAPH_REPOS;
	case RT_DEP_TARGETS: return RT_GRAPH_TARGETS;
	case RT_DEP_ACTIVE_FILE: return RT_GRAPH_ACTIVE_FILE;
	case RT_DEP_INCLUDES:
	case RT_DEP_DSM:
	case RT_DEP_SCOPE_COUNT: return RT_GRAPH_INCLUDES;
	}
	return RT_GRAPH_INCLUDES;
}

// ---- explore_info ------------------------------------------------------------------------------------------------------

void rt_explore_info_write(const dd_block* model, const rt_explore_lens lens, const rt_explore_dep_scope scope,
                           txt_json_writer* json)
{
	const rt_explore_head* h = rt_explore_head_of(model);
	if (h == NULL)
	{
		return;
	}
	const rt_explore_graph_id graph = lens == RT_LENS_CHANGES ? RT_GRAPH_IMPACT : graph_for(scope);
	size_t nodes = 0;
	size_t edges = 0;
	size_t dsm = 0;
	size_t blast = 0;
	size_t files = 0;
	size_t days = 0;
	size_t hotspots = 0;
	(void)rt_explore_graph_nodes(model, graph, &nodes);
	(void)rt_explore_graph_edges(model, graph, &edges);
	(void)rt_explore_dsm_nodes(model, &dsm);
	(void)rt_explore_blast_files(model, &blast);
	(void)rt_explore_files(model, &files);
	(void)rt_explore_days(model, &days);
	(void)rt_explore_hotspots(model, &hotspots);
	m_text(json, "lens", lens_name(lens));
	m_text(json, "dep_scope", scope_name(scope));
	m_int(json, "graph_nodes", (int64_t)nodes);
	m_int(json, "graph_edges", (int64_t)edges);
	m_int(json, "dsm_nodes", (int64_t)dsm);
	m_int(json, "dsm_cycle_cells", (int64_t)h->dsm_cycle_cells);
	m_num(json, "nccd", h->nccd);
	m_int(json, "cycle_count", (int64_t)h->cycle_count);
	m_num(json, "avg_health", h->avg_health);
	m_num(json, "line_weighted_health", h->line_weighted_health);
	m_num(json, "hotspot_health", h->hotspot_health);
	m_int(json, "changed_files", (int64_t)h->changes.total_changed_files);
	m_int(json, "blast_radius_files", (int64_t)blast);
	m_int(json, "explore_files", (int64_t)files);
	m_int(json, "explore_symbols", (int64_t)h->total_symbols);
	m_int(json, "explore_commits", (int64_t)h->total_commits);
	m_int(json, "explore_include_edges", (int64_t)h->total_include_edges);
	m_int(json, "explore_days", (int64_t)days);
	m_int(json, "explore_hotspots", (int64_t)hotspots);
}

dd_status rt_explore_info_summary(const dd_block* model, dd_arena* arena, dd_string* text)
{
	*text = dd_string_make(NULL, 0);
	const rt_explore_head* h = rt_explore_head_of(model);
	if (h == NULL)
	{
		return DD_OK;
	}
	bool ok = true;
	*text = fmt(arena, &ok,
	            ", %lu symbols, Health %.1f/10 by size, %.1f where it changes, NCCD %.2f, %lu cycles, %lu edges",
	            (unsigned long)h->total_symbols, (double)h->line_weighted_health, (double)h->hotspot_health, h->nccd,
	            (unsigned long)h->cycle_count, (unsigned long)h->total_include_edges);
	return ok ? DD_OK : DD_NO_MEMORY;
}

// ---- change_briefing -------------------------------------------------------------------------------------------------

typedef struct ranked_file
{
	double key;
	double key2;
	uint32_t file;
} ranked_file;

// Descending by key: the blast radius, most depended on first.
static int32_t by_key_desc(const void* a, const void* b)
{
	const ranked_file* x = a;
	const ranked_file* y = b;
	return x->key > y->key ? -1 : x->key < y->key ? 1 : 0;
}

// Ascending by key: the least healthy first.
static int32_t by_key_asc(const void* a, const void* b)
{
	const ranked_file* x = a;
	const ranked_file* y = b;
	return x->key < y->key ? -1 : x->key > y->key ? 1 : 0;
}

// The least healthy first, a tie within 0.05 going to the more complex.
static int32_t by_health_then_complexity(const void* a, const void* b)
{
	const ranked_file* x = a;
	const ranked_file* y = b;
	if (fabs(x->key - y->key) > 0.05)
	{
		return x->key < y->key ? -1 : 1;
	}
	return x->key2 > y->key2 ? -1 : x->key2 < y->key2 ? 1 : 0;
}

// The most repeated first, a tie going to the less healthy.
static int32_t by_duplicates_then_health(const void* a, const void* b)
{
	const ranked_file* x = a;
	const ranked_file* y = b;
	if (x->key != y->key)
	{
		return x->key > y->key ? -1 : 1;
	}
	return x->key2 < y->key2 ? -1 : x->key2 > y->key2 ? 1 : 0;
}

static dd_string role_name(const uint8_t role)
{
	static const char* const names[4] = {"core", "logic", "test", "config_docs"};
	return dd_string_cstr(names[role < 3 ? role : 3]);
}

static void write_briefing_items(const dd_block* model, const rt_explore_file* files, uint32_t max_files,
                                 txt_json_writer* json)
{
	size_t count = 0;
	const rt_explore_item* items = rt_explore_items(model, &count);
	m_key(json, "files");
	txt_json_writer_array(json);
	const size_t limit = count < max_files ? count : max_files;
	for (size_t i = 0; i < limit; ++i)
	{
		const rt_explore_item* it = &items[i];
		const rt_explore_file* f = &files[it->file_id];
		txt_json_writer_object(json);
		m_text(json, "path", rt_explore_text(model, f->path));
		m_text(json, "rel_path", rt_explore_text(model, f->rel_path));
		m_text(json, "role", role_name(it->role));
		m_int(json, "added", it->added);
		m_int(json, "removed", it->removed);
		m_int(json, "max_complexity", it->max_complexity);
		m_int(json, "max_nesting", it->max_nesting);
		m_num(json, "health_score", it->health_score);
		m_int(json, "in_degree", f->in_degree);
		m_int(json, "out_degree", f->out_degree);
		m_num(json, "instability", f->instability);
		m_bool(json, "in_cycle", it->in_cycle);
		m_int(json, "duplicate_blocks", it->duplicate_blocks);
		m_bool(json, "has_updated_test", it->has_updated_test);
		m_bool(json, "missing_test", it->missing_test);
		m_text(json, "missing_test_name", rt_explore_text(model, it->missing_test_name));
		m_bool(json, "reviewed", it->reviewed);
		m_int(json, "complexity_delta", it->complexity_delta);
		m_int(json, "findings", it->findings);
		m_num(json, "priority_score", it->priority_score);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
}

static dd_status write_briefing_blast(const dd_block* model, const rt_explore_file* files, txt_json_writer* json,
                                      dd_arena* arena)
{
	size_t count = 0;
	const uint32_t* blast = rt_explore_blast_files(model, &count);
	ranked_file* ranked = count != 0 ? dd_arena_array(arena, count, sizeof *ranked, _Alignof(ranked_file)) : NULL;
	if (count != 0 && ranked == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < count; ++i)
	{
		ranked[i].key = files[blast[i]].in_degree;
		ranked[i].key2 = 0;
		ranked[i].file = blast[i];
	}
	if (count > 1)
	{
		rt_sort(ranked, count, sizeof *ranked, by_key_desc);
	}
	m_key(json, "blast_radius");
	txt_json_writer_array(json);
	for (size_t i = 0; i < count && i < BRIEFING_BLAST_MAX; ++i)
	{
		const rt_explore_file* bf = &files[ranked[i].file];
		txt_json_writer_object(json);
		m_text(json, "path", rt_explore_text(model, bf->path));
		m_text(json, "rel_path", rt_explore_text(model, bf->rel_path));
		m_int(json, "in_degree", bf->in_degree);
		m_num(json, "health_score", bf->health_score);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	return DD_OK;
}

static dd_status write_briefing_worst(const dd_block* model, const rt_explore_file* files, size_t file_count,
                                      txt_json_writer* json, dd_arena* arena)
{
	ranked_file* ranked = file_count != 0 ? dd_arena_array(arena, file_count, sizeof *ranked, _Alignof(ranked_file))
	                                      : NULL;
	if (file_count != 0 && ranked == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t fid = 0; fid < file_count; ++fid)
	{
		const rt_explore_file* f = &files[fid];
		if (rt_code_is_code_category((rt_code_category)f->cat) && f->health_score < 8.5f)
		{
			ranked[n].key = f->health_score;
			ranked[n].key2 = 0;
			ranked[n].file = (uint32_t)fid;
			++n;
		}
	}
	if (n > 1)
	{
		rt_sort(ranked, n, sizeof *ranked, by_key_asc);
	}
	m_key(json, "worst_health_files");
	txt_json_writer_array(json);
	for (size_t i = 0; i < n && i < BRIEFING_WORST_MAX; ++i)
	{
		const rt_explore_file* wf = &files[ranked[i].file];
		txt_json_writer_object(json);
		m_text(json, "rel_path", rt_explore_text(model, wf->rel_path));
		m_num(json, "health_score", wf->health_score);
		m_int(json, "max_complexity", wf->max_complexity);
		m_int(json, "max_nesting", wf->max_nesting);
		m_bool(json, "in_cycle", wf->in_cycle);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	return DD_OK;
}

dd_status rt_explore_briefing_write(const dd_block* model, const dd_string baseline, const uint32_t max_files,
                                    txt_json_writer* json, dd_arena* arena, dd_string* summary)
{
	*summary = dd_string_make(NULL, 0);
	txt_json_writer_object(json);
	m_text(json, "baseline", baseline);
	const rt_explore_head* h = rt_explore_head_of(model);
	if (h == NULL)
	{
		m_int(json, "total_changed_files", 0);
		txt_json_writer_end_object(json);
		*summary = dd_string_cstr("No workspace model available yet.");
		return DD_OK;
	}
	const rt_explore_briefing* cb = &h->changes;
	size_t file_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &file_count);
	size_t blast = 0;
	(void)rt_explore_blast_files(model, &blast);
	m_int(json, "total_changed_files", cb->total_changed_files);
	m_int(json, "reviewed_files", cb->reviewed_files);
	m_int(json, "total_added", cb->total_added);
	m_int(json, "total_removed", cb->total_removed);
	m_int(json, "blast_radius_count", (int64_t)blast);
	m_int(json, "changed_in_cycles", cb->changed_in_cycles);
	m_int(json, "total_duplicate_blocks", cb->total_duplicate_blocks);
	m_int(json, "missing_test_count", cb->missing_test_count);
	m_num(json, "workspace_avg_health", h->avg_health);
	m_num(json, "workspace_nccd", h->nccd);
	m_int(json, "workspace_cycles", h->cycle_count);

	write_briefing_items(model, files, max_files, json);
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_status st = write_briefing_blast(model, files, json, arena);
	dd_arena_restore(arena, mark);
	if (st != DD_OK)
	{
		return st;
	}

	size_t warning_count = 0;
	const dd_ref* warnings = rt_explore_temporal_warnings(model, &warning_count);
	m_key(json, "temporal_warnings");
	txt_json_writer_array(json);
	for (size_t i = 0; i < warning_count; ++i)
	{
		txt_json_writer_text(json, rt_explore_text(model, warnings[i]));
	}
	txt_json_writer_end_array(json);

	st = write_briefing_worst(model, files, file_count, json, arena);
	dd_arena_restore(arena, mark);
	if (st != DD_OK)
	{
		return st;
	}
	txt_json_writer_end_object(json);

	bool ok = true;
	*summary =
		fmt(arena, &ok,
	        "Change Briefing: %lu changed (+%lld \xE2\x88\x92%lld, %lu reviewed), %lu blast-radius files, %lu in "
	        "cycles, %lu dup blocks, %lu missing tests | Workspace Health %.1f/10, NCCD %.2f, %lu cycles",
	        (unsigned long)cb->total_changed_files, (long long)cb->total_added, (long long)cb->total_removed,
	        (unsigned long)cb->reviewed_files, (unsigned long)blast, (unsigned long)cb->changed_in_cycles,
	        (unsigned long)cb->total_duplicate_blocks, (unsigned long)cb->missing_test_count, (double)h->avg_health,
	        h->nccd, (unsigned long)h->cycle_count);
	return ok ? DD_OK : DD_NO_MEMORY;
}

// ---- code_quality ------------------------------------------------------------------------------------------------------

// The penalties and their reasons (write_penalties).
static void write_penalties(const dd_block* model, const rt_explore_file* f, const rt_explore_health* hb, uint16_t dups,
                            txt_json_writer* json, dd_arena* arena, bool* ok)
{
	m_key(json, "penalties");
	txt_json_writer_object(json);
	m_num(json, "complexity", hb->complexity);
	m_num(json, "nesting", hb->nesting);
	m_num(json, "size", hb->size);
	m_num(json, "coupling", hb->coupling);
	m_num(json, "cycle", hb->cycle);
	m_num(json, "duplication", hb->duplication);
	txt_json_writer_end_object(json);
	m_key(json, "reasons");
	txt_json_writer_array(json);
	if (hb->complexity >= 0.25f)
	{
		const dd_string worst = rt_explore_text(model, f->worst_fn_name);
		if (worst.len != 0)
		{
			txt_json_writer_text(json, fmt(arena, ok, "cx %u (%.*s @ L%lu)", (unsigned)f->max_complexity,
			                               (int)worst.len, (const char*)worst.p, (unsigned long)f->worst_fn_line));
		}
		else
		{
			txt_json_writer_text(json, fmt(arena, ok, "cx %u", (unsigned)f->max_complexity));
		}
	}
	if (hb->nesting >= 0.25f)
	{
		txt_json_writer_text(json, fmt(arena, ok, "nesting %u", (unsigned)f->max_nesting));
	}
	if (hb->size >= 0.25f)
	{
		dd_string bytes = dd_string_make(NULL, 0);
		if (rt_code_format_bytes(f->bytes, arena, &bytes) != DD_OK)
		{
			*ok = false;
		}
		txt_json_writer_text(json, fmt(arena, ok, "size %.*s", (int)bytes.len, (const char*)bytes.p));
	}
	if (hb->duplication >= 0.25f)
	{
		txt_json_writer_text(json, fmt(arena, ok, "%u duplicate blocks", (unsigned)dups));
	}
	if (hb->coupling >= 0.25f)
	{
		txt_json_writer_text(json, fmt(arena, ok, "Ce %lu imports", (unsigned long)f->out_degree));
	}
	if (hb->cycle > 0.0f)
	{
		txt_json_writer_text(json, dd_string_cstr("dependency cycle"));
	}
	txt_json_writer_end_array(json);
}

// The query's file: by its path, else by its workspace-relative path or its name in any case. False for none.
static bool find_query_file(const dd_block* model, const dd_string query, dd_arena* arena, uint32_t* file)
{
	uint8_t* norm = query.len != 0 ? dd_arena_alloc_uninit(arena, query.len, 1) : NULL;
	if (query.len == 0 || norm == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < query.len; ++i)
	{
		norm[i] = query.p[i] == '\\' ? (uint8_t)'/' : query.p[i];
	}
	const dd_string q = dd_string_make(norm, query.len);
	if (rt_explore_find_file(model, q, file))
	{
		return true;
	}
	size_t count = 0;
	const rt_explore_file* files = rt_explore_files(model, &count);
	for (size_t fid = 0; fid < count; ++fid)
	{
		if (txt_icmp(rt_explore_text(model, files[fid].rel_path), q) == 0 ||
		    txt_icmp(rt_explore_text(model, files[fid].name), q) == 0)
		{
			*file = (uint32_t)fid;
			return true;
		}
	}
	return false;
}

static void write_file_links(const dd_block* model, const rt_explore_file* files, uint32_t fid, txt_json_writer* json)
{
	size_t edge_count = 0;
	const rt_explore_edge* edges = rt_explore_raw_edges(model, &edge_count);
	m_key(json, "imports");
	txt_json_writer_array(json);
	size_t shown = 0;
	for (size_t i = 0; i < edge_count && shown < QUALITY_LIST_MAX; ++i)
	{
		if (edges[i].from == fid)
		{
			txt_json_writer_text(json, rt_explore_text(model, files[edges[i].to].rel_path));
			++shown;
		}
	}
	txt_json_writer_end_array(json);
	m_key(json, "dependents");
	txt_json_writer_array(json);
	shown = 0;
	for (size_t i = 0; i < edge_count && shown < QUALITY_LIST_MAX; ++i)
	{
		if (edges[i].to == fid && edges[i].from != fid)
		{
			txt_json_writer_text(json, rt_explore_text(model, files[edges[i].from].rel_path));
			++shown;
		}
	}
	txt_json_writer_end_array(json);

	size_t couple_count = 0;
	const rt_explore_couple* couples = rt_explore_couples(model, &couple_count);
	m_key(json, "temporal_partners");
	txt_json_writer_array(json);
	for (size_t i = 0; i < couple_count; ++i)
	{
		const rt_explore_couple* tp = &couples[i];
		if (tp->file_a != fid && tp->file_b != fid)
		{
			continue;
		}
		const uint32_t other = tp->file_a == fid ? tp->file_b : tp->file_a;
		txt_json_writer_object(json);
		m_text(json, "rel_path", rt_explore_text(model, files[other].rel_path));
		m_int(json, "shared_commits", tp->shared_commits);
		m_num(json, "strength", tp->strength);
		m_bool(json, "cross_folder", tp->cross_folder);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
}

typedef struct ranked_symbol
{
	const rt_symbol* symbol;
	uint32_t file; // the model's file id
} ranked_symbol;

// The most complex first, a tie going to the longer.
static int32_t by_complexity_then_length(const void* a, const void* b)
{
	const rt_symbol* x = ((const ranked_symbol*)a)->symbol;
	const rt_symbol* y = ((const ranked_symbol*)b)->symbol;
	if (x->complexity != y->complexity)
	{
		return x->complexity > y->complexity ? -1 : 1;
	}
	const int64_t lx = (int64_t)x->end_line - x->line;
	const int64_t ly = (int64_t)y->end_line - y->line;
	return lx > ly ? -1 : lx < ly ? 1 : 0;
}

// The most complex first, a tie going to the deeper nested.
static int32_t by_complexity_then_nesting(const void* a, const void* b)
{
	const rt_symbol* x = ((const ranked_symbol*)a)->symbol;
	const rt_symbol* y = ((const ranked_symbol*)b)->symbol;
	if (x->complexity != y->complexity)
	{
		return x->complexity > y->complexity ? -1 : 1;
	}
	return x->max_nesting > y->max_nesting ? -1 : x->max_nesting < y->max_nesting ? 1 : 0;
}

static void write_function(const dd_block* model, const dd_block* index, const ranked_symbol* r, bool with_path,
                           txt_json_writer* json)
{
	const rt_symbol* s = r->symbol;
	const uint32_t end_line = s->end_line > s->line ? s->end_line : s->line;
	txt_json_writer_object(json);
	m_text(json, "name", rt_index_name_in(index, s->name));
	m_text(json, "scope", s->scope != 0 ? rt_index_name_in(index, s->scope) : dd_string_make(NULL, 0));
	if (with_path)
	{
		size_t count = 0;
		const rt_explore_file* files = rt_explore_files(model, &count);
		m_text(json, "rel_path", rt_explore_text(model, files[r->file].rel_path));
	}
	m_int(json, "line", (int64_t)s->line + 1);
	m_int(json, "end_line", (int64_t)end_line + 1);
	m_int(json, "lines", (int64_t)(end_line - s->line) + 1);
	m_int(json, "complexity", s->complexity);
	m_int(json, "max_nesting", s->max_nesting);
	txt_json_writer_end_object(json);
}

static dd_status write_file_functions(const dd_block* model, const dd_block* index, const rt_explore_file* f,
                                      uint32_t fid, uint32_t limit, txt_json_writer* json, dd_arena* arena)
{
	m_key(json, "complex_functions");
	txt_json_writer_array(json);
	uint32_t idx_fid = 0;
	if (index != NULL && rt_index_find_file_in(index, rt_explore_text(model, f->path), &idx_fid))
	{
		const rt_symbol_view syms = rt_index_in_file_in(index, idx_fid);
		ranked_symbol* fns = syms.len != 0 ? dd_arena_array(arena, syms.len, sizeof *fns, _Alignof(ranked_symbol))
		                                   : NULL;
		if (syms.len != 0 && fns == NULL)
		{
			return DD_NO_MEMORY;
		}
		size_t n = 0;
		for (size_t i = 0; i < syms.len; ++i)
		{
			const rt_symbol* s = &syms.p[i];
			if (s->complexity > 0 || s->end_line > s->line + QUALITY_LONG_FUNCTION)
			{
				fns[n].symbol = s;
				fns[n].file = fid;
				++n;
			}
		}
		if (n > 1)
		{
			rt_sort(fns, n, sizeof *fns, by_complexity_then_length);
		}
		for (size_t i = 0; i < n && i < limit; ++i)
		{
			write_function(model, index, &fns[i], false, json);
		}
	}
	txt_json_writer_end_array(json);
	return DD_OK;
}

// One file's audit (file_quality_result).
static dd_status write_file_quality(const dd_block* model, const dd_block* index, uint32_t fid, uint32_t limit,
                                    txt_json_writer* json, dd_arena* arena, dd_string* summary)
{
	size_t count = 0;
	const rt_explore_file* files = rt_explore_files(model, &count);
	const rt_explore_file* f = &files[fid];
	const dd_string path = rt_explore_text(model, f->path);
	rt_explore_duplicates dup_locs;
	memset(&dup_locs, 0, sizeof dup_locs);
	dd_status st = rt_explore_find_duplicates(path, limit, arena, &dup_locs);
	if (st != DD_OK)
	{
		memset(&dup_locs, 0, sizeof dup_locs);
	}
	const uint16_t dups = f->duplicate_blocks > 0 ? f->duplicate_blocks : rt_explore_count_duplicates(path);
	rt_explore_file copy = *f;
	copy.duplicate_blocks = dups;
	const rt_explore_health hb = rt_explore_health_of(&copy);
	bool ok = true;

	txt_json_writer_object(json);
	m_text(json, "path", path);
	m_text(json, "rel_path", rt_explore_text(model, f->rel_path));
	m_text(json, "category", rt_code_category_name((rt_code_category)f->cat));
	m_bool(json, "is_test", f->is_test);
	m_bool(json, "is_generated", f->is_generated);
	m_int(json, "bytes", (int64_t)f->bytes);
	m_int(json, "symbols", f->symbols);
	m_num(json, "health_score", hb.score);
	m_int(json, "max_complexity", f->max_complexity);
	m_int(json, "total_complexity", f->total_complexity);
	m_int(json, "max_nesting", f->max_nesting);
	m_text(json, "worst_fn", rt_explore_text(model, f->worst_fn_name));
	m_int(json, "worst_fn_line", f->worst_fn_line);
	m_int(json, "in_degree", f->in_degree);
	m_int(json, "out_degree", f->out_degree);
	m_num(json, "instability", f->instability);
	m_bool(json, "in_cycle", f->in_cycle);
	m_int(json, "duplicate_blocks", dups);
	m_int(json, "commits", f->commits);
	m_int(json, "churn_lines", f->churn_lines);
	m_int(json, "sum_of_coupling", f->sum_of_coupling);
	write_penalties(model, f, &hb, dups, json, arena, &ok);

	m_key(json, "duplicate_locations");
	txt_json_writer_array(json);
	for (size_t i = 0; i < dup_locs.len; ++i)
	{
		txt_json_writer_object(json);
		m_int(json, "line_a", dup_locs.p[i].line_a);
		m_int(json, "line_b", dup_locs.p[i].line_b);
		m_text(json, "snippet", dup_locs.p[i].snippet);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);

	write_file_links(model, files, fid, json);
	st = write_file_functions(model, index, f, fid, limit, json, arena);
	if (st != DD_OK)
	{
		return st;
	}
	txt_json_writer_end_object(json);

	const dd_string rel = rt_explore_text(model, f->rel_path);
	*summary = fmt(arena, &ok,
	               "%.*s: Health %.1f/10, max cx %u (nest %u), Ca %lu / Ce %lu (I=%.2f), %u dup blocks, "
	               "%lu commits",
	               (int)rel.len, (const char*)rel.p, (double)f->health_score, (unsigned)f->max_complexity,
	               (unsigned)f->max_nesting, (unsigned long)f->in_degree, (unsigned long)f->out_degree,
	               (double)f->instability, (unsigned)dups, (unsigned long)f->commits);
	return ok ? DD_OK : DD_NO_MEMORY;
}

static bool in_scope(const dd_block* model, const rt_explore_file* f, const rt_explore_quality_query* q)
{
	if (q->prefix.len != 0)
	{
		const dd_string rel = rt_explore_text(model, f->rel_path);
		if (rel.len < q->prefix.len || txt_icmp(dd_string_make(rel.p, q->prefix.len), q->prefix) != 0)
		{
			return false;
		}
	}
	if (q->exclude_tests && f->is_test)
	{
		return false;
	}
	if (q->exclude_generated && f->is_generated)
	{
		return false;
	}
	return true;
}

static void write_cycles(const dd_block* model, const rt_explore_file* files, const rt_explore_quality_query* q,
                         txt_json_writer* json)
{
	size_t count = 0;
	const rt_explore_cycle* cycles = rt_explore_cycles(model, &count);
	m_key(json, "cycles");
	txt_json_writer_array(json);
	size_t shown = 0;
	for (size_t c = 0; c < count; ++c)
	{
		size_t n = 0;
		const uint32_t* ids = rt_explore_cycle_files(model, &cycles[c], &n);
		if (q->prefix.len != 0)
		{
			bool any_in = false;
			for (size_t i = 0; i < n && !any_in; ++i)
			{
				any_in = in_scope(model, &files[ids[i]], q);
			}
			if (!any_in)
			{
				continue;
			}
		}
		txt_json_writer_object(json);
		m_int(json, "size", (int64_t)n);
		m_key(json, "files");
		txt_json_writer_array(json);
		for (size_t i = 0; i < n && i < QUALITY_CYCLE_FILES_MAX; ++i)
		{
			txt_json_writer_text(json, rt_explore_text(model, files[ids[i]].rel_path));
		}
		txt_json_writer_end_array(json);
		txt_json_writer_end_object(json);
		if (++shown >= q->limit)
		{
			break;
		}
	}
	txt_json_writer_end_array(json);
}

static dd_status write_worst_files(const dd_block* model, const rt_explore_file* files, const uint32_t* code_fids,
                                   size_t code_count, uint32_t limit, txt_json_writer* json, dd_arena* arena)
{
	ranked_file* ranked = code_count != 0 ? dd_arena_array(arena, code_count, sizeof *ranked, _Alignof(ranked_file))
	                                      : NULL;
	if (code_count != 0 && ranked == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < code_count; ++i)
	{
		ranked[i].key = files[code_fids[i]].health_score;
		ranked[i].key2 = files[code_fids[i]].max_complexity;
		ranked[i].file = code_fids[i];
	}
	if (code_count > 1)
	{
		rt_sort(ranked, code_count, sizeof *ranked, by_health_then_complexity);
	}
	bool ok = true;
	m_key(json, "worst_files");
	txt_json_writer_array(json);
	for (size_t i = 0; i < code_count && i < limit; ++i)
	{
		const rt_explore_file* f = &files[ranked[i].file];
		const rt_explore_health hb = rt_explore_health_of(f);
		txt_json_writer_object(json);
		m_text(json, "rel_path", rt_explore_text(model, f->rel_path));
		m_num(json, "health_score", f->health_score);
		m_int(json, "max_complexity", f->max_complexity);
		m_int(json, "total_complexity", f->total_complexity);
		m_int(json, "max_nesting", f->max_nesting);
		m_int(json, "duplicate_blocks", f->duplicate_blocks);
		m_text(json, "worst_fn", rt_explore_text(model, f->worst_fn_name));
		m_int(json, "worst_fn_line", f->worst_fn_line);
		m_int(json, "bytes", (int64_t)f->bytes);
		m_int(json, "in_degree", f->in_degree);
		m_int(json, "out_degree", f->out_degree);
		m_num(json, "instability", f->instability);
		m_bool(json, "in_cycle", f->in_cycle);
		m_int(json, "commits", f->commits);
		m_int(json, "churn_lines", f->churn_lines);
		m_bool(json, "is_test", f->is_test);
		write_penalties(model, f, &hb, f->duplicate_blocks, json, arena, &ok);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	return ok ? DD_OK : DD_NO_MEMORY;
}

static void write_hotspots(const dd_block* model, const rt_explore_file* files, const rt_explore_quality_query* q,
                           txt_json_writer* json)
{
	size_t count = 0;
	const rt_explore_hotspot* hotspots = rt_explore_hotspots(model, &count);
	m_key(json, "hotspots");
	txt_json_writer_array(json);
	size_t shown = 0;
	for (size_t i = 0; i < count && shown < q->limit; ++i)
	{
		const rt_explore_file* f = &files[hotspots[i].file_id];
		if (!in_scope(model, f, q))
		{
			continue;
		}
		txt_json_writer_object(json);
		m_text(json, "rel_path", rt_explore_text(model, f->rel_path));
		m_num(json, "score", hotspots[i].score);
		m_num(json, "health_score", f->health_score);
		m_int(json, "max_complexity", f->max_complexity);
		m_int(json, "commits", f->commits);
		m_int(json, "churn_lines", f->churn_lines);
		m_int(json, "in_degree", f->in_degree);
		txt_json_writer_end_object(json);
		++shown;
	}
	txt_json_writer_end_array(json);
}

// The workspace's functions of Cognitive Complexity 10 or more, in scope, the most complex first.
static dd_status write_complex_functions(const dd_block* model, const dd_block* index, const rt_explore_file* files,
                                         const rt_explore_quality_query* q, txt_json_writer* json, dd_arena* arena)
{
	size_t count = 0;
	const rt_symbol* syms = index != NULL ? rt_index_symbols_in(index, &count) : NULL;
	size_t candidates = 0;
	for (size_t i = 0; i < count; ++i)
	{
		candidates += syms[i].complexity >= QUALITY_COMPLEX_MIN ? 1 : 0;
	}
	ranked_symbol* fns = candidates != 0 ? dd_arena_array(arena, candidates, sizeof *fns, _Alignof(ranked_symbol))
	                                     : NULL;
	if (candidates != 0 && fns == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	uint32_t last_index_file = UINT32_MAX;
	bool last_in = false;
	uint32_t last_fid = 0;
	for (size_t i = 0; i < count && n < candidates; ++i)
	{
		const rt_symbol* s = &syms[i];
		if (s->complexity < QUALITY_COMPLEX_MIN)
		{
			continue;
		}
		if (s->file != last_index_file)
		{
			last_index_file = s->file;
			last_in = rt_explore_find_file(model, rt_index_file_in(index, s->file), &last_fid) &&
			          in_scope(model, &files[last_fid], q);
		}
		if (last_in)
		{
			fns[n].symbol = s;
			fns[n].file = last_fid;
			++n;
		}
	}
	if (n > 1)
	{
		rt_sort(fns, n, sizeof *fns, by_complexity_then_nesting);
	}
	m_key(json, "complex_functions");
	txt_json_writer_array(json);
	for (size_t i = 0; i < n && i < q->limit; ++i)
	{
		write_function(model, index, &fns[i], true, json);
	}
	txt_json_writer_end_array(json);
	return DD_OK;
}

static size_t write_couples(const dd_block* model, const rt_explore_file* files, const rt_explore_quality_query* q,
                            txt_json_writer* json)
{
	size_t count = 0;
	const rt_explore_couple* couples = rt_explore_couples(model, &count);
	m_key(json, "temporal_couples");
	txt_json_writer_array(json);
	size_t shown = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const rt_explore_couple* tp = &couples[i];
		if (q->prefix.len != 0 && !in_scope(model, &files[tp->file_a], q) && !in_scope(model, &files[tp->file_b], q))
		{
			continue;
		}
		txt_json_writer_object(json);
		m_text(json, "file_a", rt_explore_text(model, files[tp->file_a].rel_path));
		m_text(json, "file_b", rt_explore_text(model, files[tp->file_b].rel_path));
		m_int(json, "shared_commits", tp->shared_commits);
		m_num(json, "strength", tp->strength);
		m_bool(json, "cross_folder", tp->cross_folder);
		txt_json_writer_end_object(json);
		if (++shown >= q->limit)
		{
			break;
		}
	}
	txt_json_writer_end_array(json);
	return shown;
}

// A folder's roll-up (folder_agg): the first part of a path below the prefix.
typedef struct folder_agg
{
	dd_string name;
	double health_sum;
	double avg; // health_sum / files, for the sort
	uint32_t files;
	uint32_t dups;
	uint32_t cyclic;
	uint32_t worst_fid;
	float worst_health;
	uint16_t max_cx;
} folder_agg;

// The least healthy first (within 0.01), a tie going to the larger.
static int32_t by_folder_health(const void* a, const void* b)
{
	const folder_agg* x = a;
	const folder_agg* y = b;
	if (fabs(x->avg - y->avg) > 0.01)
	{
		return x->avg < y->avg ? -1 : 1;
	}
	return x->files > y->files ? -1 : x->files < y->files ? 1 : 0;
}

static dd_status write_folders(const dd_block* model, const rt_explore_file* files, const uint32_t* code_fids,
                               size_t code_count, const rt_explore_quality_query* q, txt_json_writer* json,
                               dd_arena* arena)
{
	folder_agg* folders = code_count != 0 ? dd_arena_array(arena, code_count, sizeof *folders, _Alignof(folder_agg))
	                                      : NULL;
	if (code_count != 0 && folders == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t folder_count = 0;
	for (size_t i = 0; i < code_count; ++i)
	{
		const uint32_t fid = code_fids[i];
		const rt_explore_file* f = &files[fid];
		const dd_string rel = rt_explore_text(model, f->rel_path);
		const size_t skip = q->prefix.len < rel.len ? q->prefix.len : rel.len;
		const dd_string rem = dd_string_make(rel.p + skip, rel.len - skip);
		size_t slash = 0;
		while (slash < rem.len && rem.p[slash] != '/')
		{
			++slash;
		}
		const dd_string key = slash == rem.len ? dd_string_cstr("(root)") : dd_string_make(rem.p, slash);
		folder_agg* agg = NULL;
		for (size_t k = 0; k < folder_count; ++k)
		{
			if (txt_icmp(folders[k].name, key) == 0)
			{
				agg = &folders[k];
				break;
			}
		}
		if (agg == NULL)
		{
			agg = &folders[folder_count++];
			memset(agg, 0, sizeof *agg);
			agg->name = key;
			agg->worst_health = 11.0f;
		}
		++agg->files;
		agg->health_sum += (double)f->health_score;
		agg->max_cx = agg->max_cx > f->max_complexity ? agg->max_cx : f->max_complexity;
		agg->dups += f->duplicate_blocks;
		agg->cyclic += f->in_cycle ? 1u : 0u;
		if (f->health_score < agg->worst_health)
		{
			agg->worst_health = f->health_score;
			agg->worst_fid = fid;
		}
	}
	for (size_t k = 0; k < folder_count; ++k)
	{
		folders[k].avg = folders[k].files != 0 ? folders[k].health_sum / folders[k].files : 10.0;
	}
	if (folder_count > 1)
	{
		rt_sort(folders, folder_count, sizeof *folders, by_folder_health);
	}
	const size_t shown = q->limit > QUALITY_FOLDERS_MIN ? q->limit : QUALITY_FOLDERS_MIN;
	m_key(json, "folders");
	txt_json_writer_array(json);
	for (size_t k = 0; k < folder_count && k < shown; ++k)
	{
		const folder_agg* ag = &folders[k];
		const rt_explore_file* wf = &files[ag->worst_fid];
		txt_json_writer_object(json);
		m_text(json, "folder", ag->name);
		m_int(json, "files", ag->files);
		m_num(json, "avg_health", ag->avg);
		m_int(json, "max_complexity", ag->max_cx);
		m_int(json, "duplicate_blocks", ag->dups);
		m_int(json, "cyclic_files", ag->cyclic);
		m_text(json, "worst_file", rt_explore_text(model, wf->rel_path));
		m_num(json, "worst_health", wf->health_score);
		m_text(json, "worst_fn", rt_explore_text(model, wf->worst_fn_name));
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	return DD_OK;
}

static dd_status write_duplicated(const dd_block* model, const rt_explore_file* files, const uint32_t* code_fids,
                                  size_t code_count, uint32_t limit, txt_json_writer* json, dd_arena* arena)
{
	ranked_file* ranked = code_count != 0 ? dd_arena_array(arena, code_count, sizeof *ranked, _Alignof(ranked_file))
	                                      : NULL;
	if (code_count != 0 && ranked == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < code_count; ++i)
	{
		const rt_explore_file* f = &files[code_fids[i]];
		if (f->duplicate_blocks >= 2)
		{
			ranked[n].key = f->duplicate_blocks;
			ranked[n].key2 = f->health_score;
			ranked[n].file = code_fids[i];
			++n;
		}
	}
	if (n > 1)
	{
		rt_sort(ranked, n, sizeof *ranked, by_duplicates_then_health);
	}
	m_key(json, "duplicated_files");
	txt_json_writer_array(json);
	for (size_t i = 0; i < n && i < limit; ++i)
	{
		const rt_explore_file* df = &files[ranked[i].file];
		txt_json_writer_object(json);
		m_text(json, "rel_path", rt_explore_text(model, df->rel_path));
		m_int(json, "duplicate_blocks", df->duplicate_blocks);
		m_num(json, "health_score", df->health_score);
		m_int(json, "max_complexity", df->max_complexity);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	return DD_OK;
}

// The workspace's audit, or a folder's (workspace_quality_result).
static dd_status write_workspace_quality(const dd_block* model, const dd_block* index,
                                         const rt_explore_quality_query* q, txt_json_writer* json, dd_arena* arena,
                                         dd_string* summary)
{
	const rt_explore_head* h = rt_explore_head_of(model);
	size_t file_count = 0;
	const rt_explore_file* files = rt_explore_files(model, &file_count);
	uint32_t* code_fids = file_count != 0 ? dd_arena_array(arena, file_count, sizeof *code_fids, _Alignof(uint32_t))
	                                      : NULL;
	if (file_count != 0 && code_fids == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t code_count = 0;
	double health_sum = 0.0;
	uint32_t scoped_cycles = 0;
	for (size_t fid = 0; fid < file_count; ++fid)
	{
		const rt_explore_file* f = &files[fid];
		if (!rt_code_is_code_category((rt_code_category)f->cat) || !in_scope(model, f, q))
		{
			continue;
		}
		health_sum += (double)f->health_score;
		scoped_cycles += f->in_cycle ? 1u : 0u;
		code_fids[code_count++] = (uint32_t)fid;
	}
	const double shown_health = code_count > 0 ? health_sum / (double)code_count : (double)h->avg_health;
	const uint32_t cyclic = q->prefix.len == 0 ? h->cyclic_files : scoped_cycles;
	size_t dsm = 0;
	(void)rt_explore_dsm_nodes(model, &dsm);

	txt_json_writer_object(json);
	m_text(json, "path_prefix", q->prefix);
	m_num(json, "avg_health", shown_health);
	m_num(json, "nccd", h->nccd);
	m_int(json, "cycle_count", h->cycle_count);
	m_int(json, "cyclic_files", cyclic);
	m_int(json, "dsm_cycle_cells", h->dsm_cycle_cells);
	m_int(json, "total_files", (int64_t)file_count);
	m_int(json, "code_files", (int64_t)code_count);
	m_int(json, "total_symbols", h->total_symbols);
	m_int(json, "total_edges", h->total_include_edges);
	m_int(json, "total_commits", h->total_commits);

	write_cycles(model, files, q, json);
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_status st = write_worst_files(model, files, code_fids, code_count, q->limit, json, arena);
	dd_arena_restore(arena, mark);
	if (st != DD_OK)
	{
		return st;
	}
	write_hotspots(model, files, q, json);
	st = write_complex_functions(model, index, files, q, json, arena);
	dd_arena_restore(arena, mark);
	if (st != DD_OK)
	{
		return st;
	}
	const size_t couples_shown = write_couples(model, files, q, json);
	st = write_folders(model, files, code_fids, code_count, q, json, arena);
	dd_arena_restore(arena, mark);
	if (st == DD_OK)
	{
		st = write_duplicated(model, files, code_fids, code_count, q->limit, json, arena);
		dd_arena_restore(arena, mark);
	}
	if (st != DD_OK)
	{
		return st;
	}
	txt_json_writer_end_object(json);

	bool ok = true;
	const dd_string scope = q->prefix.len != 0
	                            ? fmt(arena, &ok, " (%.*s)", (int)q->prefix.len, (const char*)q->prefix.p)
	                            : dd_string_make(NULL, 0);
	*summary = fmt(arena, &ok,
	               "Code Quality%.*s: Health %.1f/10, NCCD %.2f, %lu cycles (%lu cyclic files), %lu code files, %lu "
	               "edges, %lu commits, %lu temporal couples",
	               (int)scope.len, scope.len != 0 ? (const char*)scope.p : "", shown_health, h->nccd,
	               (unsigned long)h->cycle_count, (unsigned long)cyclic, (unsigned long)code_count,
	               (unsigned long)h->total_include_edges, (unsigned long)h->total_commits,
	               (unsigned long)couples_shown);
	return ok ? DD_OK : DD_NO_MEMORY;
}

dd_status rt_explore_quality_write(const dd_block* model, const dd_block* index, const rt_explore_quality_query* query,
                                   txt_json_writer* json, dd_arena* arena, dd_string* summary)
{
	*summary = dd_string_make(NULL, 0);
	if (rt_explore_head_of(model) == NULL)
	{
		txt_json_writer_object(json);
		m_bool(json, "ready", false);
		txt_json_writer_end_object(json);
		*summary = dd_string_cstr("No workspace model available yet.");
		return DD_OK;
	}
	rt_explore_quality_query q = *query;
	q.limit = q.limit < 1 ? 1 : q.limit > 50 ? 50 : q.limit;
	if (q.path.len != 0)
	{
		uint32_t fid = 0;
		if (!find_query_file(model, q.path, arena, &fid))
		{
			bool ok = true;
			*summary = fmt(arena, &ok, "File '%.*s' not found in workspace.", (int)q.path.len, (const char*)q.path.p);
			return DD_NOT_FOUND;
		}
		return write_file_quality(model, index, fid, q.limit, json, arena, summary);
	}
	return write_workspace_quality(model, index, &q, json, arena, summary);
}

// ---- The three documents, into an arena -------------------------------------------------------------------------------

typedef enum json_kind
{
	JSON_INFO = 0,
	JSON_BRIEFING,
	JSON_QUALITY,
} json_kind;

static dd_status write_kind(const json_kind kind, txt_json_writer* json, dd_arena* arena)
{
	const rt_app* app = rt_state();
	const rt_explore_state* s = &app->explore;
	dd_string summary = dd_string_make(NULL, 0);
	switch (kind)
	{
	case JSON_INFO:
		txt_json_writer_object(json);
		m_bool(json, "explore_open", s->shown);
		rt_explore_info_write(s->model, s->lens, s->dep_scope, json);
		txt_json_writer_end_object(json);
		return DD_OK;
	case JSON_BRIEFING:
	{
		dd_string baseline = dd_string_cstr("HEAD");
		const dd_status st = rt_review_baseline_label(arena, &baseline);
		if (st != DD_OK)
		{
			return st;
		}
		return rt_explore_briefing_write(s->model, baseline, BRIEFING_DEFAULT_FILES, json, arena, &summary);
	}
	case JSON_QUALITY:
	{
		rt_explore_quality_query q;
		memset(&q, 0, sizeof q);
		q.exclude_tests = true;
		q.exclude_generated = true;
		q.limit = QUALITY_DEFAULT_LIMIT;
		const rt_input* index = rt_index_input();
		return rt_explore_quality_write(s->model, index != NULL ? index->block : NULL, &q, json, arena, &summary);
	}
	}
	return DD_INVALID_ARGUMENT;
}

// Writes the document twice: once to measure it, then into storage of that size in arena.
static dd_status json_into(const json_kind kind, dd_arena* arena, dd_string* out)
{
	*out = dd_string_make(NULL, 0);
	txt_json_writer* json = dd_arena_alloc(arena, sizeof *json, _Alignof(txt_json_writer));
	if (json == NULL)
	{
		return DD_NO_MEMORY;
	}
	const dd_arena_mark mark = dd_arena_save(arena);
	txt_json_writer_init(json, dd_slice_u8_make(NULL, 0));
	dd_status st = write_kind(kind, json, arena);
	const size_t length = txt_json_writer_length(json);
	dd_arena_restore(arena, mark);
	if (st != DD_OK)
	{
		return st;
	}
	uint8_t* storage = dd_arena_alloc_uninit(arena, length != 0 ? length : 1, 1);
	if (storage == NULL)
	{
		return DD_NO_MEMORY;
	}
	const dd_arena_mark written = dd_arena_save(arena);
	txt_json_writer_init(json, dd_slice_u8_make(storage, length));
	st = write_kind(kind, json, arena);
	dd_arena_restore(arena, written);
	if (st != DD_OK)
	{
		return st;
	}
	return txt_json_writer_finish(json, out);
}

dd_status rt_explore_info_json(dd_arena* arena, dd_string* json)
{
	return json_into(JSON_INFO, arena, json);
}

dd_status rt_explore_briefing_json(dd_arena* arena, dd_string* json)
{
	return json_into(JSON_BRIEFING, arena, json);
}

dd_status rt_explore_quality_json(dd_arena* arena, dd_string* json)
{
	return json_into(JSON_QUALITY, arena, json);
}
