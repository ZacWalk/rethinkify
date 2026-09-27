// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_git.h"

#include "rt_app.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_seams.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/sys/pool.h"
#include "libdesktop/sys/program.h"
#include "libdesktop/sys/system.h"

#include <stdio.h>
#include <string.h>

#define RT_GIT_CHUNK (64 * 1024)
#define RT_GIT_LAYOUT 1u

// ---- Argument lists ---------------------------------------------------------------------------------------------------------

#define RT_GIT_ARGS_MAX 24

typedef struct arglist
{
	dd_arena* arena;
	dd_string* items;
	size_t count;
	size_t cap;
	dd_status status;
} arglist;

static void arg_add(arglist* a, dd_string s)
{
	if (a->status != DD_OK) return;
	if (a->count == a->cap)
	{
		const size_t cap = a->cap == 0 ? RT_GIT_ARGS_MAX : a->cap * 2;
		dd_string* grown = dd_arena_array(a->arena, cap, sizeof *grown, _Alignof(dd_string));
		if (grown == NULL)
		{
			a->status = DD_NO_MEMORY;
			return;
		}
		if (a->count != 0) memcpy(grown, a->items, a->count * sizeof *grown);
		a->items = grown;
		a->cap = cap;
	}
	a->items[a->count++] = s;
}

// An argument built from text the caller may free: it is copied into the arena.
static void arg_copy(arglist* a, dd_string s)
{
	if (a->status != DD_OK) return;
	const dd_string copy = dd_arena_string(a->arena, s);
	if (copy.p == NULL)
	{
		a->status = DD_NO_MEMORY;
		return;
	}
	arg_add(a, copy);
}

static void arg_lit(arglist* a, const char* text)
{
	arg_add(a, dd_string_cstr(text));
}

static dd_status finish_args(arglist* a, dd_slice_string* args)
{
	if (a->status != DD_OK) return a->status;
	*args = ld_slice_string_make(a->items, a->count);
	return DD_OK;
}

bool rt_git_on_windows_drive(const dd_string folder)
{
	static const char mnt[] = "/mnt/";
	if (folder.len < 6 || memcmp(folder.p, mnt, sizeof mnt - 1) != 0) return false;
	const uint8_t drive = folder.p[5];
	const bool letter = (drive >= 'a' && drive <= 'z') || (drive >= 'A' && drive <= 'Z');
	return letter && (folder.len == 6 || folder.p[6] == '/');
}

// What every read starts with: no lock taken, no monitor started, paths in UTF-8 rather than escaped, and under WSL on a
// Windows drive the line endings Git for Windows gave the files.
static void read_only_prefix(arglist* a, dd_string repo)
{
	arg_lit(a, "--no-optional-locks");
	arg_lit(a, "-c");
	arg_lit(a, "core.fsmonitor=false");
	arg_lit(a, "-c");
	arg_lit(a, "core.quotePath=false");
	if (rt_git_on_windows_drive(repo))
	{
		arg_lit(a, "-c");
		arg_lit(a, "core.autocrlf=true");
	}
}

dd_status rt_git_status_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	// A rename is a deletion and an addition, as numstat counts it (rt_git_numstat_arguments' --no-renames), so both runs agree
	arg_lit(&a, "-c");
	arg_lit(&a, "status.renames=false");
	arg_lit(&a, "status");
	arg_lit(&a, "--porcelain=v2");
	arg_lit(&a, "--branch");
	arg_lit(&a, "--untracked-files=all");
	return finish_args(&a, args);
}

dd_status rt_git_numstat_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "diff");
	arg_lit(&a, "HEAD");
	arg_lit(&a, "--numstat");
	arg_lit(&a, "--no-renames");
	arg_lit(&a, "--no-ext-diff");
	arg_lit(&a, "--no-textconv");
	arg_lit(&a, "--no-color");
	return finish_args(&a, args);
}

