// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. Changes (app_changes.cpp). The UI thread builds a request from the file and its repository, starts an
// RT_JOB_CHANGES run and keeps the newest result. The run's work, rt_changes_compute, reads the request alone and writes two
// arenas, so it runs on the job's worker; a result holds the side-by-side rows and both sides' lines, packed.
#include "rt_changes.h"

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_diff.h"
#include "rt_diffview.h"
#include "rt_doc.h"
#include "rt_docview.h"
#include "rt_flow.h"
#include "rt_git.h"
#include "rt_path.h"
#include "rt_proc.h"
#include "rt_review.h"
#include "rt_seams.h"
#include "rt_ui.h"
#include "rt_workspace.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/utf.h"

#include <string.h>

#define RT_CHANGES_REQUEST_MAGIC UINT32_C(0x49484352) // "RCHI"
#define RT_CHANGES_MODEL_MAGIC UINT32_C(0x47484352)   // "RCHG"
#define RT_CHANGES_VERSION 1u

// The request block of a run: its strings are refs into the block, and its flags say what the work reads.
typedef struct changes_request
{
	dd_block block;
	dd_ref path;
	dd_ref repo;
	dd_ref relative;
	dd_ref git;
	dd_ref rev;
	dd_ref checkpoint;
	dd_ref working;
	uint32_t flags;
	uint32_t zero;
} changes_request;

enum
{
	REQUEST_AGAINST_DISK = 1u << 0,
	REQUEST_HAS_CHECKPOINT = 1u << 1,
	REQUEST_HAS_CHECKPOINT_TEXT = 1u << 2,
	REQUEST_UNSAVED = 1u << 3,
	REQUEST_WORKING_MISSING = 1u << 4,
};

static void layout_request(dd_packer* p, const void* draft_value)
{
	const rt_changes_input* in = draft_value;
	const dd_ref head = dd_pack_space(p, sizeof(changes_request), _Alignof(changes_request));
	const dd_ref path = dd_pack_string(p, in->path);
	const dd_ref repo = dd_pack_string(p, in->repo);
	const dd_ref relative = dd_pack_string(p, in->relative);
	const dd_ref git = dd_pack_string(p, in->git);
	const dd_ref rev = dd_pack_string(p, in->rev);
	const dd_ref checkpoint = dd_pack_string(p, in->checkpoint);
	const dd_ref working = dd_pack_string(p, in->working);
	changes_request* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->path = path;
	h->repo = repo;
	h->relative = relative;
	h->git = git;
	h->rev = rev;
	h->checkpoint = checkpoint;
	h->working = working;
	h->flags = (in->against_disk ? REQUEST_AGAINST_DISK : 0) | (in->has_checkpoint ? REQUEST_HAS_CHECKPOINT : 0) |
	           (in->has_checkpoint_text ? REQUEST_HAS_CHECKPOINT_TEXT : 0) | (in->unsaved ? REQUEST_UNSAVED : 0) |
	           (in->working_missing ? REQUEST_WORKING_MISSING : 0);
	h->zero = 0;
}

// The result a run packs (magic RCHG): the rows, the change starts and both sides' lines, each line its own ref.
typedef struct model_draft
{
	dd_string path;
	const rt_diff_row* rows;
	size_t row_count;
	const size_t* changes;
	size_t change_count;
	const dd_string* left;
	size_t left_count;
	const dd_string* right;
	size_t right_count;
	uint32_t added;
	uint32_t removed;
	uint32_t flags;
	uint32_t against;
} model_draft;

static void layout_model(dd_packer* p, const void* draft_value)
{
	const model_draft* d = draft_value;
	const dd_ref head = dd_pack_space(p, sizeof(rt_changes_model), _Alignof(rt_changes_model));
	const dd_ref path = dd_pack_string(p, d->path);
	const dd_span rows = dd_pack_array(p, d->row_count, sizeof(rt_diff_row), _Alignof(rt_diff_row));
	const dd_span changes = dd_pack_array(p, d->change_count, sizeof(uint32_t), _Alignof(uint32_t));
	const dd_span left = dd_pack_array(p, d->left_count, sizeof(dd_ref), _Alignof(dd_ref));
	const dd_span right = dd_pack_array(p, d->right_count, sizeof(dd_ref), _Alignof(dd_ref));
	const dd_span keys = dd_pack_array(p, d->row_count, sizeof(uint64_t), _Alignof(uint64_t));

	dd_ref* left_refs = dd_packer_records(p, left);
	for (size_t i = 0; i < d->left_count; ++i)
	{
		const dd_ref r = dd_pack_string(p, d->left[i]);
		if (left_refs != NULL) left_refs[i] = r;
	}
	dd_ref* right_refs = dd_packer_records(p, right);
	for (size_t i = 0; i < d->right_count; ++i)
	{
		const dd_ref r = dd_pack_string(p, d->right[i]);
		if (right_refs != NULL) right_refs[i] = r;
	}

	rt_diff_row* row_out = dd_packer_records(p, rows);
	if (row_out != NULL && d->row_count != 0) memcpy(row_out, d->rows, d->row_count * sizeof *row_out);
	uint32_t* change_out = dd_packer_records(p, changes);
	for (size_t i = 0; change_out != NULL && i < d->change_count; ++i) change_out[i] = (uint32_t)d->changes[i];
	uint64_t* key_out = dd_packer_records(p, keys);
	for (size_t i = 0; key_out != NULL && i < d->row_count; ++i) key_out[i] = (uint64_t)i + 1;

	rt_changes_model* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->path = path;
	h->rows = rows;
	h->changes = changes;
	h->left = left;
	h->right = right;
	h->keys = keys;
	h->row_count = (uint32_t)d->row_count;
	h->change_count = (uint32_t)d->change_count;
	h->left_count = (uint32_t)d->left_count;
	h->right_count = (uint32_t)d->right_count;
	h->added = d->added;
	h->removed = d->removed;
	h->flags = d->flags;
	h->against = d->against;
}

