// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The review's inputs (app_review.cpp's read side). The snapshot is taken on the UI thread and packed as a block with
// magic RRSN. The collect runs inside RT_JOB_REVIEW: it lists the untracked folders, sorts and dedupes each repository's paths,
// applies the budgets, and reads each baseline and current text into the job's scratch.
#include "rt_reviewinputs.h"
#include "rt_sort.h"

#include "rt_app.h"
#include "rt_disk.h"
#include "rt_git.h"
#include "rt_proc.h"
#include "rt_review.h"
#include "rt_seams.h"
#include "rt_workspace.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/pool.h"

#include <string.h>

#define RT_REVIEW_SNAPSHOT_MAGIC UINT32_C(0x4E535252) /* RRSN: a review's snapshot of its candidates */
#define RT_REVIEW_CHUNK (64u * 1024u)
#define RT_REVIEW_GIT_TIMEOUT_MS 60000u

// The snapshot block's head: the root, the git executable and the repositories.
typedef struct snapshot_head
{
	dd_block
		block; // the header rt_pack writes over the first bytes of the layout: it is reserved here, as every packed head is
	dd_span repos; // a snapshot_repo per repository
	uint32_t repo_count;
} snapshot_head;

// A repository's record: its strings, and its arrays by ref.
typedef struct snapshot_repo
{
	dd_ref root; // the workspace's root, and the git executable: each repository's record holds them, as its strings do
	dd_ref git;
	dd_ref name;
	dd_ref path;
	dd_ref rev;
	dd_span files; // an dd_ref per status path
	dd_span codes; // a uint32_t per status path
	dd_span kept;  // an dd_ref per path
	uint32_t file_count;
	uint32_t kept_count;
	uint32_t moved; // HEAD is past rev
} snapshot_repo;

static void layout_snapshot(dd_packer* p, const void* draft_ptr)
{
	const rt_review_snapshot_draft* d = draft_ptr;
	// The refs are packed first. A record is written only where the packer gives its bytes: dd_packer_at is null while it measures.
	const dd_ref head_ref = dd_pack_space(p, sizeof(snapshot_head), _Alignof(snapshot_head));
	const dd_span repos_ref = dd_pack_array(p, d->repo_count, sizeof(snapshot_repo), _Alignof(snapshot_repo));
	snapshot_head* head = dd_packer_at(p, head_ref);
	snapshot_repo* repos = dd_packer_records(p, repos_ref);
	if (head != NULL)
	{
		head->repo_count = (uint32_t)d->repo_count;
		head->repos = repos_ref;
	}
	for (size_t i = 0; i < d->repo_count; ++i)
	{
		const rt_review_snapshot_repo* s = &d->repos[i];
		const dd_ref root = dd_pack_string(p, d->root);
		const dd_ref git = dd_pack_string(p, d->git);
		const dd_ref name = dd_pack_string(p, s->name);
		const dd_ref path = dd_pack_string(p, s->path);
		const dd_ref rev = dd_pack_string(p, s->rev);
		const dd_span files_ref = dd_pack_array(p, s->file_count, sizeof(dd_ref), _Alignof(dd_ref));
		const dd_span codes_ref = dd_pack_array(p, s->file_count, sizeof(uint32_t), _Alignof(uint32_t));
		const dd_span kept_ref = dd_pack_array(p, s->kept_count, sizeof(dd_ref), _Alignof(dd_ref));
		dd_ref* files = dd_packer_records(p, files_ref);
		uint32_t* codes = dd_packer_records(p, codes_ref);
		dd_ref* kept = dd_packer_records(p, kept_ref);
		for (size_t j = 0; j < s->file_count; ++j)
		{
			const dd_ref ref = dd_pack_string(p, s->files[j]);
			if (files != NULL) files[j] = ref;
			if (codes != NULL) codes[j] = s->codes[j];
		}
		for (size_t j = 0; j < s->kept_count; ++j)
		{
			const dd_ref ref = dd_pack_string(p, s->kept[j]);
			if (kept != NULL) kept[j] = ref;
		}
		if (repos != NULL)
		{
			snapshot_repo* r = &repos[i];
			r->root = root;
			r->git = git;
			r->name = name;
			r->path = path;
			r->rev = rev;
			r->file_count = (uint32_t)s->file_count;
			r->kept_count = (uint32_t)s->kept_count;
			r->moved = s->moved ? 1u : 0u;
			r->files = files_ref;
			r->codes = codes_ref;
			r->kept = kept_ref;
		}
	}
}