dd_status rt_git_show_arguments(const dd_string repo, const dd_string path, const dd_string rev, dd_arena* arena,
                                dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "cat-file");
	arg_lit(&a, "-p");
	// rev:path, as the blob of a commit is named
	const dd_slice_u8 spec = dd_arena_bytes(arena, rev.len + 1 + path.len);
	if (spec.p == NULL) return DD_NO_MEMORY;
	memcpy(spec.p, rev.p, rev.len);
	spec.p[rev.len] = ':';
	memcpy(spec.p + rev.len + 1, path.p, path.len);
	arg_add(&a, ld_string_make(spec.p, spec.len));
	return finish_args(&a, args);
}

dd_status rt_git_batch_arguments(const dd_string repo, dd_arena* arena, dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "cat-file");
	arg_lit(&a, "--batch");
	return finish_args(&a, args);
}

static bool object_id(const dd_string hash)
{
	if (hash.len != 40 && hash.len != 64) return false;
	for (size_t i = 0; i < hash.len; ++i)
	{
		const uint8_t c = hash.p[i];
		if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return false;
	}
	return true;
}

dd_status rt_git_committed_arguments(const dd_string repo, const dd_string rev, dd_arena* arena, dd_slice_string* args)
{
	if (!object_id(rev)) return DD_INVALID_ARGUMENT;
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "diff");
	arg_lit(&a, "--name-only");
	arg_lit(&a, "--no-renames");
	arg_lit(&a, "--no-ext-diff");
	arg_lit(&a, "--no-textconv");
	arg_lit(&a, "--no-color");
	arg_copy(&a, rev);
	arg_lit(&a, "HEAD");
	arg_lit(&a, "--");
	return finish_args(&a, args);
}

static dd_status rt_git_timeline_arguments(const dd_string repo, const uint32_t limit, dd_arena* arena,
                                           dd_slice_string* args)
{
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "log");
	arg_lit(&a, "--no-show-signature");
	arg_lit(&a, "--no-notes");
	arg_lit(&a, "--no-color");
	arg_lit(&a, "--no-patch");
	arg_lit(&a, "--format=%H%x00%ct%x00%an%x00%s");
	char max[32];
	snprintf(max, sizeof max, "--max-count=%" PRIu32, limit + 1);
	arg_copy(&a, dd_string_cstr(max));
	arg_lit(&a, "--");
	return finish_args(&a, args);
}

static bool git_relative_path(const dd_string path)
{
	if (!rt_path_is_usable(path) || memchr(path.p, '\\', path.len) != NULL) return false;
	if (path.len >= 2 && path.p[1] == ':') return false;
	size_t start = 0;
	for (size_t i = 0; i <= path.len; ++i)
	{
		if (i != path.len && path.p[i] != '/') continue;
		const size_t len = i - start;
		if (len == 0 || (path.p[start] == '.' && (len == 1 || (len == 2 && path.p[start + 1] == '.')))) return false;
		start = i + 1;
	}
	return true;
}

static dd_status rt_git_changes_arguments(const dd_string repo, const dd_string hash, const dd_string path,
                                          const dd_string old_path, dd_arena* arena, dd_slice_string* args)
{
	if (!object_id(hash)) return DD_INVALID_ARGUMENT;
	arglist a = {arena, NULL, 0, 0, DD_OK};
	read_only_prefix(&a, repo);
	arg_lit(&a, "--literal-pathspecs");
	arg_lit(&a, "show");
	arg_lit(&a, "--format=");
	arg_lit(&a, "--no-show-signature");
	arg_lit(&a, "--no-notes");
	arg_lit(&a, "--root");
	arg_lit(&a, "--diff-merges=first-parent");
	arg_lit(&a, "--no-ext-diff");
	arg_lit(&a, "--no-textconv");
	arg_lit(&a, "--no-color");
	arg_lit(&a, "--find-renames");
	arg_lit(&a, path.len == 0 ? "--name-status" : "--patch");
	arg_copy(&a, hash);
	arg_lit(&a, "--");
	if (old_path.len != 0) arg_copy(&a, old_path);
	if (path.len != 0) arg_copy(&a, path);
	return finish_args(&a, args);
}

// ---- The executable ---------------------------------------------------------------------------------------------------------

