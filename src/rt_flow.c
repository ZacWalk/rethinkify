// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP2. What the user opens and where they have been: the documents' lifecycle, Back and Forward, the workspace folder
// and the recent lists, the save questions, the file dialogs' answers, zoom, focus and the title. Each function keeps the order
// of effects of the C++ function it ports (app.cpp, app_state.h, app_disk.cpp, app_bars.cpp and app_commands.cpp).

#include "rt_flow.h"

#include "rt_app.h"
#include "rt_changes.h"
#include "rt_chrome.h"
#include "rt_cparse.h"
#include "rt_diff.h"
#include "rt_disk.h"
#include "rt_docview.h"
#include "rt_explore.h"
#include "rt_explore_view.h"
#include "rt_git.h"
#include "rt_main.h"
#include "rt_path.h"
#include "rt_projects.h"
#include "rt_review.h"
#include "rt_search.h"
#include "rt_settings.h"
#include "rt_sidebar.h"
#include "rt_sys.h"
#include "rt_tree.h"
#include "rt_ui.h"
#include "rt_workspace.h"

#include "libdesktop/platform.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/ui.h"

#include <stdio.h>
#include <string.h>

// The flow's arenas grow in chunks of this size.
#define FLOW_ARENA_CHUNK 4096

// The request a RT_JOB_LOAD job reads (magic RFLD): the path, the place to reveal once it is read (-1 for none), the request's
// generation and its flags.
#define RT_FLOW_LOAD_MAGIC UINT32_C(0x444C4652)
#define RT_FLOW_LOAD_VERSION UINT32_C(1)

enum
{
	RT_FLOW_LOAD_RELOAD = 1u << 0,       // read again into an open document: no document is opened
	RT_FLOW_LOAD_DISCARD = 1u << 1,      // its edits are thrown away: no changed lines are counted
	RT_FLOW_LOAD_WAS_MODIFIED = 1u << 2, // the document had edits when the read began
	RT_FLOW_LOAD_VERIFY = 1u << 3,       // F5: compare before replacing a clean buffer, never discard edits
};

typedef struct flow_load_block
{
	dd_block head;
	dd_ref path;
	int32_t line;
	int32_t column;
	int32_t length;
	uint32_t generation;
	uint32_t flags;
	uint64_t revision; // the document's edit revision when the read was asked for
} flow_load_block;

typedef struct flow_load_draft
{
	dd_string path;
	int32_t line;
	int32_t column;
	int32_t length;
	uint32_t generation;
	uint32_t flags;
	uint64_t revision;
} flow_load_draft;

// A place a read reveals: a 0-based line and column, and the bytes it selects (C++ open_path_and_select).
typedef struct flow_target
{
	int32_t line;
	int32_t column;
	int32_t length;
} flow_target;

// What the system says of a path on disk.
typedef struct flow_file
{
	bool exists;      // a file or a folder is there
	bool missing;     // the system confirms that nothing is there
	bool folder;      // what is there is a folder
	int64_t modified; // its modified time, as the system gives it
} flow_file;

// ---- Small helpers ----------------------------------------------------------------------------------------------------

static rt_flow_state* flow(void)
{
	return &rt_state()->flow;
}

static bool saved_path(const dd_string path)
{
	return path.len > 0 && rt_path_is_usable(path);
}

static bool same_path(const dd_string a, const dd_string b)
{
	return a.len > 0 && b.len > 0 && rt_path_compare(a, b) == 0;
}

static int32_t clamp_i32(const int32_t value, const int32_t low, const int32_t high)
{
	return value < low ? low : (value > high ? high : value);
}

// The disk time a document keeps for a file's time (rt_doc.c): a time of 0 or 1 is kept as 2.
static uint64_t disk_time_of(const int64_t modified)
{
	const uint64_t value = (uint64_t)modified;
	return value <= RT_DISK_TIME_PLACEHOLDER ? 2 : value;
}

static flow_file file_at(const dd_string path)
{
	flow_file out;
	memset(&out, 0, sizeof out);
	if (!rt_path_is_usable(path)) return out;
	sys_file_info info;
	dd_error error;
	memset(&info, 0, sizeof info);
	memset(&error, 0, sizeof error);
	const dd_status status = sys_path_info(rt_sys_text(path), &info, &error);
	if (status == DD_OK)
	{
		out.exists = true;
		out.folder = info.kind == SYS_KIND_DIRECTORY;
		out.modified = info.modified;
	}
	else
	{
		out.missing = status == DD_NOT_FOUND;
	}
	return out;
}

// Copies text into arena, with a zero byte after it. The arena is made when it has none.
static dd_status copy_text(dd_arena* arena, const dd_string text, dd_string* out)
{
	if (arena->chunk_size == 0) dd_arena_init_growable(arena, rt_alloc(), FLOW_ARENA_CHUNK);
	uint8_t* p = dd_arena_alloc_uninit(arena, text.len + 1, 1);
	if (p == NULL) return DD_NO_MEMORY;
	if (text.len > 0) memcpy(p, text.p, text.len);
	p[text.len] = 0;
	*out = dd_string_make(p, text.len);
	return DD_OK;
}

// The parts laid end to end, in one allocation of arena.
static dd_status join_parts(dd_arena* arena, const dd_string* parts, const size_t count, dd_string* out)
{
	size_t total = 0;
	for (size_t i = 0; i < count; ++i) total += parts[i].len;
	uint8_t* p = dd_arena_alloc_uninit(arena, total + 1, 1);
	if (p == NULL) return DD_NO_MEMORY;
	size_t at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (parts[i].len > 0) memcpy(p + at, parts[i].p, parts[i].len);
		at += parts[i].len;
	}
	p[total] = 0;
	*out = dd_string_make(p, total);
	return DD_OK;
}

// Shows the parts as the message bar's text (rt_chrome_set_message copies it).
static void say(const dd_string* parts, const size_t count)
{
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string text;
	if (join_parts(&tmp, parts, count, &text) == DD_OK) rt_flow_message(text);
	dd_arena_free(&tmp);
}

// The path as the program holds it: normalised into arena. An unusable path is DD_INVALID_ARGUMENT.
static dd_status normalise(const dd_string path, dd_arena* arena, dd_string* out)
{
	if (!rt_path_is_usable(path)) return DD_INVALID_ARGUMENT;
	return rt_path_normalize(path, arena, out);
}

// The current folder, copied into arena.
static dd_status current_folder(dd_arena* arena, dd_string* out)
{
	uint8_t* storage = dd_arena_alloc_uninit(arena, RT_PATH_MAX, 1);
	if (storage == NULL) return DD_NO_MEMORY;
	dd_string folder;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_u8_make(storage, RT_PATH_MAX), &folder,
	                                         &error);
	if (status != DD_OK) return status;
	*out = folder;
	return DD_OK;
}

// The folder a new or a saved document goes in (C++ save_folder): its document's folder, else the workspace's, else the
// current folder. The text lies in arena or in the document or the workspace, valid for the caller's use.
static dd_status save_folder_of(dd_arena* arena, dd_string* out)
{
	rt_doc* doc = rt_docs_active(&rt_state()->docs);
	if (doc != NULL && rt_doc_path(doc).len > 0)
	{
		*out = rt_path_parent(rt_doc_path(doc));
		return DD_OK;
	}
	if (flow()->root.len > 0)
	{
		*out = flow()->root;
		return DD_OK;
	}
	return current_folder(arena, out);
}

// ---- The recent lists ------------------------------------------------------------------------------------------------

// Replaces the entries of list with items, in order, at most cap of them. The items may lie in the list: they are copied
// before the list is emptied.
static dd_status replace_list(rt_text_list* list, const size_t cap, const dd_string* items, const size_t count)
{
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string* copies = dd_arena_array(&tmp, count > 0 ? count : 1, sizeof *copies, _Alignof(dd_string));
	dd_status status = copies != NULL ? DD_OK : DD_NO_MEMORY;
	for (size_t i = 0; status == DD_OK && i < count; ++i) status = copy_text(&tmp, items[i], &copies[i]);
	if (status == DD_OK)
	{
		rt_text_list_free(list);
		status = rt_text_list_init(list, cap);
		for (size_t i = 0; status == DD_OK && i < count; ++i) status = rt_text_list_append(list, copies[i]);
	}
	dd_arena_free(&tmp);
	return status;
}

// C++ remember_root_folder: the folder moves to the front of the recent folders with the document it had, or with the one
// given. The documents stay paired with the folders by index.
static void remember_root_folder(const dd_string folder, const dd_string document)
{
	if (folder.len == 0) return;
	rt_session* session = &rt_state()->session;
	const size_t folder_count = session->recent_folders.count;
	const size_t document_count = session->recent_documents.count;
	size_t found = folder_count;
	for (size_t i = 0; i < folder_count && found == folder_count; ++i)
	{
		if (same_path(rt_text_list_get(&session->recent_folders, i), folder)) found = i;
	}
	dd_string remembered = document;
	if (found < folder_count && document.len == 0 && found < document_count)
		remembered = rt_text_list_get(&session->recent_documents, found);

	dd_string folders[RT_RECENT_FOLDERS];
	size_t folder_n = 0;
	folders[folder_n++] = folder;
	for (size_t i = 0; i < folder_count && folder_n < RT_RECENT_FOLDERS; ++i)
	{
		if (i != found) folders[folder_n++] = rt_text_list_get(&session->recent_folders, i);
	}
	dd_string documents[RT_RECENT_DOCUMENTS];
	size_t document_n = 0;
	documents[document_n++] = remembered;
	for (size_t i = 0; i < document_count && document_n < RT_RECENT_DOCUMENTS; ++i)
	{
		if (i != found) documents[document_n++] = rt_text_list_get(&session->recent_documents, i);
	}
	(void)replace_list(&session->recent_folders, RT_RECENT_FOLDERS, folders, folder_n);
	(void)replace_list(&session->recent_documents, RT_RECENT_DOCUMENTS, documents, document_n);
}

// C++ remember_root_document: the document opened last in a folder that is recent; a folder not yet recent is remembered.
static void remember_root_document(const dd_string folder, const dd_string document)
{
	if (folder.len == 0 || document.len == 0) return;
	rt_session* session = &rt_state()->session;
	const size_t folder_count = session->recent_folders.count;
	for (size_t i = 0; i < folder_count; ++i)
	{
		if (!same_path(rt_text_list_get(&session->recent_folders, i), folder)) continue;
		size_t count = session->recent_documents.count;
		if (i >= count) count = i + 1;
		dd_string documents[RT_RECENT_DOCUMENTS];
		for (size_t j = 0; j < count; ++j)
			documents[j] = j < session->recent_documents.count ? rt_text_list_get(&session->recent_documents, j)
			                                                   : dd_string_make(NULL, 0);
		documents[i] = document;
		(void)replace_list(&session->recent_documents, RT_RECENT_DOCUMENTS, documents, count);
		return;
	}
	remember_root_folder(folder, document);
}