dd_status rt_changes_pack_input(const rt_changes_input* in, const dd_block** out)
{
	*out = rt_pack(layout_request, in, RT_CHANGES_REQUEST_MAGIC, RT_CHANGES_VERSION);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

// The output of git show, a line at a time, as one text: each line followed by its line feed. The buffer doubles, as a text
// past the arena's chunk is copied each time it grows.
typedef struct git_output
{
	dd_arena* arena;
	uint8_t* text;
	size_t len;
	size_t cap;
	bool failed;
} git_output;

static void on_git_line(void* ctx, dd_string line)
{
	git_output* out = ctx;
	if (out->failed) return;
	const size_t need = out->len + line.len + 1;
	if (need > out->cap)
	{
		size_t cap = out->cap == 0 ? 4096 : out->cap;
		while (cap < need) cap *= 2;
		uint8_t* grown = dd_arena_grow(out->arena, out->text, out->cap, cap, 1);
		if (grown == NULL)
		{
			out->failed = true;
			return;
		}
		out->text = grown;
		out->cap = cap;
	}
	if (line.len != 0) memcpy(out->text + out->len, line.p, line.len);
	out->text[need - 1] = '\n';
	out->len = need;
}

// The baseline of a request: the file on disk, the checkpoint's text, or what git shows at the revision. Flags receive what
// went wrong: the baseline is missing, or git could not be started.
static dd_string baseline_of(dd_arena* scratch, dd_arena* proc, const dd_block* input, const changes_request* req,
                             uint32_t* flags)
{
	const dd_string empty = ld_string_make(NULL, 0);
	if ((req->flags & REQUEST_AGAINST_DISK) != 0)
	{
		dd_string text = empty;
		dd_error error;
		memset(&error, 0, sizeof error);
		if (rt_doc_read_text_scratch(dd_block_string(input, req->path), scratch, &text, &error) != DD_OK)
		{
			*flags |= RT_CHANGES_HEAD_MISSING;
			return empty;
		}
		return text;
	}
	if ((req->flags & REQUEST_HAS_CHECKPOINT_TEXT) != 0) return dd_block_string(input, req->checkpoint);

	dd_slice_string args = {NULL, 0};
	const dd_string repo = dd_block_string(input, req->repo);
	if (rt_git_show_arguments(repo, dd_block_string(input, req->relative), dd_block_string(input, req->rev), scratch,
	                          &args) != DD_OK)
	{
		*flags |= RT_CHANGES_GIT_FAILED;
		return empty;
	}
	git_output output = {scratch, NULL, 0, 0, false};
	rt_proc_request request;
	memset(&request, 0, sizeof request);
	request.program = dd_block_string(input, req->git);
	request.args = ld_slice_string_view(args);
	request.folder = repo;
	request.on_line = on_git_line;
	request.ctx = &output;
	request.timeout_ms = 30000;
	const rt_seams* seams = rt_seams_get();
	int32_t exit_code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = seams->run_process(seams->ctx, &request, proc, &exit_code, &error);
	if (status != DD_OK || output.failed)
	{
		*flags |= RT_CHANGES_GIT_FAILED;
		return empty;
	}
	if (exit_code != 0)
	{
		*flags |= RT_CHANGES_HEAD_MISSING;
		return empty;
	}
	return ld_string_make(output.text, output.len);
}

dd_status rt_changes_compute(dd_arena* scratch, dd_arena* proc, const dd_block* input, const dd_block** out)
{
	*out = NULL;
	const changes_request* req = (const changes_request*)input;
	const dd_arena_mark mark = dd_arena_save(scratch);
	uint32_t flags = (req->flags & REQUEST_UNSAVED) != 0 ? RT_CHANGES_UNSAVED : 0;
	const bool missing = (req->flags & REQUEST_WORKING_MISSING) != 0;
	if (missing) flags |= RT_CHANGES_WORKING_MISSING;
	const dd_string working = missing ? (dd_string){0} : dd_block_string(input, req->working);
	const dd_string baseline = baseline_of(scratch, proc, input, req, &flags);
	if (missing && (!txt_utf8_valid(baseline) || (baseline.len != 0 && memchr(baseline.p, 0, baseline.len) != NULL)))
		flags |= RT_CHANGES_BASELINE_NOT_TEXT;

	const dd_string* left = NULL;
	const dd_string* right = NULL;
	size_t left_count = 0;
	size_t right_count = 0;
	rt_diff_rows rows = {NULL, 0};
	if ((flags & (RT_CHANGES_GIT_FAILED | RT_CHANGES_BASELINE_NOT_TEXT)) == 0)
	{
		dd_status status = rt_diff_split(scratch, baseline, &left, &left_count);
		if (status == DD_OK)
		{
			status = rt_diff_split(scratch, working, &right, &right_count);
		}
		if (status == DD_OK)
		{
			status = rt_diff_side_by_side(scratch, baseline, working, &rows);
		}
		if (status != DD_OK)
		{
			dd_arena_restore(scratch, mark);
			return status;
		}
	}

	uint32_t added = 0;
	uint32_t removed = 0;
	for (size_t i = 0; i < rows.len; ++i)
	{
		const uint8_t kind = rows.p[i].kind;
		if (kind == RT_DIFF_CHANGED || kind == RT_DIFF_ADDED) ++added;
		if (kind == RT_DIFF_CHANGED || kind == RT_DIFF_REMOVED) ++removed;
	}
	const size_t change_count = rt_diff_change_count(rows);
	size_t* changes = dd_arena_array(scratch, change_count + 1, sizeof *changes, _Alignof(size_t));
	if (changes == NULL)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}
	rt_diff_change_starts(rows, changes, change_count);

	uint32_t against = RT_CHANGES_AGAINST_HEAD;
	if ((req->flags & REQUEST_HAS_CHECKPOINT) != 0) against = RT_CHANGES_AGAINST_CHECKPOINT;
	if ((req->flags & REQUEST_AGAINST_DISK) != 0) against = RT_CHANGES_AGAINST_DISK;

	model_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.path = dd_block_string(input, req->path);
	draft.rows = rows.p;
	draft.row_count = rows.len;
	draft.changes = changes;
	draft.change_count = change_count;
	draft.left = left;
	draft.left_count = left_count;
	draft.right = right;
	draft.right_count = right_count;
	draft.added = added;
	draft.removed = removed;
	draft.flags = flags;
	draft.against = against;
	*out = rt_pack(layout_model, &draft, RT_CHANGES_MODEL_MAGIC, RT_CHANGES_VERSION);
	dd_arena_restore(scratch, mark);
	return *out != NULL ? DD_OK : DD_NO_MEMORY;
}