static void ensure_text(rt_git_state* g)
{
	if (g->text.chunk_size == 0) dd_arena_init_growable(&g->text, rt_alloc(), RT_GIT_CHUNK);
}

static dd_status store_executable(rt_git_state* g, dd_string path)
{
	ensure_text(g);
	const dd_string copy = dd_arena_string(&g->text, path);
	if (copy.p == NULL && path.len != 0) return DD_NO_MEMORY;
	g->path = copy;
	return DD_OK;
}

dd_status rt_git_set_executable(const dd_string path)
{
	rt_git_state* g = &rt_state()->git;
	g->located = true;
	return store_executable(g, path);
}

dd_status rt_git_locate(void)
{
	rt_git_state* g = &rt_state()->git;
	if (g->located) return DD_OK;
	uint8_t storage[4096];
	dd_string found = ld_string_make(NULL, 0);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 0);
	dd_status status = sys_find_executable(dd_string_cstr("git"), &scratch, ld_slice_u8_make(storage, sizeof storage),
	                                       &found);
	if (status == DD_OK) status = store_executable(g, found);
	if (status == DD_OK) g->located = true;
	dd_arena_free(&scratch);
	return status;
}

dd_string rt_git_executable(void)
{
	return rt_state()->git.path;
}

// ---- Reading git's output -------------------------------------------------------------------------------------------------

static bool parse_size(const dd_string text, uint64_t* out)
{
	if (text.len == 0 || text.len > 20) return false;
	uint64_t value = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9') return false;
		const uint64_t digit = c - '0';
		if (value > (UINT64_MAX - digit) / 10) return false;
		value = value * 10 + digit;
	}
	*out = value;
	return true;
}

// ---- Sorting by a comparator with a context (bottom-up, stable) -----------------------------------------------------------

typedef int32_t (*record_cmp)(const void* a, const void* b, void* ctx);

// Sorts n records of size bytes in place. tmp holds n records. Merges runs of growing width until one run covers all.
static void sort_records(uint8_t* base, const size_t n, const size_t size, record_cmp cmp, void* ctx, uint8_t* tmp)
{
	for (size_t width = 1; width < n; width *= 2)
	{
		for (size_t lo = 0; lo < n; lo += 2 * width)
		{
			const size_t mid = lo + width < n ? lo + width : n;
			const size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi)
			{
				if (cmp(base + j * size, base + i * size, ctx) < 0)
				{
					memcpy(tmp + k * size, base + j * size, size);
					++j;
				}
				else
				{
					memcpy(tmp + k * size, base + i * size, size);
					++i;
				}
				++k;
			}
			if (i < mid) memcpy(tmp + k * size, base + i * size, (mid - i) * size);
			k += mid - i;
			if (j < hi) memcpy(tmp + k * size, base + j * size, (hi - j) * size);
		}
		memcpy(base, tmp, n * size);
	}
}

// Grows an array of records in the arena: the records copy across, and the arena keeps the old one until it is restored.
static dd_status grow(dd_arena* arena, void** array, const size_t count, size_t* cap, const size_t size,
                      const size_t align)
{
	if (count < *cap) return DD_OK;
	const size_t next = *cap == 0 ? 64 : *cap * 2;
	void* grown = dd_arena_alloc(arena, next * size, align);
	if (grown == NULL) return DD_NO_MEMORY;
	if (count != 0) memcpy(grown, *array, count * size);
	*array = grown;
	*cap = next;
	return DD_OK;
}

static bool is_tab(const uint8_t c)
{
	return c == '\t';
}

static size_t find_byte(const dd_string s, size_t from, bool (*match)(uint8_t))
{
	for (size_t i = from; i < s.len; ++i)
		if (match(s.p[i])) return i;
	return s.len;
}

// ---- Files at a revision ----------------------------------------------------------------------------------------------

enum
{
	RT_GIT_BLOBS_TIMEOUT = 60000
};

typedef struct blobs_read
{
	rt_git_blob* blobs;
	size_t count;
	dd_arena* arena;
	dd_status status; // DD_IO until git has answered
} blobs_read;