// C++ recent_root_document: the document last open in a recent folder, empty for none.
static dd_string recent_document_of(const dd_string folder)
{
	const rt_session* session = &rt_state()->session;
	for (size_t i = 0; i < session->recent_folders.count; ++i)
	{
		if (!same_path(rt_text_list_get(&session->recent_folders, i), folder)) continue;
		return i < session->recent_documents.count ? rt_text_list_get(&session->recent_documents, i)
		                                           : dd_string_make(NULL, 0);
	}
	return dd_string_make(NULL, 0);
}

// C++ remember_file: the file moves to the front of the recent files.
static void remember_file(const dd_string path)
{
	rt_session* session = &rt_state()->session;
	dd_string items[RT_RECENT_FILES];
	size_t n = 0;
	items[n++] = path;
	for (size_t i = 0; i < session->recent_files.count && n < RT_RECENT_FILES; ++i)
	{
		const dd_string item = rt_text_list_get(&session->recent_files, i);
		if (!same_path(item, path)) items[n++] = item;
	}
	(void)replace_list(&session->recent_files, RT_RECENT_FILES, items, n);
}

// The document the Recent/Document setting names: the active one when it has a path on disk. The settings write what is
// here at exit, and an empty value keeps what the store holds (rt_settings_save).
static void set_startup_document(const dd_string path)
{
	(void)rt_text_list_push(&rt_state()->session.startup_document, path);
}

// ---- Documents -------------------------------------------------------------------------------------------------------

static rt_doc* active_doc(void)
{
	return rt_docs_active(&rt_state()->docs);
}

static rt_doc* doc_at(const size_t slot)
{
	return slot < RT_RESIDENT_DOCUMENTS ? rt_state()->docs.slot[slot] : NULL;
}

static bool is_open(const rt_doc* doc)
{
	const rt_docs* docs = &rt_state()->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] == doc) return doc != NULL;
	}
	return false;
}

static bool doc_modified(rt_doc* doc)
{
	return txt_buffer_is_modified(rt_doc_buffer(doc));
}

static bool doc_empty(rt_doc* doc)
{
	const txt_buffer* buffer = rt_doc_buffer(doc);
	return txt_buffer_line_count(buffer) == 1 && txt_buffer_line(buffer, 0).len == 0;
}

// What a document shows as (C++ view_content_for): binary as hex; navigating, Markdown and CSV as they render; editing, the
// text.
static rt_view_content content_for(rt_doc* doc, const bool navigating)
{
	if (doc == NULL) return RT_VIEW_EDIT_TEXT;
	switch (rt_doc_kind(doc))
	{
	case RT_DOC_HEX: return RT_VIEW_HEX;
	case RT_DOC_MARKDOWN: return navigating ? RT_VIEW_MARKDOWN : RT_VIEW_EDIT_TEXT;
	case RT_DOC_CSV: return navigating ? RT_VIEW_CSV : RT_VIEW_EDIT_TEXT;
	case RT_DOC_TEXT: break;
	}
	return RT_VIEW_EDIT_TEXT;
}

// View/SpellCheck: on or off as the setting says, and by the file's name when it says auto (C++ apply_spell_check_mode).
static void apply_spell_mode(rt_doc* doc)
{
	const rt_spell_mode mode = rt_state()->settings.spell_check;
	bool on = rt_doc_spell_checks(rt_doc_path(doc));
	if (mode == RT_SPELL_ENABLED) on = true;
	else if (mode == RT_SPELL_DISABLED) on = false;
	txt_buffer_set_spell_check(rt_doc_buffer(doc), on);
}

// The disk mark of a path (rt_disk.c keeps one per open document, keyed by the path's key; a free mark has key zero).
static rt_disk_mark* mark_of(const dd_string path, const bool create)
{
	if (path.len == 0) return NULL;
	uint64_t key = rt_path_key(path);
	if (key == 0) key = 1;
	rt_disk_state* disk = &rt_state()->disk;
	rt_disk_mark* free_mark = NULL;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (disk->marks[i].key == key) return &disk->marks[i];
		if (disk->marks[i].key == 0 && free_mark == NULL) free_mark = &disk->marks[i];
	}
	if (!create || free_mark == NULL) return NULL;
	free_mark->key = key;
	free_mark->missing = false;
	free_mark->conflict = 0;
	return free_mark;
}

static bool file_gone(const dd_string path)
{
	const rt_disk_mark* mark = mark_of(path, false);
	return mark != NULL && mark->missing;
}

// Only the UI thread touches obsolete. The load strand can finish reading its immutable request.
static void cancel_reads(const dd_string path)
{
	rt_flow_state* f = flow();
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		const flow_load_block* load = (const flow_load_block*)f->loads[i].block;
		if (load != NULL && same_path(path, dd_block_string(&load->head, load->path))) f->obsolete[i] = true;
	}
}

static void release_document(rt_doc* doc)
{
	if (doc == NULL) return;
	const dd_string path = rt_doc_path(doc);
	cancel_reads(path);
	if (flow()->question_doc == doc) flow()->question_doc = NULL;
	if (flow()->save_as_doc == doc) flow()->save_as_doc = NULL;
	rt_disk_mark* mark = mark_of(path, false);
	if (mark != NULL) *mark = (rt_disk_mark){0};
	rt_doc_free(doc);
}

// Whether a path names a place the flow can return to: an open document, or a file on disk (C++ find_item_recursively).
static bool path_known(const dd_string path)
{
	if (path.len == 0) return false;
	if (rt_docs_find(&rt_state()->docs, path) != NULL) return true;
	const flow_file file = file_at(path);
	return file.exists && !file.folder;
}

// A file in a repository git reads: its changes can be shown (C++ shows_changes_of).
static bool in_git_repo(const dd_string path)
{
	rt_repo repo;
	return rt_workspace_repo_of(path, &repo) && repo.git;
}

// Whether a document can be given up to make room: unedited and not the active one (rt_docs_add's rule).
static bool has_clean_victim(const rt_docs* docs)
{
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] != NULL && i != docs->active && !txt_buffer_is_modified(rt_doc_buffer(docs->slot[i])))
			return true;
	}
	return false;
}

// Adds doc to the open set. A full set gives up its least recently used clean document, which is closed here. DD_LIMIT when
// the set is full of edited documents: none may be given up, and the caller says so.
static dd_status add_document(rt_doc* doc)
{
	rt_docs* docs = &rt_state()->docs;
	if (docs->count >= RT_RESIDENT_DOCUMENTS && !has_clean_victim(docs)) return DD_LIMIT;
	release_document(rt_docs_add(docs, doc));
	return DD_OK;
}

// A document of path that has not been read yet: its disk time is the placeholder, and it is made the active document by the
// caller.
static dd_status open_new_document(const dd_string path, rt_doc** out)
{
	rt_doc* doc = NULL;
	dd_status status = rt_doc_new(path, &doc);
	if (status != DD_OK) return status;
	rt_doc_set_disk_time(doc, RT_DISK_TIME_PLACEHOLDER);
	txt_buffer_set_read_only(rt_doc_buffer(doc), true);
	status = add_document(doc);
	if (status != DD_OK)
	{
		rt_doc_free(doc);
		const dd_string text = dd_string_cstr("Too many documents are open and unsaved: save one first.");
		rt_flow_message(text);
		return status;
	}
	*out = doc;
	return DD_OK;
}

// Takes a document out of the open set and frees it. A document shown by Changes gives Changes up with it.
static void forget_document(rt_doc* doc)
{
	rt_app* app = rt_state();
	const bool was_active = rt_docs_active(&app->docs) == doc;
	const bool changes_of_it = same_path(rt_changes_path(), rt_doc_path(doc));
	rt_doc* removed = rt_docs_remove(&app->docs, doc);
	if (removed == NULL) return;
	if (changes_of_it) rt_changes_close();
	release_document(removed);
	if (was_active) set_startup_document(dd_string_make(NULL, 0));
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_DOCUMENT | RT_INVALID_LISTS | RT_INVALID_STATUS);
}

static void close_all_documents(void)
{
	rt_docs* docs = &rt_state()->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] != NULL) forget_document(docs->slot[i]);
	}
}

// C++ set_active_item: the document is the one shown. The places that remember it are told, its view and its message are
// set, and the repository it is in is read again if git has not said what it holds.
static void activate(rt_doc* doc)
{
	rt_app* app = rt_state();
	rt_flow_state* f = &app->flow;
	f->changes_folder = (dd_string){0};
	(void)rt_docs_use(&app->docs, doc);
	apply_spell_mode(doc);
	const dd_string path = rt_doc_path(doc);
	if (f->root.len > 0 && saved_path(path)) remember_root_document(f->root, path);
	if (saved_path(path))
	{
		remember_file(path);
		set_startup_document(path);
		rt_tree_select_path(path);
	}
	else
	{
		set_startup_document(dd_string_make(NULL, 0));
	}
	f->mode.content = content_for(doc, f->navigating);

	// C++ update_info_message: the message bar says what is wrong with the document, else nothing
	if (rt_doc_is_truncated(doc))
		rt_flow_message(dd_string_cstr("File exceeds 2 MB and has been truncated. Read-only."));
	else rt_flow_message(dd_string_make(NULL, 0));

	rt_repo repo;
	if (rt_workspace_repo_of(path, &repo) && repo.git)
	{
		rt_repo_status status;
		const uint32_t index = rt_workspace_repo_index_of(path);
		if (index == RT_WORKSPACE_NO_REPO || !rt_workspace_repo_status((size_t)index, &status) || !status.known)
			(void)rt_workspace_status_repo(repo.path);
	}
	if (app->changes.path.len != 0 && !same_path(rt_changes_path(), path)) rt_changes_close();
	if (rt_explore_shown()) rt_explore_refresh();
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_DOCUMENT | RT_INVALID_LISTS | RT_INVALID_STATUS);
}

// C++ describe_disk_conflict: what the message bar says of a document whose file went or changed underneath it.
static void describe_conflict(const dd_string path, const bool missing)
{
	const dd_string name = rt_path_leaf(path);
	if (missing)
	{
		const dd_string parts[] = {name,
		                           dd_string_cstr(" was deleted on disk; your copy is kept, and Save writes it back.")};
		say(parts, 2);
	}
	else
	{
		const dd_string parts[] = {name, dd_string_cstr(
											 " changed on disk; your edits are kept. Right-click to compare, or to "
											 "reload it.")};
		say(parts, 2);
	}
}

// ---- Reads (RT_JOB_LOAD) ----------------------------------------------------------------------------------------------

static void layout_load(dd_packer* p, const void* draft_value)
{
	const flow_load_draft* in = draft_value;
	const dd_ref head = dd_pack_space(p, sizeof(flow_load_block), _Alignof(flow_load_block));
	const dd_ref path = dd_pack_string(p, in->path);
	flow_load_block* h = dd_packer_at(p, head);
	if (h == NULL) return;
	h->path = path;
	h->line = in->line;
	h->column = in->column;
	h->length = in->length;
	h->generation = in->generation;
	h->flags = in->flags;
	h->revision = in->revision;
}