// ---- The UI thread ----------------------------------------------------------------------------------------------------

// The arenas are made on first use: the path, the job's two, and the UI thread's own.
static void ensure_arenas(rt_changes_state* c)
{
	if (c->text.chunk_size != 0) return;
	dd_arena_init_growable(&c->text, rt_alloc(), 4096);
	c->text_mark = dd_arena_save(&c->text);
	dd_arena_init_growable(&c->scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&c->proc, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&c->build, rt_alloc(), 64 * 1024);
}

static void set_path(rt_changes_state* c, dd_string path)
{
	if (rt_path_compare(c->path, path) == 0) return;
	dd_arena_restore(&c->text, c->text_mark);
	c->path = dd_arena_string(&c->text, path);
	c->landing = RT_CHANGES_LAND_NONE;
}

static void clear_model(rt_app* app)
{
	rt_changes_state* c = &app->changes;
	if (c->model.block != NULL)
	{
		rt_input_release(&c->model);
		c->model.block = NULL;
		c->model.refs = 0;
	}
	app->diff.rows.p = NULL;
	app->diff.rows.len = 0;
	app->diff.change_count = 0;
	app->diff.current_change = RT_DIFF_NO_CHANGE;
	app->diff.cursor_row = RT_DIFF_NO_CHANGE;
}

// The text of a document, as RT_JOB_CHANGES reads it: each line followed by its line feed, the last line that is empty
// left out, as C++ working_lines does. In the UI thread's arena; empty when refused, which leaves the arena failed.
static dd_string working_text(rt_changes_state* c, txt_buffer* buffer)
{
	size_t lines = txt_buffer_line_count(buffer);
	if (lines > 0 && txt_buffer_line(buffer, lines - 1).len == 0) --lines;
	size_t total = 0;
	for (size_t i = 0; i < lines; ++i) total += txt_buffer_line(buffer, i).len + 1;
	dd_slice_u8 out = dd_arena_bytes(&c->build, total);
	if (out.len != total) return ld_string_make(NULL, 0);
	size_t at = 0;
	for (size_t i = 0; i < lines; ++i)
	{
		const dd_string line = txt_buffer_line(buffer, i);
		if (line.len != 0) memcpy(out.p + at, line.p, line.len);
		at += line.len;
		out.p[at++] = '\n';
	}
	return ld_string_make(out.p, total);
}

// The file's path inside its repository, with '/' separators, as C++ builds it. Empty when refused, which leaves the
// arena failed.
static dd_string relative_of(rt_changes_state* c, dd_string path, dd_string repo)
{
	const size_t start = path.len < repo.len + 1 ? path.len : repo.len + 1;
	const size_t len = path.len - start;
	dd_slice_u8 out = dd_arena_bytes(&c->build, len);
	if (out.len != len) return ld_string_make(NULL, 0);
	for (size_t i = 0; i < len; ++i)
	{
		const uint8_t byte = path.p[start + i];
		out.p[i] = byte == '\\' ? (uint8_t)'/' : byte;
	}
	return ld_string_make(out.p, len);
}

static rt_doc* doc_of(rt_app* app, dd_string path)
{
	return rt_docs_find(&app->docs, path);
}

// A document is read when its disk time is set or it has edits; a new one waits for its load.
static bool is_read(rt_doc* doc)
{
	return rt_doc_disk_time(doc) != RT_DISK_TIME_PLACEHOLDER || txt_buffer_is_modified(rt_doc_buffer(doc));
}

// C++ shows_changes_of: a file of a git repository, not a binary one.
bool rt_changes_can_show_git(dd_string path)
{
	rt_repo repo;
	if (!rt_workspace_repo_of(path, &repo) || !repo.git) return false;
	return !rt_doc_is_binary(ld_view_u8_make(NULL, 0), path);
}