// The bytes as text whose lines end in a line feed alone, the last one too, as git's output read a line at a time gives.
static dd_status blob_text(dd_arena* arena, const dd_string bytes, dd_string* text)
{
	*text = (dd_string){0};
	if (bytes.len == 0) return DD_OK;
	uint8_t* out = dd_arena_alloc_uninit(arena, bytes.len + 1, 1);
	if (out == NULL) return DD_NO_MEMORY;
	size_t n = 0;
	size_t at = 0;
	while (at < bytes.len)
	{
		const uint8_t* lf = memchr(bytes.p + at, '\n', bytes.len - at);
		const size_t end = lf != NULL ? (size_t)(lf - bytes.p) : bytes.len;
		const size_t len = end > at && bytes.p[end - 1] == '\r' ? end - at - 1 : end - at;
		if (len != 0) memcpy(out + n, bytes.p + at, len);
		n += len;
		out[n++] = '\n';
		at = end + 1;
	}
	*text = ld_string_make(out, n);
	return DD_OK;
}

// Reads "<object> <type> <size>", the header of an object git has. Anything else, "<name> missing" or "<object> submodule",
// has no bytes after it.
static bool blob_header(const dd_string line, bool* blob, size_t* size)
{
	const uint8_t* space = memchr(line.p, ' ', line.len);
	if (space == NULL || !object_id(ld_string_make(line.p, (size_t)(space - line.p)))) return false;
	const dd_string rest = ld_string_sub(line, (size_t)(space - line.p) + 1, line.len - (size_t)(space - line.p) - 1);
	const uint8_t* next = rest.len != 0 ? memchr(rest.p, ' ', rest.len) : NULL;
	if (next == NULL) return false;
	const size_t type = (size_t)(next - rest.p);
	uint64_t value = 0;
	if (!parse_size(ld_string_sub(rest, type + 1, rest.len - type - 1), &value) || value > SIZE_MAX) return false;
	*blob = dd_string_eq(ld_string_make(rest.p, type), dd_string_cstr("blob"));
	*size = (size_t)value;
	return true;
}

// Takes git's answers, which come in the order the names were asked in.
static void blobs_output(void* ctx, const dd_view_u8 output)
{
	blobs_read* r = ctx;
	r->status = DD_OK;
	size_t at = 0;
	for (size_t i = 0; r->status == DD_OK && i < r->count; ++i)
	{
		const uint8_t* lf = at < output.len ? memchr(output.p + at, '\n', output.len - at) : NULL;
		if (lf == NULL)
		{
			r->status = DD_IO;
			return;
		}
		const dd_string line = ld_string_make(output.p + at, (size_t)(lf - (output.p + at)));
		at += line.len + 1;
		bool blob = false;
		size_t size = 0;
		if (!blob_header(line, &blob, &size)) continue;
		if (size >= output.len - at)
		{
			r->status = DD_IO;
			return;
		}
		if (blob)
		{
			r->status = blob_text(r->arena, ld_string_make(output.p + at, size), &r->blobs[i].text);
			r->blobs[i].found = r->status == DD_OK;
		}
		at += size + 1;
	}
}