// The worker's read of one request: the file is read into the flow's scratch, which is restored after it, and the document's
// block is delivered, or null when the read failed.
static void load_work(void* ctx, const rt_ticket ticket)
{
	rt_input* input = ctx;
	rt_app* app = rt_state();
	const flow_load_block* request = (const flow_load_block*)input->block;
	const dd_string path = dd_block_string(input->block, request->path);
	const dd_arena_mark mark = dd_arena_save(&app->flow.scratch);
	const dd_block* result = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = rt_doc_read(path, &app->flow.scratch, &result, &error);
	dd_arena_restore(&app->flow.scratch, mark);
	const dd_block* delivered = status == DD_OK ? result : NULL;
	if (delivered == NULL) rt_block_free(result);
	rt_job_deliver(&app->jobs, ticket, delivered);
}

// Starts a read of path through RT_JOB_LOAD. A request for a document already held by a newer one is superseded there.
static dd_status submit_load(const dd_string path, const flow_target* target, const uint32_t flags, rt_doc* refill)
{
	rt_app* app = rt_state();
	rt_flow_state* f = &app->flow;
	if (f->scratch.chunk_size == 0) dd_arena_init_growable(&f->scratch, rt_alloc(), 64 * 1024);
	uint32_t generation = app->jobs.generation[RT_JOB_LOAD] + 1;
	if (generation == 0) generation = 1;
	const size_t slot = generation % RT_JOB_QUEUE_MAX;
	if (f->loads[slot].block != NULL) return DD_LIMIT;

	const flow_load_draft draft = {
		path,
		target != NULL ? target->line : -1,
		target != NULL ? target->column : -1,
		target != NULL ? target->length : 0,
		generation,
		flags,
		refill != NULL ? txt_buffer_revision(rt_doc_buffer(refill)) : 0,
	};
	const dd_block* block = rt_pack(layout_load, &draft, RT_FLOW_LOAD_MAGIC, RT_FLOW_LOAD_VERSION);
	if (block == NULL) return DD_NO_MEMORY;
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_LOAD);
	f->obsolete[slot] = false;
	rt_input_init(&f->loads[slot], block);
	rt_input_retain(&f->loads[slot]); // ours: released when the result is handled
	const dd_status status = rt_job_run_input(&app->jobs, ticket, &f->loads[slot], load_work, &f->loads[slot]);
	if (status != DD_OK)
	{
		rt_input_release(&f->loads[slot]);
		rt_input_release(&f->loads[slot]);
		return status;
	}
	if (!same_path(f->load_path, path))
	{
		dd_string copy;
		if (copy_text(&f->text, path, &copy) == DD_OK) f->load_path = copy;
	}
	f->load_doc = refill;
	return DD_OK;
}

// There can be more resident documents than load slots. Keep just one verification on the strand so
// interactive opens still fit and successive refreshes coalesce before the next read starts.
static void verify_next(void)
{
	rt_app* app = rt_state();
	rt_flow_state* f = &app->flow;
	if (f->verifying != 0) return;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		const size_t slot = (app->docs.active + i) % RT_RESIDENT_DOCUMENTS;
		rt_doc* doc = app->docs.slot[slot];
		if (doc == NULL) continue;
		const dd_string path = rt_doc_path(doc);
		rt_disk_mark* mark = mark_of(path, false);
		if (mark == NULL || !mark->verify) continue;
		const dd_status status = submit_load(path, NULL, RT_FLOW_LOAD_VERIFY | RT_FLOW_LOAD_RELOAD, doc);
		if (status == DD_LIMIT) return;
		mark->verify = false;
		if (status == DD_OK)
		{
			f->verifying = app->jobs.generation[RT_JOB_LOAD];
			return;
		}
		rt_flow_message(dd_string_cstr("Could not start reading an open file."));
	}
}

// C++ reload_document: the document is read again from its file. An edited one is read only when its edits are discarded.
static dd_status reload_doc(rt_doc* doc, const bool discard)
{
	if (!discard && doc_modified(doc)) return DD_OK;
	uint32_t flags = RT_FLOW_LOAD_RELOAD;
	if (discard) flags |= RT_FLOW_LOAD_DISCARD;
	if (doc_modified(doc)) flags |= RT_FLOW_LOAD_WAS_MODIFIED;
	return submit_load(rt_doc_path(doc), NULL, flags, doc);
}

// Whether a newer request for the same path is in flight: the older result is then stale (C++ load_generation).
static bool superseded(const rt_flow_state* f, const size_t slot, const dd_string path, const uint32_t generation)
{
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		if (i == slot || f->loads[i].block == NULL) continue;
		const flow_load_block* other = (const flow_load_block*)f->loads[i].block;
		if (other->generation > generation && same_path(dd_block_string(f->loads[i].block, other->path), path))
			return true;
	}
	return false;
}

typedef struct flow_reload_delta
{
	rt_range_view lines;
	uint32_t added;
	uint32_t removed;
} flow_reload_delta;

// The counts for the status bar and the runs of new lines for the gutter are from the same diff.
static bool reload_delta(rt_doc* doc, const dd_block* result, dd_arena* scratch, flow_reload_delta* delta)
{
	if (rt_doc_encoding(doc) == RT_ENC_BINARY)
	{
		return false;
	}
	txt_buffer* buffer = rt_doc_buffer(doc);
	size_t doc_len = 0;
	const dd_status measured = txt_buffer_document(buffer, (dd_slice_u8){0}, &doc_len);
	if (measured != DD_OK && measured != DD_TOO_SMALL)
	{
		return false;
	}
	const dd_slice_u8 doc_buf = dd_arena_bytes(scratch, doc_len != 0 ? doc_len : 1);
	if (doc_buf.p == NULL)
	{
		return false;
	}
	if (doc_len != 0 && txt_buffer_document(buffer, doc_buf, &doc_len) != DD_OK)
	{
		return false;
	}
	const dd_string before = dd_string_make(doc_buf.p, doc_len);
	const dd_string after = rt_doc_read_text(result);
	rt_diff_rows rows = {NULL, 0};
	if (rt_diff_side_by_side(scratch, before, after, &rows) != DD_OK)
	{
		return false;
	}
	size_t count = 0;
	int32_t last = -2;
	for (size_t i = 0; i < rows.len; ++i)
	{
		const rt_diff_row row = rows.p[i];
		if (row.kind == RT_DIFF_ADDED || row.kind == RT_DIFF_CHANGED)
		{
			++delta->added;
			if (row.right != last + 1) ++count;
			last = row.right;
		}
		if (row.kind == RT_DIFF_REMOVED || row.kind == RT_DIFF_CHANGED) ++delta->removed;
	}
	if (count != 0)
	{
		rt_line_range* lines = dd_arena_array(scratch, count, sizeof *lines, _Alignof(rt_line_range));
		if (lines == NULL)
		{
			return false;
		}
		size_t n = 0;
		for (size_t i = 0; i < rows.len; ++i)
		{
			const rt_diff_row row = rows.p[i];
			if (row.kind == RT_DIFF_ADDED || row.kind == RT_DIFF_CHANGED)
			{
				if (n != 0 && row.right == lines[n - 1].last + 1) lines[n - 1].last = row.right;
				else lines[n++] = (rt_line_range){row.right, row.right};
			}
		}
		delta->lines = (rt_range_view){lines, n};
	}
	return true;
}

// The reveal a read answers with: the selection of the document's line, once it is the active one (C++ open_path_and_select).
static void reveal_loaded(rt_doc* doc, const flow_target* target)
{
	if (target == NULL || target->line < 0) return;
	if (rt_docs_active(&rt_state()->docs) != doc || doc_empty(doc)) return;
	txt_buffer* buffer = rt_doc_buffer(doc);
	const size_t count = txt_buffer_line_count(buffer);
	const size_t row = (size_t)target->line < count ? (size_t)target->line : count - 1;
	const dd_string text = txt_buffer_line(buffer, row);
	const int32_t length = (int32_t)text.len;
	int32_t start = clamp_i32(target->column, 0, length);
	int32_t finish = start + clamp_i32(target->length, 0, length - start);
	if (start < length && txt_utf8_is_continuation(text.p[start])) start = (int32_t)txt_utf8_prev(text, (size_t)start);
	if (finish < length && txt_utf8_is_continuation(text.p[finish]))
		finish = (int32_t)txt_utf8_prev(text, (size_t)finish);
	const txt_selection selection = {{start, (int32_t)row}, {finish, (int32_t)row}};
	txt_buffer_select(buffer, selection);
	rt_docview_reveal((int32_t)row);
}

// A read's result fills its document: for a reload, the message the bar shows; for an open, the document made active and the
// place revealed (C++ load_doc's completion and reload_document's).
static void fill_loaded(rt_doc* doc, const dd_string path, const dd_block* result, const bool reload,
                        const bool discard, const flow_target* target)
{
	rt_app* app = rt_state();
	flow_reload_delta delta = {0};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 64 * 1024);
	const bool counted = reload && !discard && reload_delta(doc, result, &scratch, &delta);
	const dd_status filled = rt_doc_fill(doc, result);
	if (filled == DD_OK && counted && rt_doc_encoding(doc) != RT_ENC_BINARY)
	{
		const dd_status status = rt_doc_set_reloaded_ranges(doc, delta.lines);
		if (status != DD_OK)
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("reload changed lines"), dd_status_name(status));
	}
	dd_arena_free(&scratch);
	if (filled != DD_OK)
	{
		rt_flow_message(dd_string_cstr("Could not load the document into memory."));
		return;
	}
	rt_disk_mark* mark = mark_of(path, true);
	if (mark != NULL)
	{
		mark->conflict = 0;
		mark->content_conflict = false;
		if (reload) mark->missing = false;
	}
	rt_search_note_changed();
	apply_spell_mode(doc);
	const bool active = rt_docs_active(&app->docs) == doc;
	if (reload)
	{
		if (active)
		{
			app->flow.mode.content = content_for(doc, app->flow.navigating);
			const dd_string name = rt_path_leaf(path);
			if (counted && delta.added + delta.removed > 0)
			{
				char counts[64];
				(void)snprintf(counts, sizeof counts, " (+%u / -%u lines).", delta.added, delta.removed);
				const dd_string parts[] = {name, dd_string_cstr(" changed on disk and was read again"),
				                           dd_string_cstr(counts)};
				say(parts, 3);
			}
			else
			{
				const dd_string parts[] = {name, dd_string_cstr(" changed on disk and was read again.")};
				say(parts, 2);
			}
		}
	}
	else if (active && app->flow.changes_folder.len == 0)
	{
		activate(doc);
		reveal_loaded(doc, target);
	}
	if (rt_changes_shown() && !app->changes.automatic && same_path(rt_changes_path(), path)) (void)rt_changes_refresh();
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_DOCUMENT | RT_INVALID_LISTS | RT_INVALID_STATUS);
}