// Why a document read has no changes to show; null when it has.
static const char* cannot_show(const rt_doc* doc)
{
	switch (rt_doc_encoding(doc))
	{
	case RT_ENC_BINARY: return " is a binary file, so its changes are not shown here.";
	case RT_ENC_UTF16LE:
	case RT_ENC_UTF16BE: return " is UTF-16 text, so its changes are not shown here.";
	case RT_ENC_UTF32LE:
	case RT_ENC_UTF32BE: return " is UTF-32 text, so its changes are not shown here.";
	case RT_ENC_UTF8:
	default: break;
	}
	return rt_doc_is_truncated(doc) ? " is over 2 MB, so its changes are not shown here." : NULL;
}

static void say_of(rt_changes_state* c, dd_string path, const char* what)
{
	ensure_arenas(c);
	const dd_arena_mark mark = dd_arena_save(&c->build);
	const dd_string name = rt_path_leaf(path);
	ld_string_buf b = ld_string_buf_make(dd_arena_bytes(&c->build, name.len + 96));
	ld_string_buf_add(&b, name);
	ld_string_buf_add(&b, dd_string_cstr(what));
	rt_chrome_set_message(ld_string_buf_text(&b));
	dd_arena_restore(&c->build, mark);
}

bool rt_changes_document_has(void)
{
	const rt_doc* doc = rt_docs_active(&rt_state()->docs);
	return doc != NULL && rt_changes_can_show_git(rt_doc_path(doc)) && cannot_show(doc) == NULL;
}

static bool working_file_missing(const dd_string path)
{
	sys_path_state state;
	dd_error error = {0};
	return sys_path_state_get(path, &state, &error) == DD_OK && state.presence == SYS_PRESENCE_NOT_FOUND;
}

// C++ can_compare_with_disk: the active document is a text file read from a file on disk.
static bool can_compare_with_disk(const rt_doc* doc)
{
	return rt_doc_disk_time(doc) > RT_DISK_TIME_PLACEHOLDER && rt_doc_encoding(doc) != RT_ENC_BINARY &&
	       rt_path_is_usable(rt_doc_path(doc));
}

static void describe(rt_app* app, const rt_changes_model* m)
{
	rt_changes_state* c = &app->changes;
	const dd_arena_mark mark = dd_arena_save(&c->build);
	const dd_string name = rt_path_leaf(dd_block_string(&m->block, m->path));
	const bool against_disk = m->against == RT_CHANGES_AGAINST_DISK;
	const dd_string against = against_disk                                  ? dd_string_cstr("the file on disk")
	                          : m->against == RT_CHANGES_AGAINST_CHECKPOINT ? dd_string_cstr("the checkpoint")
	                                                                        : dd_string_cstr("HEAD");
	dd_slice_u8 storage = dd_arena_bytes(&c->build, name.len + 512);
	ld_string_buf b = ld_string_buf_make(storage);
	if ((m->flags & RT_CHANGES_GIT_FAILED) != 0)
	{
		ld_string_buf_add(&b, dd_string_cstr("Could not read the Git baseline."));
	}
	else if ((m->flags & RT_CHANGES_BASELINE_NOT_TEXT) != 0)
	{
		ld_string_buf_add(&b, name);
		ld_string_buf_add(&b, dd_string_cstr(" was deleted, but its Git baseline is not UTF-8 text."));
	}
	else if (against_disk && (m->flags & RT_CHANGES_HEAD_MISSING) != 0)
	{
		ld_string_buf_add(&b, name);
		ld_string_buf_add(&b, dd_string_cstr(" is no longer on disk: Save writes it back."));
	}
	else if ((m->flags & RT_CHANGES_WORKING_MISSING) != 0 &&
	         ((m->flags & RT_CHANGES_HEAD_MISSING) != 0 || m->removed == 0))
	{
		ld_string_buf_add(&b, name);
		ld_string_buf_add(&b, dd_string_cstr((m->flags & RT_CHANGES_HEAD_MISSING) != 0
		                                         ? ": missing from disk and no baseline could be read."
		                                         : ": deleted (the baseline file was empty)."));
	}
	else if (m->added + m->removed == 0)
	{
		ld_string_buf_add(&b, name);
		ld_string_buf_add(&b,
		                  dd_string_cstr(against_disk ? ": the same as the file on disk." : ": no changes against "));
		if (!against_disk) ld_string_buf_add(&b, against);
	}
	else
	{
		ld_string_buf_add(&b, name);
		ld_string_buf_add(&b, dd_string_cstr(": +"));
		ld_string_buf_add_u64(&b, m->added);
		ld_string_buf_add(&b, dd_string_cstr(" \xE2\x88\x92"));
		ld_string_buf_add_u64(&b, m->removed);
		ld_string_buf_add(&b, dd_string_cstr(" against "));
		ld_string_buf_add(&b, against);
		ld_string_buf_add(&b, dd_string_cstr("."));
	}
	rt_chrome_set_message(ld_string_buf_text(&b));
	dd_arena_restore(&c->build, mark);
}