static dd_status read_blobs(const dd_string git, const dd_string repo, const dd_string rev, blobs_read* r,
                            dd_arena* scratch)
{
	size_t total = 0;
	for (size_t i = 0; i < r->count; ++i)
	{
		const dd_string path = r->blobs[i].path;
		if (path.len == 0 || memchr(path.p, '\n', path.len) != NULL) return DD_INVALID_ARGUMENT;
		total += rev.len + 1 + path.len + 1;
	}
	const dd_slice_u8 names = dd_arena_bytes(scratch, total);
	if (names.p == NULL) return DD_NO_MEMORY;
	uint8_t* p = names.p;
	for (size_t i = 0; i < r->count; ++i)
	{
		const dd_string path = r->blobs[i].path;
		memcpy(p, rev.p, rev.len);
		p += rev.len;
		*p++ = ':';
		memcpy(p, path.p, path.len);
		p += path.len;
		*p++ = '\n';
	}
	dd_slice_string args = {0};
	const dd_status built = rt_git_batch_arguments(repo, scratch, &args);
	if (built != DD_OK) return built;
	const rt_proc_request request = {.program = git,
	                                 .args = ld_view_string_make(args.p, args.len),
	                                 .folder = repo,
	                                 .ctx = r,
	                                 .timeout_ms = RT_GIT_BLOBS_TIMEOUT,
	                                 .input = ld_string_make(names.p, names.len),
	                                 .on_output = blobs_output};
	const rt_seams* seams = rt_seams_get();
	int32_t code = -1;
	dd_error error = {0};
	const dd_status status = seams->run_process(seams->ctx, &request, scratch, &code, &error);
	if (status != DD_OK) return status;
	return code != 0 ? DD_IO : r->status;
}

dd_status rt_git_read_blobs(const dd_string git, const dd_string repo, const dd_string rev, rt_git_blob* blobs,
                            const size_t count, dd_arena* arena, dd_arena* scratch)
{
	for (size_t i = 0; i < count; ++i)
	{
		blobs[i].text = (dd_string){0};
		blobs[i].found = false;
	}
	if (count == 0) return DD_OK;
	if (git.len == 0) return DD_NOT_FOUND;
	blobs_read r = {blobs, count, arena, DD_IO};
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = read_blobs(git, repo, rev, &r, scratch);
	dd_arena_restore(scratch, mark);
	for (size_t i = 0; status != DD_OK && i < count; ++i) blobs[i].found = false;
	return status;
}

// ---- History browser ------------------------------------------------------------------------------------------------

enum
{
	RT_GIT_BROWSER_MAGIC = 0x42544752, // RGTB
	RT_GIT_READ_TIMEOUT = 30000,
	RT_GIT_PATCH_MAX = 8 * 1024 * 1024
};

typedef struct browser_block
{
	dd_block block;
	dd_span entries;
	dd_span files;
	dd_ref patch;
	uint32_t more;
} browser_block;

typedef struct browser_entry
{
	const rt_git_source* source;
	dd_string hash;
	dd_string author;
	dd_string subject;
	int64_t timestamp;
} browser_entry;

typedef struct browser_file
{
	dd_string path;
	dd_string old_path;
	char status;
} browser_file;

typedef struct browser_read
{
	const rt_git_reader* reader;
	dd_arena arena; // separate from the process scratch, which the runner restores
	dd_status status;
	const rt_git_source* source;
	browser_entry* entries;
	size_t entry_count;
	size_t entry_cap;
	bool more;
	browser_file* files;
	size_t file_count;
	size_t file_cap;
	dd_memory_file patch;
} browser_read;

static void layout_browser(dd_packer* p, const void* draft)
{
	const browser_read* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(browser_block), _Alignof(browser_block));
	const dd_span entries = dd_pack_array(p, d->entry_count, sizeof(rt_git_entry), _Alignof(rt_git_entry));
	const dd_span files = dd_pack_array(p, d->file_count, sizeof(rt_git_file), _Alignof(rt_git_file));
	const dd_ref patch = dd_pack_string(p, ld_string_make(d->patch.p, d->patch.len));
	browser_block* hdr = dd_packer_at(p, head);
	if (hdr != NULL)
	{
		hdr->entries = entries;
		hdr->files = files;
		hdr->patch = patch;
		hdr->more = d->more ? 1u : 0u;
	}
	rt_git_entry* rows = dd_packer_records(p, entries);
	for (size_t i = 0; i < d->entry_count; ++i)
	{
		const browser_entry* e = &d->entries[i];
		rt_git_entry row;
		row.name = dd_pack_string(p, e->source->name);
		row.repo = dd_pack_string(p, e->source->path);
		row.hash = dd_pack_string(p, e->hash);
		row.author = dd_pack_string(p, e->author);
		row.subject = dd_pack_string(p, e->subject);
		row.timestamp = e->timestamp;
		if (rows != NULL) rows[i] = row;
	}
	rt_git_file* items = dd_packer_records(p, files);
	for (size_t i = 0; i < d->file_count; ++i)
	{
		rt_git_file item = {0};
		item.path = dd_pack_string(p, d->files[i].path);
		item.old_path = dd_pack_string(p, d->files[i].old_path);
		item.status = d->files[i].status;
		if (items != NULL) items[i] = item;
	}
}