void rt_flow_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_flow_state* f = &app->flow;
	const size_t slot = ticket.generation % RT_JOB_QUEUE_MAX;
	rt_input* input = &f->loads[slot];
	if (input->block == NULL)
	{
		rt_block_free(result);
		return;
	}
	const flow_load_block* request = (const flow_load_block*)input->block;
	const dd_string path = dd_block_string(input->block, request->path);
	const flow_target target = {request->line, request->column, request->length};
	const bool reload = (request->flags & RT_FLOW_LOAD_RELOAD) != 0;
	const bool discard = (request->flags & RT_FLOW_LOAD_DISCARD) != 0;
	const bool was_modified = (request->flags & RT_FLOW_LOAD_WAS_MODIFIED) != 0;
	rt_doc* doc = NULL;
	const bool verify = (request->flags & RT_FLOW_LOAD_VERIFY) != 0;
	if (!f->obsolete[slot] && !file_gone(path) && !superseded(f, slot, path, ticket.generation))
		doc = rt_docs_find(&app->docs, path);
	if (doc != NULL && verify && result != NULL)
	{
		rt_disk_mark* mark = mark_of(path, false);
		const bool same = rt_doc_confirm_unchanged(doc, result);
		if (mark != NULL)
		{
			mark->content_conflict = !same && doc_modified(doc);
			if (same) mark->conflict = 0;
		}
		if (doc_modified(doc))
		{
			if (!same && doc == active_doc()) describe_conflict(path, false);
			doc = NULL;
		}
		else if (same) doc = NULL;
	}
	// C++: an edit made while the read ran keeps the edits, and the read is dropped
	if (doc != NULL && !was_modified && doc_modified(doc)) doc = NULL;
	// A discard was confirmed for the edits the read was asked about: edits made since are not thrown away
	if (doc != NULL && discard && txt_buffer_revision(rt_doc_buffer(doc)) != request->revision)
	{
		const dd_string parts[] = {dd_string_cstr("Reload dropped: "), rt_path_leaf(path),
		                           dd_string_cstr(" was edited while it was read again, so its edits are kept.")};
		say(parts, 3);
		rt_flow_invalidate(RT_INVALID_STATUS);
		doc = NULL;
	}
	if (doc != NULL && result == NULL)
	{
		// The read failed: the document keeps its text, and the user is told why it was not read again
		const dd_string parts[] = {dd_string_cstr("Could not read "), rt_path_leaf(path),
		                           dd_string_cstr(" from disk; the document was not changed.")};
		say(parts, 3);
		rt_flow_invalidate(RT_INVALID_STATUS);
	}
	else if (doc != NULL) fill_loaded(doc, path, result, reload, discard, &target);
	rt_block_free(result);
	rt_input_release(input);
	if (verify && f->verifying == ticket.generation) f->verifying = 0;
	verify_next();
	if (verify && f->verifying == 0) (void)rt_cparse_request();
}

void rt_flow_free(void)
{
	rt_flow_state* f = flow();
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		if (!rt_input_is_free(&f->loads[i])) rt_input_release(&f->loads[i]);
	}
	dd_arena_free(&f->text);
	dd_arena_free(&f->root_text);
	dd_arena_free(&f->scratch);
	f->history_count = 0;
	f->history_at = 0;
	f->changes_folder = (dd_string){0};
	f->root = (dd_string){0};
	f->load_path = (dd_string){0};
	f->load_doc = NULL;
	f->verifying = 0;
	f->pending_folder = (dd_string){0};
	f->pending = RT_AFTER_NONE;
	f->question_doc = NULL;
	f->question_path = (dd_string){0};
	f->save_as_doc = NULL;
}

// C++ load_doc: makes the document of path the active one. A document whose file changed, or was never read, is read again
// through RT_JOB_LOAD, and target (when given) is revealed once it is read.
static dd_status load_doc(const dd_string path, const flow_target* target)
{
	rt_app* app = rt_state();
	rt_doc* doc = rt_docs_find(&app->docs, path);
	bool load = true;
	bool was_modified = false;
	if (doc != NULL)
	{
		was_modified = doc_modified(doc);
		const uint64_t disk = rt_doc_disk_time(doc);
		const flow_file file = file_at(path);
		rt_disk_mark* mark = mark_of(path, true);
		if (disk > 1 && file.missing)
		{
			// Its file went: the document is all there is of it, kept until it is saved again
			load = false;
			if (mark != NULL && !mark->missing)
			{
				mark->missing = true;
				rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_LISTS);
			}
		}
		else
		{
			if (mark != NULL && mark->missing)
			{
				mark->missing = false;
				rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_LISTS);
			}
			const bool changed = disk > 1 && file.exists && disk_time_of(file.modified) != disk;
			if (!changed)
			{
				load = disk == RT_DISK_TIME_PLACEHOLDER && !was_modified;
			}
			else if (was_modified)
			{
				// Edits are never thrown away for what is on disk: they are kept, and the message bar says so
				load = false;
				if (mark != NULL) mark->conflict = disk_time_of(file.modified);
			}
		}
	}
	else
	{
		const dd_status status = open_new_document(path, &doc);
		if (status != DD_OK) return status;
	}

	activate(doc);
	const rt_disk_mark* shown = mark_of(path, false);
	if (shown != NULL && (shown->missing || shown->conflict != 0 || shown->content_conflict))
		describe_conflict(path, shown->missing);
	if (!load)
	{
		reveal_loaded(doc, target);
		return DD_OK;
	}
	return submit_load(path, target, was_modified ? (uint32_t)RT_FLOW_LOAD_WAS_MODIFIED : 0u, NULL);
}

// ---- Opening ---------------------------------------------------------------------------------------------------------

// C++ open_location: the place is recorded, the editor takes the keyboard, and the file opens at the line and column.
static dd_status open_location(const dd_string path, const int32_t line, const int32_t column, const int32_t length)
{
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string target_path;
	dd_status status = normalise(path, &tmp, &target_path);
	if (status == DD_OK && rt_docs_find(&rt_state()->docs, target_path) == NULL)
	{
		const flow_file file = file_at(target_path);
		if (!file.exists)
		{
			const dd_string parts[] = {dd_string_cstr("'"), target_path, dd_string_cstr("' was not found.")};
			say(parts, 3);
			status = DD_NOT_FOUND;
		}
	}
	if (status == DD_OK)
	{
		if (rt_state()->timeline.shown) rt_history_show(false);
		rt_flow_record();
		rt_flow_set_focus(RT_FOCUS_TEXT);
		if (line >= 0)
		{
			const flow_target target = {line, column > 0 ? column : 0, length > 0 ? length : 0};
			status = load_doc(target_path, &target);
		}
		else
		{
			status = load_doc(target_path, NULL);
		}
	}
	dd_arena_free(&tmp);
	return status;
}

dd_status rt_flow_open_path(const dd_string path, const int32_t line, const int32_t column)
{
	return open_location(path, line, column, 0);
}

dd_status rt_flow_open_range(const dd_string path, const int32_t line, const int32_t column, const int32_t length)
{
	return open_location(path, line, column, length);
}

// C++ set_root: a folder that is not the workspace's yet clears the history, restarts the review and forgets the git and
// workspace state of the old one. The folder is scanned and remembered.
dd_status rt_flow_set_root(const dd_string folder)
{
	rt_flow_state* f = flow();
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string next = dd_string_make(NULL, 0);
	dd_status status = folder.len > 0 ? normalise(folder, &tmp, &next) : DD_OK;
	if (status == DD_OK)
	{
		const bool same = f->root.len > 0 && same_path(f->root, next);
		if (!same)
		{
			dd_arena fresh;
			dd_arena_init_growable(&fresh, rt_alloc(), FLOW_ARENA_CHUNK);
			dd_string copy = dd_string_make(NULL, 0);
			if (next.len > 0) status = copy_text(&fresh, next, &copy);
			if (status == DD_OK)
			{
				f->history_count = 0;
				f->history_at = 0;
				rt_git_reset();
				rt_workspace_reset();
				dd_arena_free(&f->root_text);
				f->root_text = fresh;
				f->root = copy;
				f->changes_folder = (dd_string){0};
				rt_review_reset_workspace();
				rt_history_reset_workspace();
				rt_explore_reset_workspace();
				rt_tree_free();
				rt_sidebar_clear_filter();
			}
			else
			{
				dd_arena_free(&fresh);
			}
		}
		if (status == DD_OK)
		{
			status = rt_disk_set_root(f->root);
			if (f->root.len > 0)
			{
				remember_root_folder(f->root, dd_string_make(NULL, 0));
				(void)rt_text_list_push(&rt_state()->session.startup_folder, f->root);
			}
			(void)rt_projects_detect();
			rt_explore_refresh();
			rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_DOCUMENT | RT_INVALID_LISTS | RT_INVALID_STATUS);
		}
	}
	dd_arena_free(&tmp);
	return status;
}

dd_string rt_flow_root(void)
{
	return flow()->root;
}

// C++ open_root_folder, after the save question: the open documents are closed, the folder becomes the workspace, and its
// last document opens.
static dd_status open_folder_now(const dd_string folder)
{
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string last = dd_string_make(NULL, 0);
	dd_status status = copy_text(&tmp, recent_document_of(folder), &last);
	if (status == DD_OK)
	{
		close_all_documents();
		status = rt_flow_set_root(folder);
		if (status == DD_OK && last.len > 0 && file_at(last).exists) (void)load_doc(last, NULL);
	}
	dd_arena_free(&tmp);
	return status;
}

dd_status rt_flow_open_folder(const dd_string folder)
{
	rt_flow_state* f = flow();
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string next = dd_string_make(NULL, 0);
	dd_status status = normalise(folder, &tmp, &next);
	if (status == DD_OK && !file_at(next).folder) status = DD_NOT_FOUND;
	if (status != DD_OK)
	{
		const dd_string parts[] = {dd_string_cstr("'"), folder, dd_string_cstr("' is not a folder.")};
		say(parts, 3);
		dd_arena_free(&tmp);
		return status;
	}
	if (same_path(f->root, next))
	{
		remember_root_folder(next, dd_string_make(NULL, 0));
		const dd_string parts[] = {next, dd_string_cstr(" is open.")};
		say(parts, 2);
		dd_arena_free(&tmp);
		return DD_OK;
	}

	// C++ open_root_folder asks about the modified documents before anything changes
	status = copy_text(&f->text, next, &f->pending_folder);
	if (status == DD_OK && rt_flow_request_save(RT_AFTER_OPEN_FOLDER))
	{
		dd_arena_free(&tmp);
		return DD_OK;
	}
	f->pending_folder = dd_string_make(NULL, 0);
	if (status == DD_OK) status = open_folder_now(next);
	dd_arena_free(&tmp);
	return status;
}

// ---- Startup ---------------------------------------------------------------------------------------------------------

static dd_string workspace_for_file(const dd_string path)
{
	const dd_string parent = rt_path_parent(path);
	for (dd_string folder = parent; folder.len != 0;)
	{
		if (rt_workspace_is_repository(folder))
		{
			return folder;
		}
		const dd_string up = rt_path_parent(folder);
		if (up.len >= folder.len)
		{
			break;
		}
		folder = up;
	}
	return parent;
}