// Clean files retain their normal navigation links and rendered previews.
static void sync_layout(rt_app* app)
{
	rt_changes_state* c = &app->changes;
	if (!c->automatic) return;
	const bool show = app->settings.navigate && !app->settings.diff_markers && app->diff.change_count != 0;
	if (show == c->shown) return;
	const int32_t line = rt_docview_current_line(); // of the source, before the changes replace it
	c->shown = show;
	if (show)
	{
		describe(app, (const rt_changes_model*)c->model.block);
		if (app->flow.focus == RT_FOCUS_TEXT) rt_flow_set_focus(RT_FOCUS_DIFF);
		if (line >= 0) rt_diffview_reveal(line);
	}
	else
	{
		if (app->flow.focus == RT_FOCUS_DIFF) rt_flow_set_focus(RT_FOCUS_TEXT);
		rt_chrome_set_message((dd_string){0});
	}
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
}

// The first row of each change of the current model.
static const uint32_t* change_starts(size_t* count)
{
	*count = 0;
	const rt_changes_model* m = rt_changes_current();
	return m != NULL ? dd_block_array(&m->block, m->changes, sizeof(uint32_t), _Alignof(uint32_t), count) : NULL;
}

// The change to go to from a row: the first at it or after it, or the last before it. count when there is none.
static size_t change_from(const uint32_t* starts, size_t count, size_t row, bool forward)
{
	if (forward)
	{
		size_t i = 0;
		while (i < count && starts[i] < row) ++i;
		return i;
	}
	size_t i = count;
	while (i > 0 && starts[i - 1] >= row) --i;
	return i > 0 ? i - 1 : count;
}

// Puts the cursor on a change, in view and with the keyboard on it, wherever the view was scrolled to.
static void go_to_change(rt_app* app, const uint32_t* starts, size_t change)
{
	app->diff.current_change = change;
	app->diff.cursor_row = starts[change];
	rt_diffview_reveal_change();
	rt_flow_set_focus(RT_FOCUS_DIFF);
	app->docview.focus_page = true;
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_TITLE);
}

// The model a step waited for is here: the cursor goes to the change the step asked for.
static void land(rt_app* app)
{
	rt_changes_state* c = &app->changes;
	const rt_changes_landing landing = c->landing;
	c->landing = RT_CHANGES_LAND_NONE;
	size_t count = 0;
	const uint32_t* starts = change_starts(&count);
	if (landing == RT_CHANGES_LAND_NONE || starts == NULL || count == 0) return;
	size_t change = landing == RT_CHANGES_LAND_LAST ? count - 1 : 0;
	if (landing == RT_CHANGES_LAND_AFTER || landing == RT_CHANGES_LAND_BEFORE)
	{
		const bool forward = landing == RT_CHANGES_LAND_AFTER;
		const rt_diff_rows rows = app->diff.rows;
		size_t row = 0;
		while (row < rows.len && rows.p[row].right < c->landing_line) ++row;
		change = change_from(starts, count, row, forward);
		if (change == count) change = forward ? count - 1 : 0;
	}
	go_to_change(app, starts, change);
}

static void show_model(rt_app* app, const dd_block* result)
{
	rt_changes_state* c = &app->changes;
	const rt_changes_model* m = (const rt_changes_model*)result;
	const rt_changes_model* old = rt_changes_current();
	const bool again = c->shown && old != NULL &&
	                   rt_path_compare(dd_block_string(&old->block, old->path), dd_block_string(result, m->path)) == 0;
	if (again) rt_diffview_keep();
	clear_model(app);
	rt_input_init(&c->model, result);
	size_t count = 0;
	const rt_diff_row* rows = dd_block_array(result, m->rows, sizeof(rt_diff_row), _Alignof(rt_diff_row), &count);
	app->diff.rows.p = rows;
	app->diff.rows.len = count;
	app->diff.change_count = m->change_count;
	if (again) rt_diffview_restore();
	if (c->automatic)
	{
		const bool was_shown = c->shown;
		sync_layout(app);
		if ((was_shown && c->shown) || (m->flags & RT_CHANGES_GIT_FAILED) != 0) describe(app, m);
	}
	else describe(app, m);
	land(app);
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
}

// Starts a run on the job's strand. The run keeps its request until its take; the job's reference is the run's.
static dd_status start_run(rt_app* app, rt_changes_state* c, const rt_changes_input* in);

static void work_changes(void* ctx, rt_ticket ticket)
{
	rt_changes_run* run = ctx;
	rt_changes_state* c = &rt_state()->changes;
	const dd_block* result = NULL;
	(void)rt_changes_compute(&c->scratch, &c->proc, run->input.block, &result);
	rt_job_deliver(&rt_state()->jobs, ticket, result);
}

static dd_status start_run(rt_app* app, rt_changes_state* c, const rt_changes_input* in)
{
	const rt_changes_run* free_slot = &c->runs[c->started % RT_JOB_QUEUE_MAX];
	if (free_slot->used) return DD_LIMIT;
	const dd_block* block = NULL;
	dd_status status = rt_changes_pack_input(in, &block);
	if (status != DD_OK) return status;

	rt_changes_run* run = &c->runs[c->started % RT_JOB_QUEUE_MAX];
	rt_input_init(&run->input, block);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_CHANGES);
	c->generation = ticket.generation;
	status = rt_job_run_input(&app->jobs, ticket, &run->input, work_changes, run);
	if (status != DD_OK)
	{
		rt_input_release(&run->input);
		return status;
	}
	run->generation = ticket.generation;
	run->used = true;
	++c->started;
	return DD_OK;
}