const rt_git_entry* rt_git_entries(const dd_block* result, size_t* count)
{
	const browser_block* b = (const browser_block*)result;
	*count = 0;
	if (b == NULL || result->magic != RT_GIT_BROWSER_MAGIC) return NULL;
	return dd_block_array(result, b->entries, sizeof(rt_git_entry), _Alignof(rt_git_entry), count);
}

bool rt_git_more(const dd_block* result)
{
	return result != NULL && result->magic == RT_GIT_BROWSER_MAGIC && ((const browser_block*)result)->more != 0;
}

const rt_git_file* rt_git_files(const dd_block* result, size_t* count)
{
	const browser_block* b = (const browser_block*)result;
	*count = 0;
	if (b == NULL || result->magic != RT_GIT_BROWSER_MAGIC) return NULL;
	return dd_block_array(result, b->files, sizeof(rt_git_file), _Alignof(rt_git_file), count);
}

dd_string rt_git_patch_text(const dd_block* result)
{
	if (result == NULL || result->magic != RT_GIT_BROWSER_MAGIC) return ld_string_make(NULL, 0);
	return dd_block_string(result, ((const browser_block*)result)->patch);
}

static bool browser_stopped(browser_read* d)
{
	if (d->status == DD_OK && d->reader->cancelled != NULL && d->reader->cancelled(d->reader->ctx))
		d->status = DD_CANCELLED;
	return d->status != DD_OK;
}

static dd_status browser_finish(browser_read* d, const dd_block** out)
{
	if (!browser_stopped(d))
	{
		*out = rt_pack(layout_browser, d, RT_GIT_BROWSER_MAGIC, RT_GIT_LAYOUT);
		if (*out == NULL) d->status = DD_NO_MEMORY;
	}
	dd_arena_free(&d->arena);
	return d->status;
}

static dd_status browser_run(browser_read* d, const dd_string repo, const dd_slice_string args,
                             void (*on_line)(void*, dd_string), dd_arena* scratch)
{
	if (browser_stopped(d)) return d->status;
	if (d->reader->git.len == 0) return DD_NOT_FOUND;
	if (!rt_path_is_usable(repo)) return DD_INVALID_ARGUMENT;
	const rt_proc_request request = {.program = d->reader->git,
	                                 .args = ld_view_string_make(args.p, args.len),
	                                 .folder = repo,
	                                 .on_line = on_line,
	                                 .ctx = d,
	                                 .timeout_ms = RT_GIT_READ_TIMEOUT};
	const rt_seams* seams = rt_seams_get();
	int32_t code = -1;
	dd_error error = {0};
	const dd_status status = seams->run_process(seams->ctx, &request, scratch, &code, &error);
	if (browser_stopped(d)) return d->status;
	if (status != DD_OK) return status;
	return code == 0 ? DD_OK : DD_IO;
}

static bool is_nul(const uint8_t c)
{
	return c == 0;
}

static void timeline_line(void* ctx, const dd_string line)
{
	browser_read* d = ctx;
	if (browser_stopped(d)) return;
	// NUL, not tab: both the author and subject can contain tabs.
	const size_t h = find_byte(line, 0, is_nul);
	const size_t t = find_byte(line, h + 1, is_nul);
	const size_t a = find_byte(line, t + 1, is_nul);
	if (a == line.len || !object_id(ld_string_make(line.p, h))) return;
	uint64_t stamp = 0;
	if (!parse_size(ld_string_make(line.p + h + 1, t - h - 1), &stamp) || stamp > INT64_MAX) return;
	void* array = d->entries;
	d->status = grow(&d->arena, &array, d->entry_count, &d->entry_cap, sizeof(browser_entry), _Alignof(browser_entry));
	if (d->status != DD_OK) return;
	d->entries = array;
	const dd_string copy = dd_arena_string(&d->arena, line);
	if (copy.p == NULL)
	{
		d->status = DD_NO_MEMORY;
		return;
	}
	browser_entry* e = &d->entries[d->entry_count++];
	e->source = d->source;
	e->hash = ld_string_make(copy.p, h);
	e->timestamp = (int64_t)stamp;
	e->author = ld_string_make(copy.p + t + 1, a - t - 1);
	e->subject = ld_string_make(copy.p + a + 1, copy.len - a - 1);
}