dd_status rt_reviewinputs_pack(const rt_review_snapshot_draft* draft, rt_input* out)
{
	const dd_block* block = rt_pack(layout_snapshot, draft, RT_REVIEW_SNAPSHOT_MAGIC, 1u);
	if (block == NULL) return DD_NO_MEMORY;
	rt_input_init(out, block);
	return DD_OK;
}

static dd_string literal(const char* text)
{
	return ld_string_make((const uint8_t*)text, strlen(text));
}

static bool same(const dd_string a, const dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

// The separator a folder's paths use: a backslash where the folder has one, else '/'.
static char separator_of(const dd_string folder)
{
	for (size_t i = 0; i < folder.len; ++i)
		if (folder.p[i] == '\\') return '\\';
	return '/';
}

// The folder, a separator, and rel with each '/' turned into the separator. A folder that ends with one takes none.
static dd_string join(dd_arena* arena, const dd_string folder, const char sep, const dd_string rel)
{
	const bool needs = folder.len != 0 && folder.p[folder.len - 1] != '/' && folder.p[folder.len - 1] != '\\';
	const size_t total = folder.len + (needs ? 1u : 0u) + rel.len;
	uint8_t* out = dd_arena_alloc_uninit(arena, total, 1);
	if (out == NULL) return ld_string_make(NULL, 0);
	if (folder.len != 0) memcpy(out, folder.p, folder.len);
	size_t at = folder.len;
	if (needs) out[at++] = (uint8_t)sep;
	for (size_t i = 0; i < rel.len; ++i) out[at++] = (uint8_t)(rel.p[i] == '/' ? sep : rel.p[i]);
	return ld_string_make(out, total);
}

// C++'s relative_to: the path below root, with '/', or the path itself where it lies outside root.
static dd_string relative_to(dd_arena* arena, const dd_string root, const dd_string path)
{
	dd_string rest = path;
	if (root.len != 0 && path.len > root.len && memcmp(path.p, root.p, root.len) == 0)
	{
		const uint8_t last = root.p[root.len - 1];
		const bool root_has_sep = last == '/' || last == '\\';
		const uint8_t at = path.p[root.len];
		if (root_has_sep || at == '/' || at == '\\')
		{
			const size_t skip = root.len + (root_has_sep ? 0u : 1u);
			rest = ld_string_make(path.p + skip, path.len - skip);
		}
	}
	uint8_t* out = dd_arena_alloc_uninit(arena, rest.len, 1);
	if (out == NULL) return ld_string_make(NULL, 0);
	for (size_t i = 0; i < rest.len; ++i) out[i] = rest.p[i] == '\\' ? (uint8_t)'/' : rest.p[i];
	return ld_string_make(out, rest.len);
}

// A path the collect reads: git's letter (' ' for one a commit or the checkpoint named), and the order it was added, which breaks
// ties the way C++'s map keeps the first one added.
typedef struct review_entry
{
	dd_string rel;
	uint32_t code;
	uint32_t seq;
	bool has_baseline; // git has a text for it at the repository's rev
	dd_string baseline;
} review_entry;

typedef struct review_entries
{
	review_entry* items;
	size_t count;
	size_t cap;
} review_entries;

static dd_status add_entry(dd_arena* arena, review_entries* list, const dd_string rel, const uint32_t code)
{
	if (list->count == list->cap)
	{
		const size_t cap = list->cap == 0 ? 64 : list->cap * 2;
		review_entry* grown = dd_arena_grow(arena, list->items, list->cap * sizeof *grown, cap * sizeof *grown,
		                                    _Alignof(review_entry));
		if (grown == NULL) return DD_NO_MEMORY;
		list->items = grown;
		list->cap = cap;
	}
	review_entry* e = &list->items[list->count];
	e->rel = rel;
	e->code = code;
	e->seq = (uint32_t)list->count;
	e->has_baseline = false;
	e->baseline = (dd_string){0};
	list->count += 1;
	return DD_OK;
}

static int32_t compare_entries(const void* a, const void* b)
{
	const review_entry* x = a;
	const review_entry* y = b;
	const size_t n = x->rel.len < y->rel.len ? x->rel.len : y->rel.len;
	const int32_t c = n == 0 ? 0 : memcmp(x->rel.p, y->rel.p, n);
	if (c != 0) return c;
	if (x->rel.len != y->rel.len) return x->rel.len < y->rel.len ? -1 : 1;
	return x->seq < y->seq ? -1 : (x->seq > y->seq ? 1 : 0);
}

typedef struct review_pending
{
	dd_string* items;
	size_t count;
	size_t cap;
} review_pending;

static dd_status push_pending(dd_arena* arena, review_pending* stack, const dd_string rel)
{
	if (stack->count == stack->cap)
	{
		const size_t cap = stack->cap == 0 ? 16 : stack->cap * 2;
		dd_string* grown = dd_arena_grow(arena, stack->items, stack->cap * sizeof *grown, cap * sizeof *grown,
		                                 _Alignof(dd_string));
		if (grown == NULL) return DD_NO_MEMORY;
		stack->items = grown;
		stack->cap = cap;
	}
	stack->items[stack->count] = rel;
	stack->count += 1;
	return DD_OK;
}

// C++'s expand_untracked: the files of an untracked folder, then the folders below it, depth first, while the budget lasts.
static dd_status expand_untracked(dd_arena* work, dd_arena* listing_arena, const dd_string repo, const dd_string folder,
                                  review_entries* list, size_t* budget)
{
	review_pending pending;
	memset(&pending, 0, sizeof pending);
	const size_t len = folder.len != 0 && folder.p[folder.len - 1] == '/' ? folder.len - 1 : folder.len;
	dd_status status = push_pending(work, &pending, ld_string_make(folder.p, len));
	while (status == DD_OK && pending.count > 0 && *budget > 0)
	{
		pending.count -= 1;
		const dd_string rel = pending.items[pending.count];
		const dd_string dir = join(work, repo, separator_of(repo), rel);
		const dd_arena_mark mark = dd_arena_save(listing_arena);
		const dd_block* listing = NULL;
		dd_error error;
		memset(&error, 0, sizeof error);
		if (dir.len != 0 && rt_listing(dir, listing_arena, &listing, &error) == DD_OK && listing != NULL)
		{
			size_t count = 0;
			const sys_entry* entries = sys_listing_entries(listing, &count);
			for (size_t i = 0; status == DD_OK && i < count && *budget > 0; ++i)
			{
				if ((entries[i].flags & SYS_STATE_DIRECTORY) != 0) continue;
				status = add_entry(work, list, join(work, rel, '/', sys_listing_name(listing, &entries[i])), 'U');
				*budget -= 1;
			}
			for (size_t i = 0; status == DD_OK && i < count; ++i)
			{
				if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0) continue;
				const dd_string name = sys_listing_name(listing, &entries[i]);
				if (!rt_workspace_is_artifact_folder(name))
					status = push_pending(work, &pending, join(work, rel, '/', name));
			}
		}
		if (listing != NULL) rt_block_free(listing);
		dd_arena_restore(listing_arena, mark);
	}
	return status;
}