// The changes of a file against its baseline in git: the request reads the working text now and names the repository.
static dd_status refresh_against_head(rt_app* app, rt_changes_state* c, rt_doc* doc)
{
	const dd_arena_mark mark = dd_arena_save(&c->build);
	rt_repo repo;
	if (!rt_workspace_repo_of(c->path, &repo) || !repo.git)
	{
		dd_arena_restore(&c->build, mark);
		return DD_OK;
	}
	const char* why = doc != NULL ? cannot_show(doc) : NULL;
	if (why != NULL)
	{
		// The file itself shows, rather than an empty page
		dd_arena_restore(&c->build, mark);
		say_of(c, c->path, why);
		rt_changes_close();
		return DD_OK;
	}
	rt_changes_input in;
	memset(&in, 0, sizeof in);
	in.path = c->path;
	in.repo = repo.path;
	in.relative = relative_of(c, c->path, repo.path);
	in.git = rt_git_executable();
	in.rev = dd_string_cstr("HEAD");
	in.has_checkpoint = !c->automatic && rt_review_has_checkpoint();
	if (in.has_checkpoint)
	{
		dd_string head;
		if (rt_review_checkpoint_head_of(repo.path, &head) && head.len != 0) in.rev = head;
		in.has_checkpoint_text = rt_review_checkpoint_text(c->path, &in.checkpoint);
	}
	in.working_missing = doc == NULL;
	if (doc != NULL)
	{
		in.unsaved = txt_buffer_is_modified(rt_doc_buffer(doc));
		in.working = working_text(c, rt_doc_buffer(doc));
	}
	// A piece the arena refused leaves it failed until the restore, so the request is refused whole
	const dd_status status = c->build.failed ? DD_NO_MEMORY : start_run(app, c, &in);
	dd_arena_restore(&c->build, mark);
	if (status == DD_OK) c->pending = false;
	return status;
}

// Against the disk: the file as it is on disk is read by the run, beside the working text.
static dd_status refresh_against_disk(rt_app* app, rt_changes_state* c, rt_doc* doc)
{
	const dd_arena_mark mark = dd_arena_save(&c->build);
	rt_changes_input in;
	memset(&in, 0, sizeof in);
	in.path = c->path;
	in.against_disk = true;
	in.unsaved = txt_buffer_is_modified(rt_doc_buffer(doc));
	in.working = working_text(c, rt_doc_buffer(doc));
	const dd_status status = c->build.failed ? DD_NO_MEMORY : start_run(app, c, &in);
	dd_arena_restore(&c->build, mark);
	if (status == DD_OK) c->pending = false;
	return status;
}

dd_status rt_changes_refresh(void)
{
	rt_app* app = rt_state();
	rt_changes_state* c = &app->changes;
	if (c->path.len == 0 || c->timer) return DD_OK;
	ensure_arenas(c);
	const bool missing = !c->automatic && !c->against_disk && working_file_missing(c->path);
	rt_doc* doc = doc_of(app, c->path);
	if (!missing && doc == NULL)
	{
		rt_changes_close();
		rt_flow_message(dd_string_cstr("Reopen Changes to compare the file now on disk."));
		return DD_NOT_FOUND;
	}
	if (!missing && !is_read(doc))
	{
		c->pending = true;
		return DD_OK;
	}
	const dd_status status = c->against_disk ? refresh_against_disk(app, c, doc)
	                                         : refresh_against_head(app, c, missing ? NULL : doc);
	if (status != DD_OK)
	{
		c->landing = RT_CHANGES_LAND_NONE;
		rt_flow_message(dd_string_cstr("Could not start calculating changes for this file."));
	}
	return status;
}

static void stop_timer(rt_changes_state* c)
{
	rt_ui_timer_disarm(&c->timer, RT_ACT_SHELL_TIMER_CHANGES);
}

void rt_changes_timer(void)
{
	rt_changes_state* c = &rt_state()->changes;
	if (!c->timer) return;
	stop_timer(c);
	(void)rt_changes_refresh();
}

void rt_changes_sync_document(void)
{
	rt_app* app = rt_state();
	rt_changes_state* c = &app->changes;
	if (c->shown && !c->automatic) return;
	rt_doc* doc = rt_docs_active(&app->docs);
	if (doc == NULL || app->flow.changes_folder.len != 0 || !is_read(doc) || rt_doc_is_truncated(doc) ||
	    rt_doc_encoding(doc) == RT_ENC_BINARY)
	{
		rt_changes_close();
		return;
	}
	const dd_string path = rt_doc_path(doc);
	txt_buffer* buffer = rt_doc_buffer(doc);
	const bool git = rt_changes_can_show_git(path) && rt_git_executable().len != 0 &&
	                 rt_doc_encoding(doc) != RT_ENC_UTF16LE && rt_doc_encoding(doc) != RT_ENC_UTF16BE;
	if (!git && !(can_compare_with_disk(doc) && txt_buffer_is_modified(buffer)))
	{
		rt_changes_close();
		return;
	}
	const uint64_t revision = txt_buffer_revision(buffer);
	const bool same = c->automatic && c->against_disk == !git && rt_path_compare(c->path, path) == 0;
	if (same && c->revision == revision)
	{
		sync_layout(app);
		return;
	}
	if (!same)
	{
		rt_changes_close();
		ensure_arenas(c);
		set_path(c, path);
		c->automatic = true;
		c->against_disk = !git;
	}
	c->revision = revision;
	c->generation = 0;
	// Changes being read stay until the newer ones replace them, rather than the source showing in between.
	const bool reading = same && c->shown && app->settings.navigate;
	if (!reading)
	{
		clear_model(app);
		sync_layout(app);
	}
	stop_timer(c);
	// Coalesce typing, including undo, before packing the text and reading HEAD again.
	if (same && !app->settings.navigate) rt_ui_timer_arm(&c->timer, RT_ACT_SHELL_TIMER_CHANGES, 200);
	if (!c->timer && rt_changes_refresh() != DD_OK && reading)
	{
		clear_model(app);
		sync_layout(app);
	}
}