static int32_t cmp_browser_entry(const void* a, const void* b, void* ctx)
{
	(void)ctx;
	const browser_entry* x = a;
	const browser_entry* y = b;
	return x->timestamp > y->timestamp ? -1 : x->timestamp < y->timestamp ? 1 : 0;
}

typedef struct timeline_reads
{
	browser_read* reads;
	uint32_t limit;
} timeline_reads;

// Reads one repository's commits. The repositories are read at once: each read is its own process, arena and result.
static void timeline_read(void* ctx, const size_t index, const uint32_t participant)
{
	(void)participant;
	const timeline_reads* all = ctx;
	browser_read* d = &all->reads[index];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_GIT_CHUNK);
	dd_slice_string args;
	dd_status status = rt_git_timeline_arguments(d->source->path, all->limit, &scratch, &args);
	if (status == DD_OK) status = browser_run(d, d->source->path, args, timeline_line, &scratch);
	d->status = status;
	dd_arena_free(&scratch);
}

dd_status rt_git_timeline(const rt_git_reader* reader, const rt_git_source* repos, const size_t count,
                          const uint32_t limit, const dd_block** out)
{
	*out = NULL;
	if (limit == 0 || limit >= INT32_MAX || (count != 0 && repos == NULL)) return DD_INVALID_ARGUMENT;
	browser_read d = {.reader = reader};
	dd_arena_init_growable(&d.arena, rt_alloc(), RT_GIT_CHUNK);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_GIT_CHUNK);
	size_t succeeded = 0;
	dd_status last_error = DD_OK;
	browser_read* reads = dd_arena_array(&scratch, count, sizeof *reads, _Alignof(browser_read));
	if (count != 0 && reads == NULL) d.status = DD_NO_MEMORY;
	const size_t running = browser_stopped(&d) ? 0 : count;
	for (size_t i = 0; i < running; ++i)
	{
		reads[i] = (browser_read){.reader = reader, .source = &repos[i]};
		dd_arena_init_growable(&reads[i].arena, rt_alloc(), RT_GIT_CHUNK);
	}
	timeline_reads all = {reads, limit};
	sys_pool_run(&rt_state()->jobs.pool, timeline_read, &all, running);
	size_t total = 0;
	for (size_t i = 0; i < running; ++i)
	{
		if (reads[i].status == DD_OK)
		{
			++succeeded;
			total += reads[i].entry_count;
			continue;
		}
		// An unborn HEAD or unavailable checkout must not hide the other repositories.
		reads[i].entry_count = 0;
		last_error = reads[i].status;
		if (last_error == DD_NO_MEMORY || last_error == DD_CANCELLED) d.status = last_error;
	}
	if (d.status == DD_OK && total != 0)
	{
		d.entries = dd_arena_array(&d.arena, total, sizeof *d.entries, _Alignof(browser_entry));
		if (d.entries == NULL) d.status = DD_NO_MEMORY;
	}
	for (size_t i = 0; d.status == DD_OK && i < running; ++i)
	{
		if (reads[i].entry_count == 0) continue;
		memcpy(d.entries + d.entry_count, reads[i].entries, reads[i].entry_count * sizeof *d.entries);
		d.entry_count += reads[i].entry_count;
	}
	if (succeeded == 0 && d.status == DD_OK) d.status = last_error;
	if (!browser_stopped(&d) && d.entry_count > 1)
	{
		// Stable for equal timestamps: workspace order, then Git's order within each repository.
		uint8_t* tmp = dd_arena_array(&scratch, d.entry_count, sizeof(browser_entry), _Alignof(browser_entry));
		if (tmp == NULL) d.status = DD_NO_MEMORY;
		else sort_records((uint8_t*)d.entries, d.entry_count, sizeof(browser_entry), cmp_browser_entry, NULL, tmp);
		d.more = d.entry_count > limit;
		if (d.more) d.entry_count = limit;
	}
	// The entries' text lies in the repositories' arenas until it is packed
	const dd_status status = browser_finish(&d, out);
	for (size_t i = 0; i < running; ++i) dd_arena_free(&reads[i].arena);
	dd_arena_free(&scratch);
	return status;
}