// The text a process prints, as lines: each line gets its line feed back, as git's text has it.
typedef struct text_sink
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
	bool failed;
} text_sink;

static void sink_bytes(text_sink* s, const uint8_t* bytes, const size_t n)
{
	if (s->failed || n == 0) return;
	if (s->len + n > s->cap)
	{
		size_t cap = s->cap == 0 ? 256 : s->cap;
		while (cap < s->len + n) cap *= 2;
		uint8_t* grown = dd_arena_grow(s->arena, s->p, s->cap, cap, 1);
		if (grown == NULL)
		{
			s->failed = true;
			return;
		}
		s->p = grown;
		s->cap = cap;
	}
	memcpy(s->p + s->len, bytes, n);
	s->len += n;
}

static void sink_line(void* ctx, const dd_string line)
{
	text_sink* s = ctx;
	sink_bytes(s, line.p, line.len);
	const uint8_t lf = '\n';
	sink_bytes(s, &lf, 1);
}

// The text git has at rev for rel, read with git cat-file -p in repo. The process's scratch and the sink stay apart from scratch,
// which keeps the text.
static bool read_baseline(const dd_string git, const dd_string repo, const dd_string rel, const dd_string rev,
                          dd_arena* scratch, dd_arena* sink_arena, dd_arena* proc_arena, dd_string* text)
{
	if (git.len == 0) return false;
	const dd_arena_mark proc_mark = dd_arena_save(proc_arena);
	const dd_arena_mark sink_mark = dd_arena_save(sink_arena);
	dd_slice_string args;
	memset(&args, 0, sizeof args);
	bool ok = false;
	if (rt_git_show_arguments(repo, rel, rev, proc_arena, &args) == DD_OK)
	{
		text_sink sink;
		memset(&sink, 0, sizeof sink);
		sink.arena = sink_arena;
		rt_proc_request request;
		memset(&request, 0, sizeof request);
		request.program = git;
		request.args = ld_view_string_make(args.p, args.len);
		request.folder = repo;
		request.on_line = sink_line;
		request.ctx = &sink;
		request.timeout_ms = RT_REVIEW_GIT_TIMEOUT_MS;
		const rt_seams* seams = rt_seams_get();
		int32_t code = -1;
		dd_error error;
		memset(&error, 0, sizeof error);
		const dd_status status = seams->run_process(seams->ctx, &request, proc_arena, &code, &error);
		if (status == DD_OK && code == 0 && !sink.failed)
		{
			*text = sink.len == 0 ? ld_string_make(NULL, 0)
			                      : dd_arena_string(scratch, ld_string_make(sink.p, sink.len));
			ok = text->p != NULL || sink.len == 0;
		}
	}
	dd_arena_restore(sink_arena, sink_mark);
	dd_arena_restore(proc_arena, proc_mark);
	return ok;
}