dd_status rt_flow_start(const dd_string argument, const bool agent)
{
	rt_app* app = rt_state();
	rt_flow_state* f = &app->flow;
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string given = dd_string_make(NULL, 0);
	if (argument.len > 0 && normalise(argument, &tmp, &given) != DD_OK) given = dd_string_make(NULL, 0);
	const flow_file given_file = file_at(given);
	const bool folder_given = given_file.folder;
	const bool file_given = given.len > 0 && given_file.exists && !given_file.folder;

	dd_string root = dd_string_make(NULL, 0);
	dd_status status = DD_OK;
	const dd_string startup = rt_text_list_get(&app->session.startup_folder, 0);
	const bool has_startup = !agent && startup.len > 0 && file_at(startup).folder;
	if (folder_given)
	{
		root = given;
	}
	else if (file_given && !(has_startup && rt_path_contains(startup, given)))
	{
		root = workspace_for_file(given);
	}
	else if (has_startup)
	{
		root = startup;
	}
	else
	{
		status = current_folder(&tmp, &root);
	}

	dd_string last = dd_string_make(NULL, 0);
	dd_string startup_document = dd_string_make(NULL, 0);
	if (status == DD_OK && folder_given && !agent) status = copy_text(&tmp, recent_document_of(root), &last);
	if (status == DD_OK && !folder_given && !agent)
		status = copy_text(&tmp, rt_text_list_get(&app->session.startup_document, 0), &startup_document);

	if (status == DD_OK) status = rt_flow_set_root(root);
	if (status == DD_OK)
	{
		if (folder_given)
		{
			if (last.len > 0 && file_at(last).exists) (void)load_doc(last, NULL);
		}
		else if (file_given)
		{
			(void)load_doc(given, NULL);
		}
		else if (startup_document.len > 0 && file_at(startup_document).exists)
		{
			(void)load_doc(startup_document, NULL);
		}
	}
	rt_flow_set_focus(RT_FOCUS_TEXT);
	f->started = true;
	dd_arena_free(&tmp);
	return status;
}

// ---- Saving ----------------------------------------------------------------------------------------------------------

// Writes doc to path (C++ save_to_file): the document has that path once the write succeeds.
static dd_status write_document(rt_doc* doc, const dd_string path, const uint64_t expected, dd_error* error)
{
	const rt_doc* owner = rt_docs_find(&rt_state()->docs, path);
	if (owner != NULL && owner != doc)
		return dd_fail(error, DD_EXISTS, dd_string_cstr("Another open document owns that path."));
	const dd_string previous = rt_doc_path(doc);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_DOC_WRITE_CHUNK);
	const dd_status status = rt_doc_save(doc, path, expected, &scratch, error);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		cancel_reads(previous);
		if (!same_path(previous, path))
		{
			rt_disk_mark* old = mark_of(previous, false);
			if (old != NULL) *old = (rt_disk_mark){0};
		}
		rt_disk_mark* mark = mark_of(path, true);
		if (mark != NULL) *mark = (rt_disk_mark){.key = mark->key};
	}
	return status;
}

// Saves doc to path and tells the places that show it (C++ save_active_doc after its checks).
static dd_status do_save(rt_doc* doc, const dd_string path, const bool save_as, const uint64_t expected)
{
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string target = dd_string_make(NULL, 0);
	dd_status status = copy_text(&tmp, path, &target);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (status == DD_OK) status = write_document(doc, target, expected, &error);
	if (status != DD_OK)
	{
		const dd_string parts[] = {dd_string_cstr("Could not save "), target, dd_string_cstr(": "),
		                           dd_string_cstr(error.text)};
		say(parts, 4);
		dd_arena_free(&tmp);
		return status;
	}
	if (rt_docs_active(&rt_state()->docs) == doc) set_startup_document(target);
	rt_repo repo;
	if (rt_workspace_repo_of(target, &repo)) (void)rt_workspace_status_repo(repo.path);
	if (save_as)
	{
		// The new file joins the listing, and the rebuild of the indexes that follows it.
		rt_app* app = rt_state();
		if (rt_job_running(&app->jobs, RT_JOB_DISK)) app->disk.list_again = true;
		else (void)rt_disk_list();
	}
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_LISTS | RT_INVALID_DOCUMENT);
	dd_arena_free(&tmp);
	return DD_OK;
}

static void on_overwrite_answer(void* ctx, const rt_answer answer);
static void on_discard_answer(void* ctx, const rt_answer answer);
static void on_save_answer(void* ctx, const rt_answer answer);

// C++ confirm_overwrite_external_changes: a save over a file changed on disk since it was read asks first.
static dd_status ask_overwrite(rt_doc* doc, const dd_string path, const uint64_t expected)
{
	if (rt_main_question_open()) return DD_LIMIT;
	rt_flow_state* f = flow();
	dd_string copy = dd_string_make(NULL, 0);
	if (copy_text(&f->text, path, &copy) != DD_OK) return DD_NO_MEMORY;
	f->question_path = copy;
	f->question_fingerprint = expected;
	f->question_doc = doc;
	const dd_string text = dd_string_cstr("The target file already exists or has changed on disk. Overwrite it?");
	if (!rt_main_ask(text, RT_ASK_YES_NO, on_overwrite_answer, NULL))
	{
		f->question_doc = NULL;
		return DD_LIMIT;
	}
	return DD_ACCESS_DENIED; // the save waits for the answer
}

static void on_overwrite_answer(void* ctx, const rt_answer answer)
{
	(void)ctx;
	rt_flow_state* f = flow();
	rt_doc* doc = f->question_doc;
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string path = dd_string_make(NULL, 0);
	const dd_status copied = copy_text(&tmp, f->question_path, &path);
	f->question_doc = NULL;
	if (copied == DD_OK && answer == RT_ANSWER_YES && doc != NULL && is_open(doc))
		(void)do_save(doc, path, !same_path(path, rt_doc_path(doc)), f->question_fingerprint);
	dd_arena_free(&tmp);
}

static dd_status check_target(rt_doc* doc, const dd_string path, uint64_t* expected)
{
	if (txt_buffer_is_read_only(rt_doc_buffer(doc)) || rt_doc_disk_time(doc) == RT_DISK_TIME_PLACEHOLDER)
	{
		rt_flow_message(dd_string_cstr("Cannot save a loading or read-only document."));
		return DD_ACCESS_DENIED;
	}
	const rt_doc* owner = rt_docs_find(&rt_state()->docs, path);
	if (owner != NULL && owner != doc)
	{
		rt_flow_message(dd_string_cstr("That file is already open in another document."));
		return DD_EXISTS;
	}
	const flow_file file = file_at(path);
	if (!file.exists) return DD_OK; // the final rename never replaces an intervening create
	dd_error error = {0};
	const dd_status status = rt_doc_disk_fingerprint(path, expected, &error);
	if (status != DD_OK)
	{
		rt_flow_message(dd_string_cstr(error.text));
		return status;
	}
	const rt_disk_mark* mark = mark_of(path, false);
	if (!same_path(path, rt_doc_path(doc)) || rt_doc_saved_fingerprint(doc) != *expected ||
	    (mark != NULL && mark->content_conflict) || disk_time_of(file.modified) != rt_doc_disk_time(doc))
		return DD_CHANGED;
	return DD_OK;
}

// A save over a changed file is asked about first.
static dd_status save_active_doc(rt_doc* doc, const dd_string path, const bool save_as)
{
	uint64_t expected = 0;
	const dd_status status = check_target(doc, path, &expected);
	if (status == DD_CHANGED && expected != 0) return ask_overwrite(doc, path, expected);
	if (status != DD_OK) return status;
	return do_save(doc, path, save_as, expected);
}

static dd_status save_all_documents(void)
{
	rt_docs* docs = &rt_state()->docs;
	rt_doc* pending[RT_RESIDENT_DOCUMENTS];
	uint64_t targets[RT_RESIDENT_DOCUMENTS] = {0};
	size_t count = 0;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = docs->slot[i];
		if (doc == NULL || !doc_modified(doc)) continue;
		if (!saved_path(rt_doc_path(doc)) || check_target(doc, rt_doc_path(doc), &targets[count]) != DD_OK)
		{
			rt_flow_message(dd_string_cstr("Save All stopped. Review the file or save it individually."));
			return DD_ACCESS_DENIED;
		}
		pending[count++] = doc;
	}

	bool success = true;
	for (size_t i = 0; i < count; ++i)
	{
		rt_doc* doc = pending[i];
		dd_error error;
		memset(&error, 0, sizeof error);
		const dd_status status = write_document(doc, rt_doc_path(doc), targets[i], &error);
		if (status != DD_OK)
		{
			success = false;
			break;
		}
	}
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_LISTS | RT_INVALID_DOCUMENT);
	(void)rt_workspace_status();
	if (!success)
	{
		rt_flow_message(dd_string_cstr("Could not save one or more files."));
		return DD_IO;
	}
	return DD_OK;
}

dd_status rt_flow_save_all(void)
{
	return save_all_documents();
}

bool rt_flow_any_modified(void)
{
	const rt_docs* docs = &rt_state()->docs;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (docs->slot[i] != NULL && txt_buffer_is_modified(rt_doc_buffer(docs->slot[i]))) return true;
	}
	return false;
}

dd_status rt_flow_save_active(const dd_string path)
{
	rt_doc* doc = active_doc();
	if (doc == NULL) return DD_NOT_FOUND;
	if (txt_buffer_is_read_only(rt_doc_buffer(doc)))
	{
		rt_flow_message(dd_string_cstr("Cannot save a loading or read-only document."));
		return DD_ACCESS_DENIED;
	}
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string target = rt_doc_path(doc);
	dd_status status = DD_OK;
	if (path.len > 0) status = normalise(path, &tmp, &target);
	if (status == DD_OK && !saved_path(target))
	{
		// An untitled document is saved as its name is asked for (C++ on_save_as)
		dd_arena_free(&tmp);
		rt_flow_show_save_as();
		return DD_OK;
	}
	if (status == DD_OK) status = save_active_doc(doc, target, !same_path(target, rt_doc_path(doc)));
	dd_arena_free(&tmp);
	return status;
}

// The refusals a save to path would meet, checked before an edit so that a save as that cannot be written changes nothing: the
// active document is saved and not loading, no other open document holds path, path is not a folder, and its folder is there.
// A file changed on disk is not refused here, since its save asks first.
dd_status rt_flow_save_preflight(const dd_string path)
{
	rt_doc* doc = active_doc();
	if (doc == NULL) return DD_NOT_FOUND;
	if (txt_buffer_is_read_only(rt_doc_buffer(doc)) || rt_doc_disk_time(doc) == RT_DISK_TIME_PLACEHOLDER)
		return DD_ACCESS_DENIED;
	if (!saved_path(path)) return DD_INVALID_ARGUMENT;
	const rt_doc* owner = rt_docs_find(&rt_state()->docs, path);
	if (owner != NULL && owner != doc) return DD_EXISTS;
	if (file_at(path).folder) return DD_IS_DIRECTORY;
	if (!file_at(rt_path_parent(path)).folder) return DD_NOT_FOUND;
	return DD_OK;
}