void rt_changes_set_markers(bool markers)
{
	rt_app* app = rt_state();
	app->settings.diff_markers = markers;
	if (markers && !app->changes.automatic) rt_changes_close();
	sync_layout(app);
	rt_flow_invalidate(RT_INVALID_STATUS | RT_INVALID_DOCUMENT);
}

rt_changes_layout_id rt_changes_layout(void)
{
	const rt_app* app = rt_state();
	if (app->settings.diff_markers && !app->changes.shown) return RT_CHANGES_MARKERS;
	return app->settings.inline_diff ? RT_CHANGES_INLINE : RT_CHANGES_SIDE_BY_SIDE;
}

// Says why a layout just chosen leaves the source showing. A file still being compared says so itself when it is done.
static void explain_no_changes(rt_app* app)
{
	rt_changes_state* c = &app->changes;
	const rt_doc* doc = rt_docs_active(&app->docs);
	if (c->shown || doc == NULL) return;
	const char* why = cannot_show(doc);
	if (why == NULL && c->automatic && !c->pending && !c->timer && c->model.block != NULL)
		why = " has no changes to show.";
	if (why != NULL) say_of(c, rt_doc_path(doc), why);
}

void rt_changes_set_layout(rt_changes_layout_id layout)
{
	rt_app* app = rt_state();
	const bool markers = layout == RT_CHANGES_MARKERS;
	if (!markers)
	{
		app->settings.inline_diff = layout == RT_CHANGES_INLINE;
		if (!app->settings.navigate) rt_flow_set_navigating(true);
	}
	rt_changes_set_markers(markers);
	if (markers) rt_chrome_set_message((dd_string){0});
	else explain_no_changes(app);
}

bool rt_changes_layout_available(void)
{
	rt_app* app = rt_state();
	if (app->timeline.shown) return false;
	if (app->changes.shown) return true;
	rt_doc* doc = rt_docs_active(&app->docs);
	return doc != NULL && app->flow.changes_folder.len == 0 && app->flow.mode.content != RT_VIEW_HEX &&
	       (rt_changes_can_show_git(rt_doc_path(doc)) || txt_buffer_is_modified(rt_doc_buffer(doc)));
}

static void show_path(rt_app* app, dd_string path, bool against_disk, rt_changes_landing landing)
{
	if (!app->settings.navigate) rt_flow_set_navigating(true);
	app->flow.changes_folder = (dd_string){0};
	rt_changes_state* c = &app->changes;
	stop_timer(c);
	const bool newly = !c->shown || c->against_disk != against_disk || c->automatic;
	const bool different_path = rt_path_compare(c->path, path) != 0;
	set_path(c, path);
	if (newly || different_path)
	{
		clear_model(app);
		c->generation = 0;
		c->pending = false;
		rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
	}
	c->shown = true;
	c->against_disk = against_disk;
	c->automatic = false;
	c->landing = landing;
	if (newly) rt_flow_set_focus(RT_FOCUS_DIFF);
}

static dd_status show_changes(dd_string path, bool against_disk, rt_changes_landing landing)
{
	rt_app* app = rt_state();
	rt_changes_state* c = &app->changes;
	ensure_arenas(c);
	if (against_disk)
	{
		const rt_doc* active = rt_docs_active(&app->docs);
		if (active == NULL || rt_path_compare(rt_doc_path(active), path) != 0 || !can_compare_with_disk(active))
		{
			rt_chrome_set_message(
				dd_string_cstr("Only a text document read from a file can be compared with the disk."));
			return DD_INVALID_ARGUMENT;
		}
		show_path(app, path, true, landing);
		return rt_changes_refresh();
	}

	rt_repo repo;
	if (!rt_workspace_repo_of(path, &repo) || !repo.git)
	{
		rt_chrome_set_message(dd_string_cstr("Only a file in a git repository has changes to show."));
		return DD_INVALID_ARGUMENT;
	}
	// A deleted file has no document to show in its place, so Changes says what it was
	if (!rt_changes_can_show_git(path) && !working_file_missing(path))
	{
		say_of(c, path, " is a binary file, so its changes are not shown here.");
		return DD_UNSUPPORTED;
	}
	if (rt_git_executable().len == 0)
	{
		rt_chrome_set_message(dd_string_cstr("git was not found on PATH."));
		return DD_NOT_FOUND;
	}
	show_path(app, path, false, landing);
	if (working_file_missing(c->path)) return rt_changes_refresh();
	// The file becomes the document, as choosing it in the browser makes it; a file still loading has its changes read
	// once it has loaded (WP2 calls rt_changes_refresh then)
	const rt_doc* active = rt_docs_active(&app->docs);
	if (active == NULL || rt_path_compare(rt_doc_path(active), c->path) != 0)
	{
		const dd_status status = rt_flow_open_path(c->path, -1, -1);
		if (status != DD_OK)
		{
			rt_changes_close();
			return status;
		}
	}
	return rt_changes_refresh();
}