// The current text of a file, read into scratch. too_large keeps the text empty, as C++ does.
static void read_current(const dd_string path, dd_arena* scratch, rt_review_candidate* c)
{
	dd_view_u8 bytes;
	memset(&bytes, 0, sizeof bytes);
	bool too_large = false;
	const dd_status status = rt_disk_read_file(path, (uint64_t)RT_REVIEW_TEXT_MAX, scratch, &bytes, &too_large);
	c->has_current = status == DD_OK;
	c->too_large = too_large;
	c->current = c->has_current && !too_large ? ld_string_make(bytes.p, bytes.len) : ld_string_make(NULL, 0);
}

typedef struct collect_ctx
{
	dd_string root;
	const dd_block* checkpoint;
	const dd_block* snapshot;
	dd_string git;
	dd_arena* scratch;
	struct repo_read* reads;
} collect_ctx;

// One repository's part of a collect. The repositories are read at once, so each has its own arenas.
typedef struct repo_read
{
	const snapshot_repo* record;
	dd_string path;
	dd_string name;
	dd_string rev;
	dd_arena work; // keeps the entries and their baselines until the candidates are built
	dd_arena sink;
	dd_arena proc;
	review_entries list;
	dd_status status;
} repo_read;

static dd_status build_candidate(const collect_ctx* ctx, const repo_read* r, const review_entry* e,
                                 rt_review_candidate* c)
{
	const dd_string path = join(ctx->scratch, r->path, separator_of(r->path), e->rel);
	if (path.len == 0) return DD_NO_MEMORY;
	memset(c, 0, sizeof *c);
	c->path = path;
	c->rel_path = relative_to(ctx->scratch, ctx->root, path);
	c->repo_name = r->name;
	c->code = e->code;
	dd_string baseline = ld_string_make(NULL, 0);
	dd_string kept_text = ld_string_make(NULL, 0);
	bool existed = e->has_baseline;
	if (!rt_review_kept_text(ctx->checkpoint, path, &kept_text, &existed)) kept_text = e->baseline;
	if (existed)
	{
		baseline = kept_text.len == 0 ? ld_string_make(NULL, 0) : dd_arena_string(ctx->scratch, kept_text);
		if (kept_text.len != 0 && baseline.p == NULL) return DD_NO_MEMORY;
		c->has_baseline = true;
	}
	c->baseline = baseline;
	read_current(path, ctx->scratch, c);
	c->too_large = c->too_large || (c->has_baseline && baseline.len > (size_t)RT_REVIEW_TEXT_MAX);
	return DD_OK;
}