// ---- The save question -----------------------------------------------------------------------------------------------

static void on_save_answer(void* ctx, const rt_answer answer)
{
	(void)ctx;
	rt_flow_answer_save(answer);
}

bool rt_flow_request_save(const rt_after after)
{
	if (!rt_flow_any_modified()) return false;
	rt_flow_state* f = flow();
	rt_docs* docs = &rt_state()->docs;

	// The modified documents' names, in path order, as C++ collect_modified_names lists them in the tree
	rt_doc* modified[RT_RESIDENT_DOCUMENTS];
	size_t count = 0;
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = docs->slot[i];
		if (doc == NULL || !doc_modified(doc)) continue;
		size_t at = count;
		while (at > 0 && rt_path_compare(rt_doc_path(modified[at - 1]), rt_doc_path(doc)) > 0)
		{
			modified[at] = modified[at - 1];
			--at;
		}
		modified[at] = doc;
		++count;
	}

	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string* parts = dd_arena_array(&tmp, 1 + 5 * count, sizeof *parts, _Alignof(dd_string));
	dd_string text = dd_string_make(NULL, 0);
	dd_status status = parts != NULL ? DD_OK : DD_NO_MEMORY;
	if (status == DD_OK)
	{
		parts[0] = dd_string_cstr("Save changes to the following files?\n\n");
		for (size_t i = 0; i < count; ++i)
		{
			parts[1 + 5 * i] = dd_string_cstr("  ");
			parts[2 + 5 * i] = dd_string_cstr("\xE2\x80\xA2");
			parts[3 + 5 * i] = dd_string_cstr(" ");
			parts[4 + 5 * i] = rt_path_leaf(rt_doc_path(modified[i]));
			parts[5 + 5 * i] = dd_string_cstr("\n");
		}
		status = join_parts(&tmp, parts, 1 + 5 * count, &text);
	}
	if (status != DD_OK)
	{
		dd_arena_free(&tmp);
		return true;
	}
	f->pending = after;
	const bool shown = rt_main_ask(text, RT_ASK_YES_NO_CANCEL, on_save_answer, NULL);
	dd_arena_free(&tmp);
	if (!shown)
	{
		// A question nothing could show is a cancel: nothing goes on
		f->pending = RT_AFTER_NONE;
		f->pending_folder = dd_string_make(NULL, 0);
	}
	return true;
}

rt_after rt_flow_pending(void)
{
	return flow()->pending;
}

dd_string rt_flow_pending_folder(void)
{
	return flow()->pending_folder;
}

void rt_flow_run_after(const rt_after after)
{
	rt_flow_state* f = flow();
	switch (after)
	{
	case RT_AFTER_CLOSE:
		rt_main_prepare_close();
		(void)pf_window_close(RT_WINDOW_MAIN);
		break;
	case RT_AFTER_OPEN_FOLDER:
	{
		if (f->pending_folder.len == 0) break;
		dd_arena tmp;
		dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
		dd_string folder = dd_string_make(NULL, 0);
		const dd_status status = copy_text(&tmp, f->pending_folder, &folder);
		f->pending_folder = dd_string_make(NULL, 0);
		if (status == DD_OK) (void)open_folder_now(folder);
		dd_arena_free(&tmp);
		break;
	}
	case RT_AFTER_NONE: break;
	}
}

void rt_flow_answer_save(const rt_answer answer)
{
	rt_flow_state* f = flow();
	const rt_after after = f->pending;
	f->pending = RT_AFTER_NONE;
	bool go_on = false;
	if (answer == RT_ANSWER_YES) go_on = save_all_documents() == DD_OK;
	else if (answer == RT_ANSWER_NO) go_on = true;
	if (go_on)
	{
		rt_flow_run_after(after);
	}
	else if (after == RT_AFTER_OPEN_FOLDER)
	{
		f->pending_folder = dd_string_make(NULL, 0);
	}
}

// ---- Closing and reloading -------------------------------------------------------------------------------------------

dd_status rt_flow_close(const size_t slot)
{
	rt_doc* doc = doc_at(slot);
	if (doc == NULL) return DD_NOT_FOUND;
	if (doc_modified(doc)) return DD_ACCESS_DENIED; // its edits are the save question's to answer first
	forget_document(doc);
	return DD_OK;
}

void rt_flow_activate(const size_t slot)
{
	rt_doc* doc = doc_at(slot);
	if (doc != NULL) activate(doc);
}

static void on_discard_answer(void* ctx, const rt_answer answer)
{
	(void)ctx;
	rt_flow_state* f = flow();
	rt_doc* doc = f->question_doc;
	f->question_doc = NULL;
	if (answer != RT_ANSWER_YES || doc == NULL || !is_open(doc)) return;
	// C++ reload_from_disk: what there was to compare goes with the edits
	if (rt_changes_shown() && rt_state()->changes.against_disk && same_path(rt_changes_path(), rt_doc_path(doc)))
		rt_changes_close();
	(void)reload_doc(doc, true);
}

// C++ reload_from_disk's question: the edits are thrown away when the user says yes.
static dd_status ask_discard(rt_doc* doc)
{
	if (rt_main_question_open()) return DD_LIMIT;
	rt_flow_state* f = flow();
	const dd_string name = rt_path_leaf(rt_doc_path(doc));
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	const dd_string parts[] = {dd_string_cstr("Throw away your edits to "), name,
	                           dd_string_cstr(" and read it again from disk?")};
	dd_string text;
	dd_status status = join_parts(&tmp, parts, 3, &text);
	if (status == DD_OK)
	{
		f->question_doc = doc;
		if (!rt_main_ask(text, RT_ASK_YES_NO, on_discard_answer, NULL))
		{
			f->question_doc = NULL;
			status = DD_LIMIT;
		}
		else
		{
			status = DD_ACCESS_DENIED; // the reload waits for the answer
		}
	}
	dd_arena_free(&tmp);
	return status;
}

dd_status rt_flow_reload(const size_t slot)
{
	rt_doc* doc = doc_at(slot);
	if (doc == NULL) return DD_NOT_FOUND;
	if (doc_modified(doc)) return ask_discard(doc);
	return reload_doc(doc, false);
}

dd_status rt_flow_reload_active(void)
{
	rt_doc* doc = active_doc();
	if (doc == NULL) return DD_NOT_FOUND;
	// C++ reload_from_disk: only a document read from a file that is there can be read again
	const dd_string path = rt_doc_path(doc);
	if (rt_doc_disk_time(doc) <= 1 || !saved_path(path)) return DD_INVALID_ARGUMENT;
	if (file_gone(path))
	{
		describe_conflict(path, true);
		return DD_NOT_FOUND;
	}
	if (doc_modified(doc)) return ask_discard(doc);
	if (rt_changes_shown() && rt_state()->changes.against_disk && same_path(rt_changes_path(), path))
		rt_changes_close();
	return reload_doc(doc, true);
}

// ---- New and generated documents, and the file dialogs ----------------------------------------------------------------

// The name a new document takes is free when no open document holds it and no file or folder is there.
static bool name_is_free(const dd_string path)
{
	return rt_docs_find(&rt_state()->docs, path) == NULL && !file_at(path).exists;
}

// The path a new document takes: requested when it is free, else "name-2", "name-3" and so on beside it (C++
// make_unique_child_path), copied into arena. DD_LIMIT when none of the first 9999 alternatives is free.
static dd_status unique_path(const dd_string requested, dd_arena* arena, dd_string* out)
{
	if (name_is_free(requested))
	{
		*out = requested;
		return DD_OK;
	}
	const dd_string folder = rt_path_parent(requested);
	const dd_string leaf = rt_path_leaf(requested);
	const dd_string extension = rt_path_extension(leaf);
	const dd_string stem = dd_string_make(leaf.p, leaf.len - extension.len);
	for (int suffix = 2; suffix <= 10000; ++suffix)
	{
		char number[16];
		(void)snprintf(number, sizeof number, "-%d", suffix);
		const dd_string parts[] = {stem, dd_string_cstr(number), extension};
		dd_string name;
		dd_status status = join_parts(arena, parts, 3, &name);
		if (status != DD_OK) return status;
		dd_string candidate;
		status = rt_path_join(arena, folder, name, &candidate);
		if (status != DD_OK) return status;
		if (name_is_free(candidate))
		{
			*out = candidate;
			return DD_OK;
		}
	}
	return DD_LIMIT;
}

// C++ on_new: an untitled "new-file.md" beside the document shown, unsaved until it is written.
dd_status rt_flow_new_document(void)
{
	rt_flow_state* f = flow();
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string folder = dd_string_make(NULL, 0);
	dd_status status = save_folder_of(&tmp, &folder);
	dd_string requested = dd_string_make(NULL, 0);
	if (status == DD_OK) status = rt_path_join(&tmp, folder, dd_string_cstr("new-file.md"), &requested);
	dd_string path = dd_string_make(NULL, 0);
	if (status == DD_OK) status = unique_path(requested, &tmp, &path);
	if (status == DD_LIMIT) rt_flow_message(dd_string_cstr("No free name is left for a new file beside this one."));
	rt_doc* doc = NULL;
	if (status == DD_OK) status = rt_doc_new(path, &doc);
	if (status == DD_OK)
	{
		// A new file is made to be written in: it is edited from the start, so closing it asks
		txt_buffer_set_modified(rt_doc_buffer(doc), true);
		status = add_document(doc);
		if (status != DD_OK)
		{
			rt_doc_free(doc);
			rt_flow_message(dd_string_cstr("Too many documents are open and unsaved: save one first."));
		}
		else
		{
			if (f->navigating) rt_flow_set_navigating(false);
			activate(doc);
		}
	}
	dd_arena_free(&tmp);
	return status;
}

dd_status rt_flow_show_generated(const dd_string content)
{
	rt_doc* doc = rt_docs_find(&rt_state()->docs, (dd_string){0});
	if (doc != NULL)
	{
		if (!txt_buffer_is_read_only(rt_doc_buffer(doc))) return DD_EXISTS;
		activate(doc);
		return DD_OK;
	}
	dd_status status = rt_doc_new((dd_string){0}, &doc);
	if (status == DD_OK) status = txt_buffer_set_text(rt_doc_buffer(doc), content);
	if (status == DD_OK)
	{
		txt_buffer_set_read_only(rt_doc_buffer(doc), true);
		status = add_document(doc);
		if (status == DD_OK) activate(doc);
	}
	if (status != DD_OK) rt_doc_free(doc);
	return status;
}

void rt_flow_show_open_file(void)
{
	ui_view* title = rt_ui_title_view();
	if (!ui_view_shown(title)) return;
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = (uint32_t)PF_DIALOG_OPEN;
	dialog.window = RT_WINDOW_MAIN;
	dialog.view = title;
	dialog.token = RT_POST_OPEN_FILE;
	dialog.generation = title->generation;
	(void)pf_file_dialog_show(&dialog);
}