static void changed_file_line(void* ctx, const dd_string line)
{
	browser_read* d = ctx;
	if (browser_stopped(d) || line.len < 3) return;
	const size_t first = find_byte(line, 0, is_tab);
	if (first == line.len || first == 0) return;
	browser_file file = {.status = (char)line.p[0]};
	size_t start = first + 1;
	if (file.status == 'R' || file.status == 'C')
	{
		const size_t second = find_byte(line, start, is_tab);
		if (second == line.len) return;
		d->status = rt_status_unquote(ld_string_make(line.p + start, second - start), &d->arena, &file.old_path);
		if (d->status != DD_OK || !git_relative_path(file.old_path)) return;
		start = second + 1;
	}
	else if (first != 1 || strchr("ADMT", file.status) == NULL) return;
	d->status = rt_status_unquote(ld_string_make(line.p + start, line.len - start), &d->arena, &file.path);
	if (d->status != DD_OK || !git_relative_path(file.path)) return;
	void* array = d->files;
	d->status = grow(&d->arena, &array, d->file_count, &d->file_cap, sizeof(browser_file), _Alignof(browser_file));
	if (d->status != DD_OK) return;
	d->files = array;
	d->files[d->file_count++] = file;
}

static void patch_line(void* ctx, const dd_string line)
{
	browser_read* d = ctx;
	if (browser_stopped(d)) return;
	if (line.len >= RT_GIT_PATCH_MAX - d->patch.len)
	{
		d->status = DD_LIMIT;
		return;
	}
	d->status = dd_memory_file_reserve(&d->patch, d->patch.len + line.len + 1);
	if (d->status != DD_OK) return;
	if (line.len != 0) memcpy(d->patch.p + d->patch.len, line.p, line.len);
	d->patch.len += line.len;
	d->patch.p[d->patch.len++] = '\n';
}

static dd_status read_changes(const rt_git_reader* reader, const dd_string repo, const dd_string hash,
                              const dd_string path, const dd_string old_path, const dd_block** out)
{
	*out = NULL;
	browser_read d = {.reader = reader};
	dd_arena_init_growable(&d.arena, rt_alloc(), RT_GIT_CHUNK);
	dd_memory_file_growable(&d.patch, &d.arena);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_GIT_CHUNK);
	dd_slice_string args;
	d.status = rt_git_changes_arguments(repo, hash, path, old_path, &scratch, &args);
	if (d.status == DD_OK)
		d.status = browser_run(&d, repo, args, path.len == 0 ? changed_file_line : patch_line, &scratch);
	dd_arena_free(&scratch);
	return browser_finish(&d, out);
}

dd_status rt_git_changed_files(const rt_git_reader* reader, const dd_string repo, const dd_string hash,
                               const dd_block** out)
{
	return read_changes(reader, repo, hash, (dd_string){0}, (dd_string){0}, out);
}

dd_status rt_git_patch(const rt_git_reader* reader, const dd_string repo, const dd_string hash, const dd_string path,
                       const dd_string old_path, const dd_block** out)
{
	*out = NULL;
	if (!git_relative_path(path) || (old_path.len != 0 && !git_relative_path(old_path))) return DD_INVALID_ARGUMENT;
	return read_changes(reader, repo, hash, path, old_path, out);
}