typedef struct committed_ctx
{
	dd_arena* arena;
	review_entries* list;
	dd_status status;
} committed_ctx;

static void committed_line(void* ctx, const dd_string line)
{
	committed_ctx* c = ctx;
	if (c->status != DD_OK || line.len == 0) return;
	dd_string path = {0};
	c->status = rt_status_unquote(line, c->arena, &path);
	if (c->status == DD_OK) c->status = add_entry(c->arena, c->list, path, ' ');
}

// Adds the files the commits since rev changed. A rev git no longer has names none: the working tree's changes still show.
static dd_status add_committed(const collect_ctx* ctx, repo_read* r)
{
	if (ctx->git.len == 0) return DD_OK;
	const dd_arena_mark mark = dd_arena_save(&r->proc);
	dd_slice_string args = {0};
	committed_ctx lines = {&r->work, &r->list, DD_OK};
	if (rt_git_committed_arguments(r->path, r->rev, &r->proc, &args) == DD_OK)
	{
		const rt_proc_request request = {.program = ctx->git,
		                                 .args = ld_view_string_make(args.p, args.len),
		                                 .folder = r->path,
		                                 .on_line = committed_line,
		                                 .ctx = &lines,
		                                 .timeout_ms = RT_REVIEW_GIT_TIMEOUT_MS};
		const rt_seams* seams = rt_seams_get();
		int32_t code = -1;
		dd_error error = {0};
		(void)seams->run_process(seams->ctx, &request, &r->proc, &code, &error);
	}
	dd_arena_restore(&r->proc, mark);
	return lines.status;
}