dd_status rt_changes_show(dd_string path, bool against_disk)
{
	return show_changes(path, against_disk, RT_CHANGES_LAND_NONE);
}

dd_status rt_changes_show_at(dd_string path, rt_changes_landing landing, int32_t line)
{
	rt_state()->changes.landing_line = line;
	const dd_status status = show_changes(path, false, landing);
	if (status == DD_OK && rt_changes_shown())
		rt_flow_set_focus(RT_FOCUS_DIFF); // opening the file gave the keyboard to its text
	return status;
}

bool rt_changes_landing_pending(void)
{
	const rt_changes_state* c = &rt_state()->changes;
	return c->shown && c->landing != RT_CHANGES_LAND_NONE;
}

void rt_changes_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_changes_state* c = &app->changes;
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		if (c->runs[i].used && c->runs[i].generation == ticket.generation)
		{
			c->runs[i].used = false;
			break;
		}
	}
	if (ticket.generation != c->generation || (!c->shown && !c->automatic))
	{
		rt_block_free(result);
		return;
	}
	c->pending = false;
	if (c->automatic)
	{
		rt_doc* doc = rt_docs_active(&app->docs);
		if (doc == NULL || rt_path_compare(rt_doc_path(doc), c->path) != 0 ||
		    txt_buffer_revision(rt_doc_buffer(doc)) != c->revision)
		{
			rt_block_free(result);
			rt_flow_invalidate(RT_INVALID_DOCUMENT);
			return;
		}
	}
	if (result != NULL) show_model(app, result);
	else
	{
		c->landing = RT_CHANGES_LAND_NONE;
		clear_model(app);
		sync_layout(app);
		rt_flow_invalidate(RT_INVALID_DOCUMENT);
		rt_flow_message(dd_string_cstr("Could not calculate changes for this file."));
	}
}

bool rt_changes_step(bool forward, bool wrap)
{
	rt_app* app = rt_state();
	const rt_diff_state* d = &app->diff;
	size_t count = 0;
	const uint32_t* starts = change_starts(&count);
	if (!app->changes.shown || starts == NULL || count == 0) return false;
	size_t next = count;
	if (d->current_change < count)
	{
		if (forward) next = d->current_change + 1;
		else if (d->current_change > 0) next = d->current_change - 1;
	}
	else if (d->cursor_row < d->rows.len) next = change_from(starts, count, d->cursor_row, forward);
	else next = forward ? 0 : count - 1;
	if (next == count)
	{
		if (!wrap) return false;
		next = forward ? 0 : count - 1;
	}
	go_to_change(app, starts, next);
	return true;
}

void rt_changes_close(void)
{
	rt_app* app = rt_state();
	rt_changes_state* c = &app->changes;
	if (!c->shown && !c->automatic) return;
	stop_timer(c);
	const bool had_focus = app->flow.focus == RT_FOCUS_DIFF;
	c->shown = false;
	c->automatic = false;
	c->against_disk = false;
	c->pending = false;
	c->generation = 0;
	set_path(c, ld_string_make(NULL, 0));
	clear_model(app);
	if (had_focus) rt_flow_set_focus(RT_FOCUS_TEXT);
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
}

// The working line a row opens: the first row from it that has one, else the last line of the working text.
static int32_t right_line_from(rt_app* app, size_t row)
{
	const rt_diff_rows rows = app->diff.rows;
	for (size_t i = row; i < rows.len; ++i)
		if (rows.p[i].right >= 0) return rows.p[i].right;
	const rt_changes_model* m = rt_changes_current();
	return m != NULL && m->right_count > 0 ? (int32_t)m->right_count - 1 : -1;
}

void rt_changes_open_row(const size_t row)
{
	// C++ on_open_line: the file opens at the working line of the row, and Changes gives way to the editor
	rt_app* app = rt_state();
	const rt_changes_model* m = rt_changes_current();
	if (m == NULL)
	{
		return;
	}
	const int32_t line = right_line_from(app, row);
	if (line < 0) return;
	dd_arena* build = &app->changes.build;
	const dd_arena_mark mark = dd_arena_save(build);
	const dd_string path = dd_arena_string(build, dd_block_string(&m->block, m->path));
	if (path.p == NULL)
	{
		dd_arena_restore(build, mark);
		rt_flow_message(dd_string_cstr("Could not open the working file."));
		return;
	}
	rt_changes_set_markers(true);
	(void)rt_flow_open_path(path, line, 0);
	dd_arena_restore(build, mark);
}
bool rt_changes_shown(void)
{
	return rt_state()->changes.shown;
}

dd_string rt_changes_path(void)
{
	return rt_state()->changes.path;
}

dd_string rt_changes_file_shown(void)
{
	if (rt_changes_shown()) return rt_changes_path();
	const rt_doc* active = rt_docs_active(&rt_state()->docs);
	return active != NULL ? rt_doc_path(active) : (dd_string){0};
}

const rt_changes_model* rt_changes_current(void)
{
	const rt_changes_state* c = &rt_state()->changes;
	return (const rt_changes_model*)c->model.block;
}

bool rt_changes_pending(void)
{
	return rt_state()->changes.pending;
}

void rt_changes_free(void)
{
	rt_app* app = rt_state();
	rt_changes_state* c = &app->changes;
	clear_model(app);
	dd_arena_free(&c->text);
	dd_arena_free(&c->scratch);
	dd_arena_free(&c->proc);
	dd_arena_free(&c->build);
	memset(c, 0, sizeof *c);
}