void rt_flow_show_open_folder(void)
{
	ui_view* title = rt_ui_title_view();
	if (!ui_view_shown(title)) return;
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string folder = flow()->root;
	if (folder.len == 0) (void)current_folder(&tmp, &folder);
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = (uint32_t)PF_DIALOG_FOLDER;
	dialog.window = RT_WINDOW_MAIN;
	dialog.view = title;
	dialog.token = RT_POST_OPEN_FOLDER;
	dialog.generation = title->generation;
	dialog.folder = folder;
	(void)pf_file_dialog_show(&dialog);
	dd_arena_free(&tmp);
}

void rt_flow_show_save_as(void)
{
	rt_doc* doc = active_doc();
	ui_view* title = rt_ui_title_view();
	if (doc == NULL || txt_buffer_is_read_only(rt_doc_buffer(doc)) || !ui_view_shown(title) ||
	    flow()->save_as_doc != NULL)
		return;
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string folder = dd_string_make(NULL, 0);
	dd_string name = dd_string_make(NULL, 0);
	dd_status status = save_folder_of(&tmp, &folder);
	if (status == DD_OK && rt_doc_path(doc).len > 0) name = rt_path_leaf(rt_doc_path(doc));
	const pf_file_filter filter = {DD_STR("All files"), DD_STR("*.*")};
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = (uint32_t)PF_DIALOG_SAVE;
	dialog.flags = PF_DIALOG_OVERWRITE_PROMPT;
	dialog.window = RT_WINDOW_MAIN;
	dialog.view = title;
	dialog.token = RT_POST_SAVE_AS;
	dialog.generation = title->generation;
	dialog.title = dd_string_cstr("Save As");
	dialog.folder = folder;
	dialog.name = name;
	dialog.filters.p = &filter;
	dialog.filters.len = 1;
	flow()->save_as_doc = doc;
	if (pf_file_dialog_show(&dialog) != DD_OK)
	{
		flow()->save_as_doc = NULL;
		rt_flow_message(dd_string_cstr("Could not show Save As."));
	}
	dd_arena_free(&tmp);
}

// The file dialogs' answers. A cancelled dialog or empty selection changes nothing.
void rt_flow_dialog_done(const rt_post token, const pf_paths_block* block)
{
	rt_doc* save_as = flow()->save_as_doc;
	if (token == RT_POST_SAVE_AS) flow()->save_as_doc = NULL;
	if (block == NULL || (block->flags & PF_PATHS_CANCELLED) != 0 || pf_paths_count(block) == 0) return;
	const dd_string chosen = pf_paths_at(block, 0);
	if (chosen.len == 0) return;
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string path = dd_string_make(NULL, 0);
	if (normalise(chosen, &tmp, &path) == DD_OK)
	{
		switch (token)
		{
		case RT_POST_OPEN_FILE: (void)load_doc(path, NULL); break;
		case RT_POST_OPEN_FOLDER: (void)rt_flow_open_folder(path); break;
		case RT_POST_SAVE_AS:
		{
			if (is_open(save_as)) (void)save_active_doc(save_as, path, true);
			break;
		}
		case RT_POST_SYNC:
		case RT_POST_JOB_DONE: break;
		}
	}
	dd_arena_free(&tmp);
}

// ---- Places: Back and Forward ----------------------------------------------------------------------------------------

// The place on screen (C++ current_location): the Explore view's state, or the document's, with its line and column, the
// sidebar's tab and the changes shown. False when there is none.
static bool current_place(rt_visited* out)
{
	rt_app* app = rt_state();
	memset(out, 0, sizeof *out);
	out->line = -1;
	out->column = -1;
	out->finding = -1;
	out->panel = (int32_t)app->sidebar.tab;
	if (rt_explore_shown())
	{
		out->explore = true;
		out->lens = (uint8_t)app->explore.lens;
		out->color = (uint8_t)app->explore.color;
		out->dep_scope = (uint8_t)app->explore.dep_scope;
		out->changes_as_map = rt_explore_view_changes_as_map();
		out->zoom_folder = rt_explore_view_zoom_folder();
		if (app->explore.lens == RT_LENS_DEPENDENCIES && app->explore.dep_scope == RT_DEP_ACTIVE_FILE)
		{
			out->focus_file = rt_explore_focus_path();
		}
		return true;
	}
	if (app->flow.changes_folder.len != 0)
	{
		out->folder = true;
		out->path = app->flow.changes_folder;
		return true;
	}
	const bool changes = rt_changes_shown() && !rt_state()->changes.automatic && rt_changes_path().len > 0;
	rt_doc* doc = active_doc();
	const dd_string path = changes ? rt_changes_path() : (doc != NULL ? rt_doc_path(doc) : dd_string_make(NULL, 0));
	if (path.len == 0) return false;
	out->path = path;
	if (changes)
	{
		out->changes = true;
		out->line = 0;
	}
	else if (doc != NULL)
	{
		const txt_location cursor = txt_buffer_cursor(rt_doc_buffer(doc));
		out->line = cursor.y;
		out->column = cursor.x;
	}
	return true;
}

// Copies a place's text into the flow's arena, so the place outlives the document's own text.
static dd_status store_place(const rt_visited* source, rt_visited* out)
{
	rt_flow_state* f = flow();
	*out = *source;
	dd_status status = copy_text(&f->text, source->path, &out->path);
	if (status == DD_OK) status = copy_text(&f->text, source->focus_file, &out->focus_file);
	if (status == DD_OK) status = copy_text(&f->text, source->zoom_folder, &out->zoom_folder);
	return status;
}

// C++ record_location's test for one place: the same document and line, or the same Explore place.
static bool same_visit(const rt_visited* last, const rt_visited* here)
{
	if (last->explore || here->explore)
	{
		const bool same_focus = (last->focus_file.len == 0 && here->focus_file.len == 0) ||
		                        same_path(last->focus_file, here->focus_file);
		return last->explore == here->explore && last->lens == here->lens && last->color == here->color &&
		       last->dep_scope == here->dep_scope && last->changes_as_map == here->changes_as_map && same_focus &&
		       rt_path_compare(last->zoom_folder, here->zoom_folder) == 0 && last->panel == here->panel;
	}
	return same_path(last->path, here->path) && last->changes == here->changes && last->line == here->line &&
	       last->panel == here->panel;
}

// Copies the live paths into a fresh arena and frees the old one, re-pointing every view into it. An arena that refuses a copy
// leaves everything as it was.
static void compact_text(void)
{
	rt_flow_state* f = flow();
	enum
	{
		MOVED_MAX = 3 * RT_HISTORY_ENTRIES + 4
	};
	dd_string moved[MOVED_MAX];
	dd_arena fresh;
	dd_arena_init_growable(&fresh, rt_alloc(), FLOW_ARENA_CHUNK);
	size_t n = 0;
	dd_status status = DD_OK;
	for (size_t i = 0; status == DD_OK && i < f->history_count; ++i)
	{
		status = copy_text(&fresh, f->history[i].path, &moved[n++]);
		if (status == DD_OK) status = copy_text(&fresh, f->history[i].focus_file, &moved[n++]);
		if (status == DD_OK) status = copy_text(&fresh, f->history[i].zoom_folder, &moved[n++]);
	}
	if (status == DD_OK) status = copy_text(&fresh, f->load_path, &moved[n++]);
	if (status == DD_OK) status = copy_text(&fresh, f->pending_folder, &moved[n++]);
	if (status == DD_OK) status = copy_text(&fresh, f->question_path, &moved[n++]);
	if (status == DD_OK) status = copy_text(&fresh, f->changes_folder, &moved[n++]);
	if (status != DD_OK)
	{
		dd_arena_free(&fresh);
		return;
	}
	size_t k = 0;
	for (size_t i = 0; i < f->history_count; ++i)
	{
		f->history[i].path = moved[k++];
		f->history[i].focus_file = moved[k++];
		f->history[i].zoom_folder = moved[k++];
	}
	f->load_path = moved[k++];
	f->pending_folder = moved[k++];
	f->question_path = moved[k++];
	f->changes_folder = moved[k++];
	dd_arena_free(&f->text);
	f->text = fresh;
}

// Takes the Back entry at the top of the stack out: the Forward entries move down over its slot.
static void remove_back_top(rt_flow_state* f)
{
	memmove(&f->history[f->history_at - 1], &f->history[f->history_at],
	        (f->history_count - f->history_at) * sizeof f->history[0]);
	f->history_count -= 1;
	f->history_at -= 1;
}

// Takes the Forward entry at the top of the stack out: the later Forward entries move down over its slot.
static void remove_forward_top(rt_flow_state* f)
{
	memmove(&f->history[f->history_at], &f->history[f->history_at + 1],
	        (f->history_count - f->history_at - 1) * sizeof f->history[0]);
	f->history_count -= 1;
}

static void show_folder(dd_string path)
{
	rt_flow_state* f = flow();
	dd_string copy;
	if (copy_text(&f->text, path, &copy) != DD_OK)
	{
		rt_flow_message(dd_string_cstr("Could not open the folder's changes."));
		return;
	}
	if (rt_state()->timeline.shown) rt_history_show(false);
	if (rt_explore_shown()) rt_explore_show(false);
	rt_changes_close();
	f->changes_folder = copy;
	rt_flow_set_focus(RT_FOCUS_LIST);
	rt_flow_invalidate(RT_INVALID_TITLE);
}

void rt_flow_show_folder(dd_string path)
{
	if (path.len == 0 || same_path(flow()->changes_folder, path)) return;
	rt_flow_record();
	show_folder(path);
}

// C++ go_to_location: the sidebar as the place had it, the Explore view or the document at the line, or its changes.
static void go_to_place(const rt_visited* place)
{
	rt_app* app = rt_state();
	if (!place->explore && !place->folder && !path_known(place->path)) return;
	if (place->panel != (int32_t)app->sidebar.tab) rt_sidebar_select((rt_sidebar_tab)place->panel);
	app->flow.mode.search = place->panel == (int32_t)RT_TAB_SEARCH;
	if (place->folder)
	{
		show_folder(place->path);
		rt_tree_select_path(place->path);
		return;
	}
	if (place->explore)
	{
		const bool was = rt_explore_shown();
		if (rt_explore_set_focus(place->focus_file) != DD_OK)
		{
			rt_flow_message(dd_string_cstr("Could not restore the Explore dependency focus."));
		}
		rt_explore_set_lens((rt_explore_lens)place->lens);
		rt_explore_set_color((rt_explore_color)place->color);
		rt_explore_set_dep_scope((rt_explore_dep_scope)place->dep_scope);
		rt_explore_view_set_changes_as_map(place->changes_as_map);
		rt_explore_view_zoom_to_folder(place->zoom_folder);
		if (was) rt_explore_refresh();
		else rt_explore_show(true);
		return;
	}
	rt_explore_show(false);
	if (place->changes && in_git_repo(place->path))
	{
		(void)load_doc(place->path, NULL);
		(void)rt_changes_show(place->path, false);
		return;
	}
	rt_changes_close();
	rt_flow_set_focus(RT_FOCUS_TEXT);
	const flow_target target = {place->line, place->column, 0};
	(void)load_doc(place->path, &target);
}