// Lists the paths of one repository: its status, the files below its untracked folders, those the commits since the checkpoint
// changed and those the checkpoint kept, each once, in path order.
static dd_status list_paths(const collect_ctx* ctx, repo_read* r)
{
	const dd_block* snapshot = ctx->snapshot;
	size_t file_count = 0;
	const dd_ref* files = dd_block_array(snapshot, r->record->files, sizeof(dd_ref), _Alignof(dd_ref), &file_count);
	size_t code_count = 0;
	const uint32_t* codes = dd_block_array(snapshot, r->record->codes, sizeof(uint32_t), _Alignof(uint32_t),
	                                       &code_count);
	size_t kept_count = 0;
	const dd_ref* kept = dd_block_array(snapshot, r->record->kept, sizeof(dd_ref), _Alignof(dd_ref), &kept_count);

	dd_status status = DD_OK;
	size_t untracked = RT_REVIEW_UNTRACKED_MAX;
	for (size_t i = 0; status == DD_OK && i < file_count && i < code_count; ++i)
	{
		const dd_string path = dd_block_string(snapshot, files[i]);
		if (path.len == 0) continue;
		if (path.p[path.len - 1] == '/')
			status = expand_untracked(&r->work, &r->proc, r->path, path, &r->list, &untracked);
		else status = add_entry(&r->work, &r->list, path, codes[i]);
	}
	if (status == DD_OK && r->record->moved != 0) status = add_committed(ctx, r);
	for (size_t i = 0; status == DD_OK && i < kept_count; ++i)
		status = add_entry(&r->work, &r->list, dd_block_string(snapshot, kept[i]), ' ');
	if (status != DD_OK || r->list.count == 0) return status;

	// The first one added keeps its letter
	review_entry* items = r->list.items;
	rt_sort(items, r->list.count, sizeof *items, compare_entries);
	size_t n = 1;
	for (size_t i = 1; i < r->list.count; ++i)
		if (!same(items[i].rel, items[n - 1].rel)) items[n++] = items[i];
	r->list.count = n;
	return DD_OK;
}

static void list_task(void* ctx, const size_t index, const uint32_t participant)
{
	(void)participant;
	const collect_ctx* c = ctx;
	repo_read* r = &c->reads[index];
	r->status = list_paths(c, r);
}

// Reads the baselines git holds for a repository's entries, all with one process. A path it cannot be asked for that way, or a
// failed run, falls back to a process a file.
static dd_status read_baselines(const collect_ctx* ctx, repo_read* r)
{
	const size_t count = r->list.count;
	rt_git_blob* blobs = dd_arena_array(&r->work, count, sizeof *blobs, _Alignof(rt_git_blob));
	review_entry** wanted = dd_arena_array(&r->work, count, sizeof *wanted, _Alignof(review_entry*));
	if (count != 0 && (blobs == NULL || wanted == NULL)) return DD_NO_MEMORY;
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		review_entry* e = &r->list.items[i];
		if (e->code == 'A' || e->code == 'U') continue;
		const dd_arena_mark mark = dd_arena_save(&r->proc);
		const dd_string path = join(&r->proc, r->path, separator_of(r->path), e->rel);
		dd_string kept = {0};
		bool existed = false;
		const bool in_checkpoint = rt_review_kept_text(ctx->checkpoint, path, &kept, &existed);
		dd_arena_restore(&r->proc, mark);
		if (in_checkpoint) continue;
		wanted[n] = e;
		blobs[n++].path = e->rel;
	}
	if (n == 0 || ctx->git.len == 0) return DD_OK;
	const dd_status status = rt_git_read_blobs(ctx->git, r->path, r->rev, blobs, n, &r->work, &r->proc);
	if (status == DD_NO_MEMORY) return status;
	for (size_t i = 0; i < n; ++i)
	{
		wanted[i]->has_baseline = blobs[i].found;
		wanted[i]->baseline = blobs[i].text;
		if (status != DD_OK)
			wanted[i]->has_baseline = read_baseline(ctx->git, r->path, wanted[i]->rel, r->rev, &r->work, &r->sink,
			                                        &r->proc, &wanted[i]->baseline);
	}
	return DD_OK;
}

static void baselines_task(void* ctx, const size_t index, const uint32_t participant)
{
	(void)participant;
	const collect_ctx* c = ctx;
	repo_read* r = &c->reads[index];
	r->status = read_baselines(c, r);
}

// The status paths of repository repo, with their letters, from its last status run.
static dd_status status_paths(dd_arena* arena, const size_t repo, rt_review_snapshot_repo* r)
{
	const size_t total = rt_workspace_status_count(repo);
	dd_string* paths = dd_arena_array(arena, total, sizeof *paths, _Alignof(dd_string));
	uint32_t* letters = dd_arena_array(arena, total, sizeof *letters, _Alignof(uint32_t));
	if (total != 0 && (paths == NULL || letters == NULL)) return DD_NO_MEMORY;
	for (size_t j = 0; j < total; ++j)
	{
		if (rt_workspace_status_at(repo, j, &paths[j], &letters[j])) continue;
		paths[j] = ld_string_make(NULL, 0);
		letters[j] = 0;
	}
	r->files = paths;
	r->codes = letters;
	r->file_count = total;
	return DD_OK;
}

static bool ascii_ieq_bytes(const dd_string a, const dd_string b)
{
	if (a.len != b.len) return false;
	for (size_t i = 0; i < a.len; ++i)
	{
		const uint8_t ca = a.p[i] >= 'A' && a.p[i] <= 'Z' ? (uint8_t)(a.p[i] + 32) : a.p[i];
		const uint8_t cb = b.p[i] >= 'A' && b.p[i] <= 'Z' ? (uint8_t)(b.p[i] + 32) : b.p[i];
		if (ca != cb) return false;
	}
	return true;
}

// The paths below repo_path the checkpoint kept the text of
static dd_status kept_paths(dd_arena* arena, const dd_block* checkpoint, const dd_string repo_path,
                            rt_review_snapshot_repo* r)
{
	dd_string key_prefix = {0};
	const dd_status kst = rt_review_path_key(arena, repo_path, &key_prefix);
	if (kst != DD_OK) return kst;
	const size_t kept_total = rt_review_kept_count(checkpoint);
	if (kept_total == 0) return DD_OK;
	dd_string* kept = dd_arena_array(arena, kept_total, sizeof *kept, _Alignof(dd_string));
	if (kept == NULL) return DD_NO_MEMORY;
	size_t n = 0;
	for (size_t i = 0; i < kept_total; ++i)
	{
		dd_string key = {0};
		if (!rt_review_kept_at(checkpoint, i, &key)) continue;
		if (key.len <= key_prefix.len + 1 || key.p[key_prefix.len] != '/') continue;
		if (!ascii_ieq_bytes(ld_string_make(key.p, key_prefix.len), key_prefix)) continue;
		kept[n++] = ld_string_make(key.p + key_prefix.len + 1, key.len - key_prefix.len - 1);
	}
	r->kept = kept;
	r->kept_count = n;
	return DD_OK;
}

dd_status rt_reviewinputs_snapshot(rt_input* out)
{
	rt_app* app = rt_state();
	const bool has_cp = rt_review_has_checkpoint();
	const dd_block* checkpoint = has_cp && app->checkpoint.input != NULL ? app->checkpoint.input->block : NULL;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_REVIEW_CHUNK);
	const size_t n = app->workspace.repo_count;
	rt_review_snapshot_repo* repos = dd_arena_array(&arena, n, sizeof *repos, _Alignof(rt_review_snapshot_repo));
	dd_status status = repos == NULL && n != 0 ? DD_NO_MEMORY : DD_OK;
	size_t m = 0;
	for (size_t i = 0; status == DD_OK && i < n; ++i)
	{
		rt_repo repo;
		rt_repo_status st;
		if (!rt_workspace_repo_at(i, &repo) || !repo.git) continue;
		if (!rt_workspace_repo_status(i, &st) || !st.known) continue;
		rt_review_snapshot_repo* r = &repos[m];
		memset(r, 0, sizeof *r);
		r->name = repo.name;
		r->path = repo.path;
		r->rev = literal("HEAD");
		if (has_cp)
		{
			dd_string cp_head = {0};
			if (rt_review_checkpoint_head_of(repo.path, &cp_head) && cp_head.len != 0) r->rev = cp_head;
			r->moved = cp_head.len != 0 && !same(cp_head, st.head_oid);
			status = kept_paths(&arena, checkpoint, repo.path, r);
		}
		if (status == DD_OK) status = status_paths(&arena, i, r);
		if (status == DD_OK) m += 1;
	}
	rt_review_snapshot_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.root = app->workspace.root;
	draft.git = rt_git_executable();
	draft.repos = repos;
	draft.repo_count = m;
	if (status == DD_OK) status = rt_reviewinputs_pack(&draft, out);
	dd_arena_free(&arena);
	return status;
}