static bool can_return_to(const rt_visited* place)
{
	if (place->explore) return flow()->root.len > 0;
	if (place->folder) return flow()->navigating && rt_path_contains(flow()->root, place->path);
	return path_known(place->path);
}

void rt_flow_record(void)
{
	rt_flow_state* f = flow();
	rt_visited here;
	compact_text();
	if (!current_place(&here)) return;
	rt_visited stored;
	if (store_place(&here, &stored) != DD_OK) return;
	// Remembered twice without going anywhere between is one place (C++ record_location)
	if (f->history_at > 0 && same_visit(&f->history[f->history_at - 1], &stored))
	{
		f->history[f->history_at - 1] = stored;
	}
	else
	{
		if (f->history_at == RT_HISTORY_ENTRIES)
		{
			memmove(&f->history[0], &f->history[1], (RT_HISTORY_ENTRIES - 1) * sizeof f->history[0]);
			f->history_at -= 1;
		}
		f->history[f->history_at] = stored;
		f->history_at += 1;
	}
	// A new place drops what was ahead of it
	f->history_count = f->history_at;
}

bool rt_flow_back(void)
{
	rt_flow_state* f = flow();
	compact_text();
	while (f->history_at > 0 && !can_return_to(&f->history[f->history_at - 1])) remove_back_top(f);
	if (f->history_at == 0)
	{
		rt_flow_message(dd_string_cstr("Nowhere to go back to."));
		return false;
	}
	rt_visited here;
	const bool has_here = current_place(&here);
	rt_visited stored = {0};
	const bool keep = has_here && store_place(&here, &stored) == DD_OK;
	const rt_visited entry = f->history[f->history_at - 1];
	// The place on screen goes ahead of the Forward entries, in the slot the entry leaves
	if (keep)
	{
		f->history[f->history_at - 1] = stored;
		f->history_at -= 1;
	}
	else
	{
		remove_back_top(f);
	}
	go_to_place(&entry);
	return true;
}

bool rt_flow_forward(void)
{
	rt_flow_state* f = flow();
	compact_text();
	while (f->history_at < f->history_count && !can_return_to(&f->history[f->history_at])) remove_forward_top(f);
	if (f->history_at == f->history_count)
	{
		rt_flow_message(dd_string_cstr("Nowhere to go forward to."));
		return false;
	}
	rt_visited here;
	const bool has_here = current_place(&here);
	rt_visited stored = {0};
	const bool keep = has_here && store_place(&here, &stored) == DD_OK;
	const rt_visited entry = f->history[f->history_at];
	if (keep)
	{
		f->history[f->history_at] = stored;
		f->history_at += 1;
	}
	else
	{
		remove_forward_top(f);
	}
	go_to_place(&entry);
	return true;
}

// C++ can_go_back and can_go_forward: whether a stack has an entry.
bool rt_flow_can_back(void)
{
	return flow()->history_at > 0;
}

bool rt_flow_can_forward(void)
{
	return flow()->history_count > flow()->history_at;
}

// ---- Navigate, focus, search and the window ----------------------------------------------------------------------------

// C++ set_navigating: Navigate or Edit, with the document's view as it reads in that mode and the message for it.
void rt_flow_set_navigating(const bool on)
{
	rt_flow_state* f = flow();
	rt_state()->settings.navigate = on;
	f->navigating = on;
	if (!on && rt_changes_shown())
	{
		if (rt_state()->changes.automatic) rt_changes_sync_document();
		else rt_changes_close();
	}
	if (!on && f->changes_folder.len != 0)
	{
		f->changes_folder = (dd_string){0};
		rt_flow_invalidate(RT_INVALID_TITLE);
	}
	rt_doc* doc = active_doc();
	if (doc != NULL) f->mode.content = content_for(doc, on);
	dd_string text;
	if (!on) text = dd_string_cstr("Editing: Navigate makes the names links again.");
	else if (f->mode.content == RT_VIEW_MARKDOWN)
		text = dd_string_cstr("Navigating: the Markdown reads as it renders and its links open; Edit shows its text.");
	else if (f->mode.content == RT_VIEW_CSV)
		text = dd_string_cstr("Navigating: select whole CSV records. Edit shows and changes the source.");
	else text = dd_string_cstr("Navigating: a name that leads somewhere is a link to click; Edit changes the text.");
	rt_flow_message(text);
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
}

void rt_flow_set_search(const bool on)
{
	flow()->mode.search = on;
	rt_flow_invalidate(RT_INVALID_LISTS | RT_INVALID_DOCUMENT);
}

// C++ set_full_screen: the window's full screen is a toggle, so it is asked for only when it is not so already.
void rt_flow_set_full_screen(const bool full)
{
	rt_flow_state* f = flow();
	if (f->full_screen == full) return;
	f->full_screen = full;
	pf_window_info info;
	memset(&info, 0, sizeof info);
	if (pf_window_get(RT_WINDOW_MAIN, &info) == DD_OK && info.fullscreen != full)
		(void)pf_window_command(RT_WINDOW_MAIN, PF_CMD_FULLSCREEN);
	rt_flow_invalidate(RT_INVALID_STATUS);
}

// C++ set_focus: the document pane holds the changes while they show, and Explore holds the keyboard while it shows.
void rt_flow_set_focus(const rt_view_focus focus)
{
	rt_flow_state* f = flow();
	rt_view_focus v = focus;
	const bool changes = rt_changes_shown();
	if (v == RT_FOCUS_TEXT && changes) v = RT_FOCUS_DIFF;
	else if (v == RT_FOCUS_DIFF && !changes) v = RT_FOCUS_TEXT;
	const bool explore = rt_explore_shown();
	if (explore && v != RT_FOCUS_ADDRESS) v = RT_FOCUS_EXPLORE;
	else if (v == RT_FOCUS_EXPLORE && !explore) v = RT_FOCUS_TEXT;
	f->focus = v;
	f->last_focus = v;
	rt_state()->docview.focus_text = v == RT_FOCUS_TEXT;
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_LISTS | RT_INVALID_STATUS);
}

void rt_flow_refresh_focused(void)
{
	rt_app* app = rt_state();
	rt_disk_refresh();
	rt_history_refresh();
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = app->docs.slot[i];
		if (doc == NULL || rt_doc_disk_time(doc) == 0) continue;
		const dd_string path = rt_doc_path(doc);
		rt_disk_mark* mark = mark_of(path, true);
		if (mark == NULL) continue;
		const flow_file file = file_at(path);
		if (file.missing && doc != active_doc() && !doc_modified(doc))
		{
			(void)rt_flow_close(i);
			continue;
		}
		if (!file.missing && !file.exists)
		{
			rt_flow_message(dd_string_cstr("Could not check an open file. Its contents were kept."));
			continue;
		}
		cancel_reads(path);
		mark->missing = file.missing;
		mark->verify = !file.missing;
		if (file.missing && doc == active_doc()) describe_conflict(path, true);
	}
	verify_next();
	if (app->flow.verifying == 0) (void)rt_cparse_request();
	(void)rt_changes_refresh();
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_DOCUMENT | RT_INVALID_LISTS | RT_INVALID_STATUS);
}

void rt_flow_message(const dd_string text)
{
	rt_chrome_set_message(text);
	rt_flow_invalidate(RT_INVALID_STATUS);
}

// C++ update_title: the document's name (with " (deleted)" when its file is gone), the workspace's name and the application's,
// joined with " - ".
void rt_flow_update_title(void)
{
	rt_flow_state* f = flow();
	rt_doc* doc = active_doc();
	dd_arena tmp;
	dd_arena_init_growable(&tmp, rt_alloc(), FLOW_ARENA_CHUNK);
	dd_string name = dd_string_make(NULL, 0);
	if (doc != NULL)
	{
		name = rt_path_leaf(rt_doc_path(doc));
		if (name.len == 0 && txt_buffer_is_read_only(rt_doc_buffer(doc))) name = dd_string_cstr("About");
		else if (name.len > 0 && file_gone(rt_doc_path(doc)))
		{
			const dd_string parts[] = {name, dd_string_cstr(" (deleted)")};
			dd_string named;
			if (join_parts(&tmp, parts, 2, &named) == DD_OK) name = named;
		}
	}
	const dd_string folder = f->root.len > 0 ? rt_path_leaf(f->root) : dd_string_make(NULL, 0);
	const dd_string separator = dd_string_cstr(" - ");
	dd_string parts[5];
	size_t n = 0;
	if (name.len > 0)
	{
		parts[n++] = name;
		parts[n++] = separator;
	}
	if (folder.len > 0)
	{
		parts[n++] = folder;
		parts[n++] = separator;
	}
	parts[n++] = dd_string_cstr("Rethinkify");
	dd_string title;
	if (join_parts(&tmp, parts, n, &title) == DD_OK) (void)pf_window_set_title(RT_WINDOW_MAIN, title);
	dd_arena_free(&tmp);
}

void rt_flow_invalidate(const uint32_t bits)
{
	rt_flow_state* f = flow();
	f->invalid |= bits;
	if ((bits & RT_INVALID_TITLE) != 0) rt_flow_update_title();
	rt_ui_request_sync();
}

// ---- Zoom ------------------------------------------------------------------------------------------------------------

static int32_t* font_size(const rt_zoom_target target)
{
	rt_settings* settings = &rt_state()->settings;
	return target == RT_ZOOM_LIST ? &settings->list_size : &settings->text_size;
}

static int32_t font_default(const rt_zoom_target target)
{
	return target == RT_ZOOM_LIST ? RT_FONT_LIST_DEFAULT : RT_FONT_TEXT_DEFAULT;
}

int32_t rt_flow_zoom_percent(const rt_zoom_target target)
{
	const int32_t usual = font_default(target);
	return (*font_size(target) * 100 + usual / 2) / usual;
}

// C++ on_zoom: the size moves by steps of RT_FONT_STEP points, kept within RT_FONT_MIN and RT_FONT_MAX.
void rt_flow_zoom_step(const rt_zoom_target target, const int32_t delta_steps)
{
	int32_t* size = font_size(target);
	*size = clamp_i32(*size + delta_steps * RT_FONT_STEP, RT_FONT_MIN, RT_FONT_MAX);
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_LISTS);
}

bool rt_flow_zoom_can(const rt_zoom_target target, const int32_t delta_steps)
{
	const int32_t size = *font_size(target);
	if (delta_steps < 0) return size > RT_FONT_MIN;
	if (delta_steps > 0) return size < RT_FONT_MAX;
	return false;
}

void rt_flow_zoom_reset(const rt_zoom_target target)
{
	*font_size(target) = font_default(target);
	rt_flow_invalidate(RT_INVALID_DOCUMENT | RT_INVALID_LISTS);
}