dd_status rt_reviewinputs_collect(const dd_block* snapshot, const dd_block* checkpoint, dd_arena* scratch,
                                  rt_review_inputs* out)
{
	memset(out, 0, sizeof *out);
	const snapshot_head* head = (const snapshot_head*)snapshot;
	size_t repo_count = 0;
	const snapshot_repo* repos = dd_block_array(snapshot, head->repos, sizeof *repos, _Alignof(snapshot_repo),
	                                            &repo_count);
	collect_ctx ctx = {.checkpoint = checkpoint, .snapshot = snapshot, .scratch = scratch};
	if (repo_count != 0)
	{
		ctx.root = dd_block_string(snapshot, repos[0].root);
		ctx.git = dd_block_string(snapshot, repos[0].git);
	}
	rt_review_candidate* cands = dd_arena_array(scratch, RT_REVIEW_CANDIDATES_MAX, sizeof *cands,
	                                            _Alignof(rt_review_candidate));
	ctx.reads = dd_arena_array(scratch, repo_count, sizeof *ctx.reads, _Alignof(repo_read));
	if (cands == NULL || (repo_count != 0 && ctx.reads == NULL)) return DD_NO_MEMORY;
	for (size_t i = 0; i < repo_count; ++i)
	{
		repo_read* r = &ctx.reads[i];
		memset(r, 0, sizeof *r);
		r->record = &repos[i];
		r->path = dd_block_string(snapshot, repos[i].path);
		r->name = dd_block_string(snapshot, repos[i].name);
		r->rev = dd_block_string(snapshot, repos[i].rev);
		dd_arena_init_growable(&r->work, rt_alloc(), RT_REVIEW_CHUNK);
		dd_arena_init_growable(&r->sink, rt_alloc(), RT_REVIEW_CHUNK);
		dd_arena_init_growable(&r->proc, rt_alloc(), RT_REVIEW_CHUNK);
	}

	// The budget is given out in repository order, between the two parts that run at once
	sys_pool* pool = &rt_state()->jobs.pool;
	dd_status status = DD_OK;
	size_t budget = RT_REVIEW_CANDIDATES_MAX;
	sys_pool_run(pool, list_task, &ctx, repo_count);
	for (size_t i = 0; status == DD_OK && i < repo_count; ++i)
	{
		repo_read* r = &ctx.reads[i];
		status = r->status;
		if (r->list.count > budget) r->list.count = budget;
		budget -= r->list.count;
	}
	if (status == DD_OK) sys_pool_run(pool, baselines_task, &ctx, repo_count);
	size_t count = 0;
	for (size_t i = 0; status == DD_OK && i < repo_count; ++i)
	{
		const repo_read* r = &ctx.reads[i];
		status = r->status;
		for (size_t j = 0; status == DD_OK && j < r->list.count; ++j)
			status = build_candidate(&ctx, r, &r->list.items[j], &cands[count++]);
	}

	if (status == DD_OK)
	{
		out->root = ctx.root;
		out->candidates = cands;
		out->count = count;
	}
	for (size_t i = 0; i < repo_count; ++i)
	{
		dd_arena_free(&ctx.reads[i].work);
		dd_arena_free(&ctx.reads[i].sink);
		dd_arena_free(&ctx.reads[i].proc);
	}
	return status;
}
