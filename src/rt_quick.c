// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP3. Quick open's providers, ported from quick_open.cpp. A query is answered at once on the UI thread: each provider
// builds its rows in the scratch arena, ranks them as the C++ does, and the answer is packed into one block.

#include "rt_quick.h"

#include "rt_app.h"
#include "rt_cmd.h"
#include "rt_cparse.h"
#include "rt_flow.h"
#include "rt_index.h"
#include "rt_menu.h"
#include "rt_path.h"
#include "rt_settings.h"
#include "rt_util.h"
#include "rt_workspace.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/fuzzy.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/wildcard.h"

#include <string.h>

enum
{
	RQCT_MAGIC = 0x54435152, // "RQCT": the catalog
	RQAN_MAGIC = 0x4e415152, // "RQAN": an answer
	RQ_VERSION = 1,
	RQ_COMMAND_ROWS = 128, // the commands the palette lists at most (the table holds 76)
	RQ_CONTEXT = 60,       // the columns a '/' row shows before its match (find_provider)
	RQ_SNIPPET = 200,      // the bytes a '/' row shows
	RQ_SYMBOL_ROWS = 100,  // the workspace symbols listed (max_symbol_results)
	RQ_MATCHES = 1000,     // the matches of a '/' search (max_matches)
};

// ---- The catalog -----------------------------------------------------------------------------------------------------

typedef struct rt_cat_head
{
	dd_block header;
	dd_ref root;
	dd_span files;
	uint32_t file_count;
	uint32_t pad;
} rt_cat_head;

// One file the workspace holds: relative in the host's separators, name where its last part starts, its repository (or -1),
// and for a README or AGENTS at a repository's root, that repository's name (the ranking boost of rank_files).
typedef struct rt_cat_file
{
	dd_ref relative;
	dd_ref repo_name;
	uint32_t name;
	int32_t repository;
	uint32_t repository_document;
	uint32_t pad;
} rt_cat_file;

typedef struct rt_cat_draft
{
	const dd_block* listing;
	const rt_workspace_file* entries;
	size_t entry_count;
	dd_string root;
	dd_arena* scratch;
} rt_cat_draft;

static bool entry_is_file(const rt_workspace_file* entry)
{
	return (entry->flags & RT_WORKSPACE_ENTRY_FOLDER) == 0;
}

static size_t file_entry_count(const rt_cat_draft* d)
{
	size_t count = 0;
	for (size_t i = 0; i < d->entry_count; ++i)
		if (entry_is_file(&d->entries[i])) ++count;
	return count;
}

// relative, in the host's separators, joined to root, in arena. The result is valid until the arena is restored.
static dd_status absolute_of(dd_arena* arena, dd_string root, dd_string relative, dd_string* out)
{
	const uint8_t sep = rt_path_separator();
	uint8_t* native = (uint8_t*)dd_arena_alloc_uninit(arena, relative.len != 0 ? relative.len : 1, 1);
	if (native == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < relative.len; ++i) native[i] = rt_path_is_separator(relative.p[i]) ? sep : relative.p[i];
	return rt_path_join(arena, root, ld_string_make(native, relative.len), out);
}

static bool readme_or_agents(dd_string name)
{
	return txt_icmp(name, dd_string_cstr("README.md")) == 0 || txt_icmp(name, dd_string_cstr("AGENTS.md")) == 0;
}

// The repository a README or AGENTS sits at the root of, when it does. Both passes of the layout decide the same way, so
// the block has the same size in each.
static bool repository_document_of(const rt_cat_draft* d, dd_string relative, dd_string name, dd_string* repo_name)
{
	*repo_name = (dd_string){0};
	if (!readme_or_agents(name)) return false;
	const dd_arena_mark mark = dd_arena_save(d->scratch);
	dd_string abs = {0};
	bool top = false;
	if (absolute_of(d->scratch, d->root, relative, &abs) == DD_OK)
	{
		rt_repo repo;
		if (rt_workspace_repo_of(abs, &repo) && rt_path_compare(repo.path, rt_path_parent(abs)) == 0)
		{
			top = true;
			*repo_name = repo.name;
		}
	}
	dd_arena_restore(d->scratch, mark);
	return top;
}

static void layout_catalog(dd_packer* p, const void* draft)
{
	const rt_cat_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(rt_cat_head), 8);
	const dd_ref root = dd_pack_string(p, d->root);
	const size_t count = file_entry_count(d);
	const dd_span files = dd_pack_array(p, count, sizeof(rt_cat_file), _Alignof(rt_cat_file));
	rt_cat_file* out = dd_packer_records(p, files);
	const uint8_t sep = rt_path_separator();
	size_t k = 0;
	for (size_t i = 0; i < d->entry_count; ++i)
	{
		const rt_workspace_file* e = &d->entries[i];
		if (!entry_is_file(e)) continue;
		const dd_string relative = dd_block_string(d->listing, e->path);
		const dd_string name = dd_block_string(d->listing, e->name);
		// With the zero byte after it that dd_block_string looks for, which the ref does not count
		const dd_ref text = dd_pack_string(p, relative);
		dd_string repo_name = {0};
		const bool document = repository_document_of(d, relative, name, &repo_name);
		const dd_ref repo_ref = document ? dd_pack_string(p, repo_name) : (dd_ref){0, 0};
		if (out != NULL)
		{
			uint8_t* dst = dd_packer_at(p, text);
			if (dst != NULL)
				for (size_t c = 0; c < relative.len; ++c)
					if (rt_path_is_separator(dst[c])) dst[c] = sep;
			rt_cat_file* f = &out[k];
			f->relative = text;
			f->repo_name = repo_ref;
			f->name = name.len <= relative.len ? (uint32_t)(relative.len - name.len) : 0;
			f->repository = e->repo == RT_WORKSPACE_NO_REPO ? -1 : (int32_t)e->repo;
			f->repository_document = document ? 1u : 0u;
		}
		++k;
	}
	rt_cat_head* h = dd_packer_at(p, head);
	if (h != NULL)
	{
		h->root = root;
		h->files = files;
		h->file_count = (uint32_t)count;
	}
}

static const rt_cat_file* catalog_files(const dd_block* catalog, size_t* count)
{
	if (catalog == NULL)
	{
		*count = 0;
		return NULL;
	}
	const rt_cat_head* head = (const rt_cat_head*)catalog;
	return dd_block_array(catalog, head->files, sizeof(rt_cat_file), _Alignof(rt_cat_file), count);
}

dd_status rt_quick_catalog_refresh(void)
{
	rt_quick_state* q = &rt_state()->quick;
	if (q->scratch.chunk_size == 0)
	{
		dd_arena_init_growable(&q->scratch, rt_alloc(), 0);
	}
	const dd_block* listing = rt_workspace_files();
	const uint32_t version = rt_workspace_files_version();
	if (q->cataloged && q->listing_version == version) return DD_OK;
	const dd_block* catalog = NULL;
	if (listing != NULL)
	{
		size_t count = 0;
		const rt_workspace_file* entries = rt_workspace_files_in(listing, &count);
		const rt_cat_draft draft = {
			.listing = listing,
			.entries = entries,
			.entry_count = count,
			.root = rt_flow_root(),
			.scratch = &q->scratch,
		};
		catalog = rt_pack(layout_catalog, &draft, RQCT_MAGIC, RQ_VERSION);
		if (catalog == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	rt_block_free(q->catalog);
	q->catalog = catalog;
	q->listing_version = version;
	q->cataloged = true;
	return DD_OK;
}

// ---- Rows ------------------------------------------------------------------------------------------------------------

// A row as a query builds it. Its texts are views into the scratch arena, the state's blocks, or the document's lines.
typedef struct rt_draft
{
	dd_string label;
	dd_string description;
	dd_string right;
	dd_string path;
	dd_string section;
	dd_string edit_text;
	const rt_quick_span* spans;
	uint32_t span_count;
	uint32_t kind;
	uint32_t target;
	int32_t line;
	int32_t column;
	int32_t length;
	int32_t score;
	uint32_t icon;
	uint32_t accept_on_enter;
} rt_draft;

typedef struct rt_build
{
	dd_arena* arena;
	rt_draft* rows;
	size_t count;
	size_t cap;
	dd_string message;
	int32_t selected;
} rt_build;

typedef struct rt_answer_head
{
	dd_block header;
	dd_span rows;
	dd_ref message;
	uint32_t row_count;
	uint32_t query;
	int32_t selected;
	uint32_t pad;
} rt_answer_head;

typedef struct rt_answer_draft
{
	const rt_draft* rows;
	size_t count;
	dd_string message;
	uint32_t query;
	int32_t selected;
} rt_answer_draft;

// A new row at the end, zeroed, or null when the answer is full.
static rt_draft* add_row(rt_build* b)
{
	if (b->count >= b->cap) return NULL;
	rt_draft* row = &b->rows[b->count++];
	memset(row, 0, sizeof *row);
	return row;
}

static dd_string own(dd_arena* arena, dd_string text)
{
	if (text.len == 0) return (dd_string){0};
	return dd_arena_string(arena, text);
}

static void prepare_fuzzy(dd_string text, dd_arena* arena, txt_fuzzy_query* out)
{
	memset(out, 0, sizeof *out);
	const size_t size = txt_fuzzy_query_size(text);
	if (size == 0 || size == SIZE_MAX) return;
	uint8_t* storage = dd_arena_alloc_uninit(arena, size, 8);
	if (storage == NULL) return;
	(void)txt_fuzzy_prepare(text, dd_slice_u8_make(storage, size), out);
}

// The parts joined, in arena.
static dd_string joined(dd_arena* arena, const dd_string* parts, size_t count)
{
	size_t total = 0;
	for (size_t i = 0; i < count; ++i) total += parts[i].len;
	if (total == 0) return (dd_string){0};
	uint8_t* p = (uint8_t*)dd_arena_alloc_uninit(arena, total, 1);
	if (p == NULL) return (dd_string){0};
	size_t at = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (parts[i].len != 0) memcpy(p + at, parts[i].p, parts[i].len);
		at += parts[i].len;
	}
	return ld_string_make(p, total);
}

static dd_string number_text(dd_arena* arena, int64_t value)
{
	uint8_t digits[TXT_NUMBER_INTEGER_TEXT_MAX];
	const dd_slice_u8 out = {digits, sizeof digits};
	dd_string text = {0};
	if (txt_number_int64_text(value, out, &text) != DD_OK) return (dd_string){0};
	return own(arena, text);
}

static dd_string sub(dd_string text, size_t from)
{
	return ld_string_sub(text, from, text.len - from);
}

// The index of the first byte of a path's last part: a file's name starts there, and its folder ends before it.
static size_t name_offset(dd_string relative)
{
	for (size_t i = relative.len; i > 0; --i)
		if (rt_path_is_separator(relative.p[i - 1])) return i;
	return 0;
}

// The path as the box shows it: from the root where it is inside it, else whole.
static dd_string relative_of(dd_string root, dd_string path)
{
	if (root.len == 0 || !rt_path_contains(root, path)) return path;
	size_t start = root.len;
	while (start < path.len && rt_path_is_separator(path.p[start])) ++start;
	return sub(path, start);
}

// 0 when nothing exists at path, 1 for a file, 2 for a folder.
static int32_t path_kind_of(dd_string path)
{
	sys_file_info info;
	dd_error error;
	memset(&info, 0, sizeof info);
	memset(&error, 0, sizeof error);
	if (sys_path_info(path, &info, &error) != DD_OK) return 0;
	return info.kind == SYS_KIND_DIRECTORY ? 2 : 1;
}

// The rows' order (sort_completions): score, then the shorter text, then the shorter description, then the words in order.
static bool row_before(const rt_draft* a, const rt_draft* b)
{
	if (a->score != b->score) return a->score > b->score;
	if (a->label.len != b->label.len) return a->label.len < b->label.len;
	if (a->description.len != b->description.len) return a->description.len < b->description.len;
	const int32_t labels = txt_icmp(a->label, b->label);
	if (labels != 0) return labels < 0;
	return txt_icmp(a->description, b->description) < 0;
}

// An insertion sort of the rows from `first`, which keeps equal rows in order.
static void sort_rows(rt_draft* rows, size_t count)
{
	for (size_t i = 1; i < count; ++i)
	{
		const rt_draft item = rows[i];
		size_t at = i;
		while (at > 0 && row_before(&item, &rows[at - 1]))
		{
			rows[at] = rows[at - 1];
			--at;
		}
		rows[at] = item;
	}
}

static int32_t score_of(const txt_fuzzy_query* query, dd_string label, dd_string description, dd_arena* arena)
{
	int32_t score = 0;
	(void)txt_fuzzy_score_item(query, label, description, rt_path_separator(), arena, &score, NULL);
	return score;
}

// The label's matched runs of a row that is shown, copied into arena as rt_quick_span records.
static void add_label_spans(rt_draft* row, const txt_fuzzy_query* query, dd_string label, dd_string description,
                            dd_arena* arena)
{
	if (label.len == 0)
	{
		return;
	}
	rt_quick_span* out = (rt_quick_span*)dd_arena_alloc_uninit(arena, label.len * sizeof(rt_quick_span),
	                                                           _Alignof(rt_quick_span));
	if (out == NULL)
	{
		return;
	}
	_Static_assert(sizeof(rt_quick_span) == sizeof(txt_fuzzy_span), "a quick span is a fuzzy span");
	txt_fuzzy_item_spans spans;
	memset(&spans, 0, sizeof spans);
	spans.label.p = (txt_fuzzy_span*)out;
	spans.label.len = label.len;
	int32_t score = 0;
	if (txt_fuzzy_score_item(query, label, description, rt_path_separator(), arena, &score, &spans) != DD_OK)
	{
		return;
	}
	if (spans.label_count == 0)
	{
		return;
	}
	for (size_t i = 0; i < spans.label_count; ++i)
	{
		const txt_fuzzy_span span = spans.label.p[i];
		out[i].offset = span.offset;
		out[i].length = span.length;
	}
	row->spans = out;
	row->span_count = (uint32_t)spans.label_count;
}

static rt_doc* active_doc(void)
{
	return rt_docs_active(&rt_state()->docs);
}

static dd_string active_path(void)
{
	rt_doc* doc = active_doc();
	return doc != NULL ? rt_doc_path(doc) : (dd_string){0};
}

// A keys text for a table command, in arena: what the menu row shows beside it.
static dd_string keys_of(dd_arena* arena, uint32_t index)
{
	size_t count = 0;
	const ui_command* table = rt_cmd_table(&count);
	if (index >= count) return (dd_string){0};
	uint8_t storage[128];
	const dd_slice_u8 out = {storage, sizeof storage};
	return own(arena, ui_command_keys_text(&table[index], out));
}

// ---- Ranking the files -----------------------------------------------------------------------------------------------

typedef struct rt_file_hit
{
	uint32_t index;
	int32_t score;
} rt_file_hit;

// The files' order (rank_files): score, then the shorter path, then the path in order.
static bool hit_before(const rt_file_hit* a, const rt_file_hit* b, const rt_quick_state* q, const rt_cat_file* files)
{
	if (a->score != b->score) return a->score > b->score;
	const dd_string ra = dd_block_string(q->catalog, files[a->index].relative);
	const dd_string rb = dd_block_string(q->catalog, files[b->index].relative);
	if (ra.len != rb.len) return ra.len < rb.len;
	return txt_icmp(ra, rb) < 0;
}

// A catalog file's name and the folder it is in, which is empty at the root.
static void cat_split(dd_string relative, const rt_cat_file* f, dd_string* label, dd_string* description)
{
	const size_t at = f->name <= relative.len ? f->name : 0;
	*label = sub(relative, at);
	*description = at > 0 ? ld_string_sub(relative, 0, at - 1) : (dd_string){0};
}

// The score of one catalog file: its name and folder, and a repository's README or AGENTS for a query naming it.
static int32_t file_score(const rt_quick_state* q, const txt_fuzzy_query* query, const rt_cat_file* f, dd_arena* arena)
{
	const dd_string relative = dd_block_string(q->catalog, f->relative);
	dd_string label = {0};
	dd_string description = {0};
	cat_split(relative, f, &label, &description);
	int32_t score = score_of(query, label, description, arena);
	if (score <= 0) return 0;
	if (f->repository_document != 0 && f->repo_name.len != 0)
	{
		const dd_string repo = dd_block_string(q->catalog, f->repo_name);
		for (size_t t = 0; t < query->terms.len; ++t)
		{
			const txt_fuzzy_term* term = &query->terms.p[t];
			if (term->text.len > 1 && txt_fuzzy_starts_with_folded(repo, term->text))
			{
				score += TXT_FUZZY_LABEL_PREFIX_SCORE;
				break;
			}
		}
	}
	return score;
}

// The best `limit` files for a query, best first, in hits; returns their number.
static size_t rank_files(const rt_quick_state* q, const txt_fuzzy_query* query, size_t limit, rt_file_hit* hits,
                         dd_arena* arena)
{
	size_t total = 0;
	const rt_cat_file* files = catalog_files(q->catalog, &total);
	size_t count = 0;
	if (query->terms.len == 0 || limit == 0) return 0;
	for (size_t i = 0; i < total; ++i)
	{
		const int32_t score = file_score(q, query, &files[i], arena);
		if (score <= 0) continue;
		const rt_file_hit hit = {(uint32_t)i, score};
		if (count == limit && !hit_before(&hit, &hits[count - 1], q, files)) continue;
		size_t at = count < limit ? count++ : count - 1;
		while (at > 0 && hit_before(&hit, &hits[at - 1], q, files))
		{
			hits[at] = hits[at - 1];
			--at;
		}
		hits[at] = hit;
	}
	return count;
}

// ---- Files -------------------------------------------------------------------------------------------------------------

// The recent files the box offers: inside the root, not the document on screen, twenty at most.
static size_t recent_files_of(dd_string root, dd_string active, const rt_text_list* list, dd_string* out, size_t cap)
{
	size_t n = 0;
	for (size_t i = 0; i < list->count && n < cap; ++i)
	{
		const dd_string path = rt_text_list_get(list, i);
		if (path.len == 0 || !rt_path_contains(root, path) || rt_path_compare(path, active) == 0) continue;
		out[n++] = path;
	}
	return n;
}

// Files by name, as find_files answers: with nothing typed, the recent files, the recent folders and Open Folder; else the
// path typed when it names one, the recent files that match, then the files that do, ranked.
static void file_rows(rt_build* b, dd_string text)
{
	rt_app* app = rt_state();
	const dd_string root = rt_flow_root();
	const dd_string active = active_path();
	dd_string pattern = {0};
	int32_t line1 = 0;
	int32_t column1 = 0;
	rt_quick_parse_position(text, &pattern, &line1, &column1);
	const int32_t line = line1 > 0 ? line1 - 1 : -1;
	const int32_t column = column1 > 0 ? column1 - 1 : -1;

	txt_fuzzy_query query;
	prepare_fuzzy(pattern, b->arena, &query);

	dd_string recent[RT_QUICK_RECENT_ROWS];
	const size_t recent_count = recent_files_of(root, active, &app->session.recent_files, recent, RT_QUICK_RECENT_ROWS);

	if (query.terms.len == 0)
	{
		for (size_t i = 0; i < recent_count; ++i)
		{
			rt_draft* row = add_row(b);
			if (row == NULL) return;
			const dd_string relative = relative_of(root, recent[i]);
			const size_t at = name_offset(relative);
			row->kind = RT_QUICK_FILE;
			row->icon = RT_ICON_DOCUMENT;
			row->label = sub(relative, at);
			row->description = at > 0 ? ld_string_sub(relative, 0, at - 1) : (dd_string){0};
			row->edit_text = relative;
			row->path = recent[i];
			row->line = line;
			row->column = column;
			row->section = dd_string_cstr("recently opened");
		}
		for (size_t i = 0; i < app->session.recent_folders.count; ++i)
		{
			const dd_string folder = rt_text_list_get(&app->session.recent_folders, i);
			if (folder.len == 0 || rt_path_compare(folder, root) == 0) continue;
			rt_draft* row = add_row(b);
			if (row == NULL) return;
			row->kind = RT_QUICK_FOLDER;
			row->icon = RT_ICON_FOLDER;
			row->label = rt_path_leaf(folder);
			row->description = folder;
			row->path = folder;
			row->section = dd_string_cstr("recent folders");
		}
		rt_draft* open = add_row(b);
		if (open != NULL)
		{
			open->kind = RT_QUICK_OPEN_FOLDER;
			open->icon = RT_ICON_OPEN_FOLDER;
			open->label = dd_string_cstr("Open Folder...");
			open->right = keys_of(b->arena, RT_CMD_FILE_OPEN_FOLDER);
			open->section = dd_string_cstr("recent folders");
		}
		if (b->count == 0) b->message = dd_string_cstr("Type a file's name; ? lists what else the box finds");
		return;
	}

	if (rt_path_is_absolute(pattern))
	{
		const int32_t kind = path_kind_of(pattern);
		if (kind != 0)
		{
			rt_draft* row = add_row(b);
			if (row != NULL)
			{
				const dd_string leaf = rt_path_leaf(pattern);
				row->kind = RT_QUICK_PATH;
				row->target = kind == 2 ? 1u : 0u;
				row->icon = kind == 2 ? RT_ICON_OPEN_FOLDER : RT_ICON_DOCUMENT;
				row->label = leaf.len != 0 ? leaf : pattern;
				row->description = pattern;
				row->path = pattern;
				row->right = kind == 2 ? dd_string_cstr("open folder") : (dd_string){0};
				row->line = line;
				row->column = column;
			}
		}
	}

	const size_t first_recent = b->count;
	for (size_t i = 0; i < recent_count; ++i)
	{
		const dd_string relative = relative_of(root, recent[i]);
		const size_t at = name_offset(relative);
		const dd_string label = sub(relative, at);
		const dd_string description = at > 0 ? ld_string_sub(relative, 0, at - 1) : (dd_string){0};
		const int32_t score = score_of(&query, label, description, b->arena);
		if (score <= 0) continue;
		rt_draft* row = add_row(b);
		if (row == NULL) break;
		row->kind = RT_QUICK_FILE;
		row->icon = RT_ICON_DOCUMENT;
		row->label = label;
		row->description = description;
		row->edit_text = relative;
		row->path = recent[i];
		row->score = score;
		row->line = line;
		row->column = column;
		row->section = dd_string_cstr("recently opened");
		add_label_spans(row, &query, label, description, b->arena);
	}
	sort_rows(b->rows + first_recent, b->count - first_recent);

	rt_file_hit* hits = (rt_file_hit*)dd_arena_alloc_uninit(b->arena,
	                                                        (RT_QUICK_FILE_ROWS + RT_QUICK_RECENT_ROWS) *
	                                                            sizeof(rt_file_hit),
	                                                        _Alignof(rt_file_hit));
	if (hits != NULL)
	{
		const rt_quick_state* q = &rt_state()->quick;
		size_t total = 0;
		const rt_cat_file* files = catalog_files(q->catalog, &total);
		const size_t limit = RT_QUICK_FILE_ROWS + recent_count;
		const size_t found = rank_files(q, &query, limit, hits, b->arena);
		size_t shown = 0;
		for (size_t i = 0; i < found && shown < RT_QUICK_FILE_ROWS; ++i)
		{
			const rt_cat_file* f = &files[hits[i].index];
			const dd_string relative = dd_block_string(q->catalog, f->relative);
			bool listed = false;
			for (size_t r = 0; r < recent_count && !listed; ++r)
				listed = txt_icmp(relative_of(root, recent[r]), relative) == 0;
			if (listed) continue;
			rt_draft* row = add_row(b);
			if (row == NULL) break;
			dd_string abs = {0};
			if (absolute_of(b->arena, root, relative, &abs) != DD_OK) abs = relative;
			dd_string label = {0};
			dd_string description = {0};
			cat_split(relative, f, &label, &description);
			row->kind = RT_QUICK_FILE;
			row->icon = RT_ICON_DOCUMENT;
			row->label = label;
			row->description = description;
			row->edit_text = relative;
			row->path = abs;
			row->target = hits[i].index;
			row->score = hits[i].score;
			row->line = line;
			row->column = column;
			if (recent_count != 0) row->section = dd_string_cstr("file results");
			add_label_spans(row, &query, label, description, b->arena);
			++shown;
		}
	}

	if (b->count == 0)
	{
		const dd_string parts[] = {dd_string_cstr("No file matches '"), pattern, dd_string_cstr("'.")};
		b->message = joined(b->arena, parts, 3);
	}
}

// ---- Commands ----------------------------------------------------------------------------------------------------------

// The row of a command, for the palette: its text as the menus show it, its keys, and the command it runs.
static void command_row(rt_build* b, const rt_menu_palette_row* item, int32_t score, dd_string section)
{
	rt_draft* row = add_row(b);
	if (row == NULL) return;
	row->kind = RT_QUICK_COMMAND;
	row->target = item->command;
	row->icon = RT_ICON_COMMAND;
	row->label = item->text;
	row->right = keys_of(b->arena, item->command);
	row->edit_text = joined(b->arena, (const dd_string[]){dd_string_cstr(">"), item->text}, 2);
	row->score = score;
	row->section = section;
}

// The palette's commands, as the commands provider lists them: those run recently first, most recent first, then the rest;
// with a query, only the ones it matches, ranked; with none, the rest in alphabetical order.
static void command_rows(rt_build* b, dd_string text)
{
	rt_app* app = rt_state();
	rt_menu_palette_row palette[RQ_COMMAND_ROWS];
	const size_t n = rt_menu_palette(palette, RQ_COMMAND_ROWS, b->arena);
	txt_fuzzy_query query;
	prepare_fuzzy(text, b->arena, &query);
	const dd_string none = {0};
	const size_t recent_n = app->session.recent_commands.count;

	const size_t used_at = b->count;
	for (size_t i = 0; i < n; ++i)
	{
		size_t when = recent_n;
		for (size_t r = 0; r < recent_n && when == recent_n; ++r)
			if (dd_string_eq(rt_text_list_get(&app->session.recent_commands, r), palette[i].text)) when = r;
		if (when == recent_n) continue;
		if (query.terms.len != 0 && score_of(&query, palette[i].text, none, b->arena) <= 0) continue;
		const size_t before = b->count;
		command_row(b, &palette[i], (int32_t)(recent_n - when), dd_string_cstr("recently used"));
		if (b->count > before && query.terms.len != 0)
			add_label_spans(&b->rows[b->count - 1], &query, palette[i].text, none, b->arena);
	}
	sort_rows(b->rows + used_at, b->count - used_at);
	const size_t used = b->count - used_at;

	const size_t others_at = b->count;
	for (size_t i = 0; i < n; ++i)
	{
		size_t when = recent_n;
		for (size_t r = 0; r < recent_n && when == recent_n; ++r)
			if (dd_string_eq(rt_text_list_get(&app->session.recent_commands, r), palette[i].text)) when = r;
		if (when != recent_n) continue;
		int32_t score = 0;
		if (query.terms.len != 0)
		{
			score = score_of(&query, palette[i].text, none, b->arena);
			if (score <= 0) continue;
		}
		const size_t before = b->count;
		command_row(b, &palette[i], score, dd_string_cstr("other commands"));
		if (b->count > before && query.terms.len != 0)
			add_label_spans(&b->rows[b->count - 1], &query, palette[i].text, none, b->arena);
	}
	if (query.terms.len == 0)
	{
		for (size_t i = others_at + 1; i < b->count; ++i)
		{
			const rt_draft item = b->rows[i];
			size_t at = i;
			while (at > others_at && txt_icmp(item.label, b->rows[at - 1].label) < 0)
			{
				b->rows[at] = b->rows[at - 1];
				--at;
			}
			b->rows[at] = item;
		}
	}
	else sort_rows(b->rows + others_at, b->count - others_at);

	if (used == 0)
		for (size_t i = others_at; i < b->count; ++i) b->rows[i].section = none;
	if (b->count == 0) b->message = dd_string_cstr("No command matches");
}

// ---- The line ------------------------------------------------------------------------------------------------------------

// A whole number, with an optional minus sign, that takes all of text (from_chars for an int).
static bool parse_int(dd_string text, int64_t* out)
{
	size_t i = 0;
	bool negative = false;
	if (text.len == 0) return false;
	if (text.p[0] == '-')
	{
		negative = true;
		i = 1;
	}
	if (i == text.len) return false;
	int64_t value = 0;
	for (; i < text.len; ++i)
	{
		if (text.p[i] < '0' || text.p[i] > '9') return false;
		if (value > (INT64_MAX - 9) / 10) return false;
		value = value * 10 + (text.p[i] - '0');
	}
	*out = negative ? -value : value;
	return true;
}

// "42" or "42:7" (or "42,7"): the line and the column the box asks for.
static bool parse_line(dd_string text, int64_t* line, int64_t* column)
{
	size_t split = 0;
	while (split < text.len && text.p[split] != ':' && text.p[split] != ',') ++split;
	const dd_string line_text = ld_string_sub(text, 0, split);
	const bool has_column = split < text.len;
	const dd_string column_text = has_column ? sub(text, split + 1) : (dd_string){0};
	*column = 0;
	return parse_int(line_text, line) && (column_text.len == 0 || parse_int(column_text, column));
}

static void line_rows(rt_build* b, dd_string text)
{
	rt_doc* doc = active_doc();
	txt_buffer* buffer = doc != NULL ? rt_doc_buffer(doc) : NULL;
	const bool open = buffer != NULL && (txt_buffer_line_count(buffer) > 1 || txt_buffer_line(buffer, 0).len > 0);
	if (!open)
	{
		b->message = dd_string_cstr("Open a document to go to a line in it");
		return;
	}
	const int64_t lines = (int64_t)txt_buffer_line_count(buffer);
	if (text.len == 0)
	{
		const txt_location caret = txt_buffer_cursor(buffer);
		const dd_string parts[] = {
			dd_string_cstr("Line "),
			number_text(b->arena, caret.y + 1),
			dd_string_cstr(", column "),
			number_text(b->arena, caret.x + 1),
			dd_string_cstr(". Type a line number from 1 to "),
			number_text(b->arena, lines),
			dd_string_cstr("."),
		};
		b->message = joined(b->arena, parts, 7);
		return;
	}

	int64_t line = 0;
	int64_t column = 0;
	if (!parse_line(text, &line, &column) || line < 1 || line > lines)
	{
		const dd_string parts[] = {
			dd_string_cstr("Type a line number from 1 to "),
			number_text(b->arena, lines),
			dd_string_cstr("."),
		};
		b->message = joined(b->arena, parts, 3);
		return;
	}
	rt_draft* row = add_row(b);
	if (row == NULL) return;
	if (column > 0)
	{
		const dd_string parts[] = {
			dd_string_cstr("Go to line "),
			number_text(b->arena, line),
			dd_string_cstr(", column "),
			number_text(b->arena, column),
		};
		row->label = joined(b->arena, parts, 4);
	}
	else
	{
		const dd_string parts[] = {dd_string_cstr("Go to line "), number_text(b->arena, line)};
		row->label = joined(b->arena, parts, 2);
	}
	row->kind = RT_QUICK_LINE;
	row->icon = RT_ICON_GO_TO_LINE;
	row->line = (int32_t)(line - 1);
	row->column = column > 1 ? (int32_t)(column - 1) : 0;
}

// ---- Symbols in the document ----------------------------------------------------------------------------------------------

static bool is_markdown(dd_string path)
{
	const dd_string extension = rt_path_extension(path);
	return txt_icmp(extension, dd_string_cstr(".md")) == 0 || txt_icmp(extension, dd_string_cstr(".markdown")) == 0;
}

// A Markdown document's headings, outside fenced code, as quick open lists them (markdown_headings).
static size_t heading_count(txt_buffer* buffer, size_t lines, rt_draft* rows, size_t cap, dd_arena* arena)
{
	size_t n = 0;
	bool in_fence = false;
	uint8_t fence[3] = {0, 0, 0};
	for (size_t i = 0; i < lines; ++i)
	{
		dd_string line = txt_buffer_line(buffer, i);
		size_t indent = 0;
		while (indent < 4 && indent < line.len && line.p[indent] == ' ') ++indent;
		if (indent >= 4) continue;
		line = sub(line, indent);
		if (line.len >= 3 && ((line.p[0] == '`' && line.p[1] == '`' && line.p[2] == '`') ||
		                      (line.p[0] == '~' && line.p[1] == '~' && line.p[2] == '~')))
		{
			const uint8_t marker[3] = {line.p[0], line.p[1], line.p[2]};
			if (!in_fence)
			{
				in_fence = true;
				memcpy(fence, marker, 3);
			}
			else if (memcmp(fence, marker, 3) == 0) in_fence = false;
			continue;
		}
		if (in_fence) continue;

		size_t level = 0;
		while (level < line.len && line.p[level] == '#') ++level;
		if (level == 0 || level > 6 || (level < line.len && line.p[level] != ' ' && line.p[level] != '\t')) continue;
		dd_string text = sub(line, level);
		while (text.len > 0 && (text.p[0] == ' ' || text.p[0] == '\t')) text = sub(text, 1);
		while (text.len > 0 &&
		       (text.p[text.len - 1] == ' ' || text.p[text.len - 1] == '\t' || text.p[text.len - 1] == '#'))
			text = ld_string_sub(text, 0, text.len - 1);
		if (text.len == 0 || n >= cap) continue;

		rt_draft* row = &rows[n++];
		memset(row, 0, sizeof *row);
		static const char* const levels[] = {"H1", "H2", "H3", "H4", "H5", "H6"};
		row->label = text;
		row->description = dd_string_cstr(levels[level - 1]);
		row->line = (int32_t)i;
		row->column = (int32_t)(text.p - txt_buffer_line(buffer, i).p);
		row->length = (int32_t)text.len;
		row->kind = RT_QUICK_SYMBOL;
		row->icon = RT_ICON_HEADING;
	}
	(void)arena;
	return n;
}

// The scope name of a symbol in its array (rt_symbol.scope is the enclosing symbol's index plus one), or empty.
static dd_string scope_name_in_overlay(const rt_symbol* symbols, size_t count, uint32_t scope)
{
	if (scope == 0 || scope > count) return (dd_string){0};
	return rt_index_name(symbols[scope - 1].name);
}

static void symbol_rows(rt_build* b, dd_string text)
{
	rt_doc* doc = active_doc();
	const dd_string path = doc != NULL ? rt_doc_path(doc) : (dd_string){0};
	txt_fuzzy_query query;
	prepare_fuzzy(text, b->arena, &query);
	const bool markdown = doc != NULL && is_markdown(path);
	const size_t first = b->count;
	size_t declared = 0;

	if (markdown)
	{
		txt_buffer* buffer = rt_doc_buffer(doc);
		const size_t lines = txt_buffer_line_count(buffer);
		declared = heading_count(buffer, lines, b->rows + first, b->cap - first, b->arena);
		b->count = first + declared;
	}
	else if (doc != NULL)
	{
		size_t count = 0;
		const rt_symbol* symbols = rt_cparse_overlay_symbols(&count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string file = rt_index_file_path(symbols[i].file);
			if (rt_path_compare(file, path) != 0) continue;
			++declared;
			const dd_string name = rt_index_name(symbols[i].name);
			rt_draft* row = add_row(b);
			if (row == NULL) break;
			const dd_string scope = scope_name_in_overlay(symbols, count, symbols[i].scope);
			const dd_string kind = rt_index_kind_name(symbols[i].kind);
			if (scope.len != 0)
			{
				const dd_string parts[] = {kind, dd_string_cstr(" in "), scope};
				row->description = joined(b->arena, parts, 3);
			}
			else row->description = kind;
			row->label = name;
			row->kind = RT_QUICK_SYMBOL;
			row->icon = RT_ICON_SYMBOL;
			row->line = (int32_t)symbols[i].line;
			row->column = (int32_t)symbols[i].column;
			row->length = (int32_t)name.len;
		}
	}

	for (size_t i = first; i < b->count; ++i)
	{
		rt_draft* row = &b->rows[i];
		const dd_string line_number = number_text(b->arena, row->line + 1);
		const dd_string parts[] = {dd_string_cstr(":"), line_number};
		row->right = joined(b->arena, parts, 2);
		row->edit_text = joined(b->arena, (const dd_string[]){dd_string_cstr("@"), row->label}, 2);
		row->score = query.terms.len != 0 ? score_of(&query, row->label, row->description, b->arena) : 0;
	}
	if (query.terms.len != 0)
	{
		size_t kept = first;
		for (size_t i = first; i < b->count; ++i)
		{
			if (b->rows[i].score <= 0) continue;
			b->rows[kept] = b->rows[i];
			add_label_spans(&b->rows[kept], &query, b->rows[kept].label, b->rows[kept].description, b->arena);
			++kept;
		}
		b->count = kept;
		sort_rows(b->rows + first, b->count - first);
	}
	if (b->count == first)
		b->message = declared == 0
		                 ? dd_string_cstr("No symbols in this document")
		                 : joined(b->arena,
		                          (const dd_string[]){dd_string_cstr("No symbol matches '"), text, dd_string_cstr("'")},
		                          3);
}

// ---- Workspace symbols -------------------------------------------------------------------------------------------------

typedef struct rt_symbol_hit
{
	uint8_t overlay;
	uint32_t index;
	int32_t score;
	uint32_t name_length;
} rt_symbol_hit;

// The symbols' order (the C++ partial sort): score, then the shorter name.
static bool symbol_before(const rt_symbol_hit* a, const rt_symbol_hit* b)
{
	if (a->score != b->score) return a->score > b->score;
	return a->name_length < b->name_length;
}

// Declarations across the workspace: the index's, except files an unsaved document overrides, and the overlay's. Ranked by
// the name's score (a definition counts double), the best RT_QUICK_SYMBOL-capped rows listed.
static void workspace_rows(rt_build* b, dd_string text)
{
	const dd_string root = rt_flow_root();
	const dd_block* index = rt_index_input()->block;
	size_t overlay_count = 0;
	const rt_symbol* overlay = rt_cparse_overlay_symbols(&overlay_count);
	size_t frozen_count = 0;
	const rt_symbol* frozen = index != NULL ? rt_index_symbols_in(index, &frozen_count) : NULL;
	if (index == NULL && overlay_count == 0)
	{
		b->message = dd_string_cstr("No C or C++ declarations have been indexed in this folder");
		return;
	}
	txt_fuzzy_query query;
	prepare_fuzzy(text, b->arena, &query);
	if (query.terms.len == 0)
	{
		const dd_string parts[] = {dd_string_cstr("Type the name of one of "),
		                           number_text(b->arena, (int64_t)(frozen_count + overlay_count)),
		                           dd_string_cstr(" workspace declarations")};
		b->message = joined(b->arena, parts, 3);
		return;
	}

	rt_symbol_hit* best = (rt_symbol_hit*)dd_arena_alloc_uninit(b->arena, RQ_SYMBOL_ROWS * sizeof(rt_symbol_hit),
	                                                            _Alignof(rt_symbol_hit));
	if (best == NULL) return;
	size_t kept = 0;
	for (int32_t pass = 0; pass < 2; ++pass)
	{
		const size_t count = pass == 0 ? frozen_count : overlay_count;
		for (size_t i = 0; i < count; ++i)
		{
			const rt_symbol* s = pass == 0 ? &frozen[i] : &overlay[i];
			dd_string name = pass == 0 ? rt_index_name_in(index, s->name) : rt_index_name(s->name);
			if (pass == 0 && overlay_count != 0)
			{
				const dd_string file = rt_index_file_in(index, s->file);
				bool overridden = false;
				for (size_t j = 0; j < overlay_count && !overridden; ++j)
					overridden = rt_path_compare(rt_index_file_path(overlay[j].file), file) == 0;
				if (overridden) continue;
			}
			const int32_t score = score_of(&query, name, (dd_string){0}, b->arena);
			if (score <= 0) continue;
			const rt_symbol_hit hit = {(uint8_t)pass, (uint32_t)i,
			                           score * 2 + ((s->flags & RT_SYMBOL_DEFINITION) != 0 ? 1 : 0),
			                           (uint32_t)name.len};
			if (kept == RQ_SYMBOL_ROWS && !symbol_before(&hit, &best[kept - 1])) continue;
			size_t at = kept < RQ_SYMBOL_ROWS ? kept++ : kept - 1;
			while (at > 0 && symbol_before(&hit, &best[at - 1]))
			{
				best[at] = best[at - 1];
				--at;
			}
			best[at] = hit;
		}
	}

	for (size_t k = 0; k < kept; ++k)
	{
		const rt_symbol_hit* hit = &best[k];
		const bool frozen_hit = hit->overlay == 0;
		const rt_symbol* s = frozen_hit ? &frozen[hit->index] : &overlay[hit->index];
		const dd_string name = frozen_hit ? rt_index_name_in(index, s->name) : rt_index_name(s->name);
		const dd_string path = frozen_hit ? rt_index_file_in(index, s->file) : rt_index_file_path(s->file);
		const dd_string scope = frozen_hit ? (s->scope != 0 && s->scope <= frozen_count
		                                          ? rt_index_name_in(index, frozen[s->scope - 1].name)
		                                          : (dd_string){0})
		                                   : scope_name_in_overlay(overlay, overlay_count, s->scope);
		rt_draft* row = add_row(b);
		if (row == NULL) break;
		const dd_string relative = relative_of(root, path);
		if (scope.len != 0)
		{
			const dd_string parts[] = {scope, dd_string_cstr(" \xE2\x80\x94 "), relative};
			row->description = joined(b->arena, parts, 3);
		}
		else row->description = relative;
		row->label = name;
		row->right = rt_index_kind_name(s->kind);
		row->icon = RT_ICON_SYMBOL;
		row->kind = RT_QUICK_WORKSPACE_SYMBOL;
		row->path = path;
		row->line = (int32_t)s->line;
		row->column = (int32_t)s->column;
		row->length = (int32_t)name.len;
		row->score = hit->score;
		row->edit_text = joined(b->arena, (const dd_string[]){dd_string_cstr("#"), name}, 2);
		add_label_spans(row, &query, name, (dd_string){0}, b->arena);
	}
	if (b->count == 0)
		b->message = joined(b->arena,
		                    (const dd_string[]){dd_string_cstr("No declaration matches '"), text, dd_string_cstr("'")},
		                    3);
}

// ---- Text in the document -------------------------------------------------------------------------------------------------

static bool has_capital(dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
		if (text.p[i] >= 'A' && text.p[i] <= 'Z') return true;
	return false;
}

// The first match of text in line from `from`, under smart case: case counts only where text has a capital. at receives the
// byte offset in line; false when there is none.
static bool find_from(dd_string line, size_t from, dd_string text, bool match_case, size_t* at)
{
	if (from > line.len) return false;
	const dd_string rest = sub(line, from);
	if (!match_case)
	{
		size_t found = 0;
		if (!txt_ifind(rest, text, &found)) return false;
		*at = from + found;
		return true;
	}
	if (text.len == 0 || text.len > rest.len) return false;
	for (size_t i = 0; i + text.len <= rest.len; ++i)
	{
		if (memcmp(rest.p + i, text.p, text.len) == 0)
		{
			*at = from + i;
			return true;
		}
	}
	return false;
}

// A match of a '/' search: its line, its byte column and its length.
typedef rt_quick_match rt_match;

// Every match of text in the lines, in order and never overlapping, at most limit of them (find_text).
static size_t find_matches(const dd_string* lines, size_t count, dd_string text, size_t limit, rt_match* out)
{
	size_t n = 0;
	if (text.len == 0) return 0;
	const bool match_case = has_capital(text);
	for (size_t i = 0; i < count && n < limit; ++i)
	{
		size_t from = 0;
		size_t at = 0;
		while (from < lines[i].len && n < limit && find_from(lines[i], from, text, match_case, &at))
		{
			if (out != NULL)
			{
				out[n] = (rt_match){.line = (int32_t)i, .column = (int32_t)at, .length = (int32_t)text.len};
			}
			++n;
			from = at + (text.len > 1 ? text.len : 1);
		}
	}
	return n;
}

static bool before_position(const rt_match* m, txt_location at)
{
	return m->line < at.y || (m->line == at.y && m->column < at.x);
}

// The match after the selection, or before it going back, wrapping at either end; -1 for none (next_match).
static int32_t next_match_index(const rt_match* matches, size_t count, txt_selection selection, bool forward)
{
	if (count == 0) return -1;
	txt_location start = selection.start;
	txt_location end = selection.end;
	if (end.y < start.y || (end.y == start.y && end.x < start.x))
	{
		const txt_location swap = start;
		start = end;
		end = swap;
	}
	if (forward)
	{
		for (size_t i = 0; i < count; ++i)
			if (!before_position(&matches[i], end)) return (int32_t)i;
		return 0;
	}
	for (size_t i = count; i-- > 0;)
		if (before_position(&matches[i], start)) return (int32_t)i;
	return (int32_t)count - 1;
}

// A '/' row's text: the line from its first word, with as much before the match as reads well (find_provider). start_out
// receives the byte offset of the text in line.
static dd_string snippet_of(dd_string line, size_t column, size_t* start_out)
{
	size_t start = 0;
	size_t first = 0;
	while (first < line.len && (line.p[first] == ' ' || line.p[first] == '\t')) ++first;
	if (first < line.len && first <= column) start = first;
	if (column > start + RQ_CONTEXT)
	{
		start = column - 40;
		while (start > 0 && (line.p[start] & 0xC0) == 0x80) --start;
	}
	size_t end = line.len < start + RQ_SNIPPET ? line.len : start + RQ_SNIPPET;
	while (end < line.len && (line.p[end] & 0xC0) == 0x80) ++end;
	*start_out = start;
	return ld_string_sub(line, start, end - start);
}

static void find_rows(rt_build* b, dd_string text)
{
	rt_doc* doc = active_doc();
	if (doc == NULL)
	{
		b->message = dd_string_cstr("Open a document in the editor to find text in it");
		return;
	}
	if (text.len == 0)
	{
		b->message = dd_string_cstr("Type text to find in the document; F3 finds it again");
		return;
	}
	txt_buffer* buffer = rt_doc_buffer(doc);
	const size_t lines = txt_buffer_line_count(buffer);
	rt_match* matches = (rt_match*)dd_arena_alloc_uninit(b->arena, RQ_MATCHES * sizeof(rt_match), _Alignof(rt_match));
	dd_string* views = (dd_string*)dd_arena_alloc_uninit(b->arena, (lines != 0 ? lines : 1) * sizeof(dd_string),
	                                                     _Alignof(dd_string));
	if (matches == NULL || views == NULL) return;
	for (size_t i = 0; i < lines; ++i) views[i] = txt_buffer_line(buffer, i);
	const size_t n = find_matches(views, lines, text, RQ_MATCHES, matches);
	if (n == 0)
	{
		const dd_string parts[] = {dd_string_cstr("No match for '"), text, dd_string_cstr("'")};
		dd_string message = joined(b->arena, parts, 3);
		if (has_capital(text))
		{
			const dd_string more[] = {message, dd_string_cstr(" (case counts: the text has a capital)")};
			message = joined(b->arena, more, 2);
		}
		b->message = message;
		return;
	}
	const dd_string plus = n >= RQ_MATCHES ? dd_string_cstr("+") : (dd_string){0};
	(void)plus;
	for (size_t i = 0; i < n; ++i)
	{
		rt_draft* row = add_row(b);
		if (row == NULL) break;
		const dd_string line = views[matches[i].line];
		size_t snippet_at = 0;
		row->label = own(b->arena, snippet_of(line, (size_t)matches[i].column, &snippet_at));
		row->kind = RT_QUICK_MATCH;
		row->target = (uint32_t)i;
		row->icon = RT_ICON_FIND;
		row->line = matches[i].line;
		row->column = matches[i].column;
		row->length = matches[i].length;
		const dd_string parts[] = {dd_string_cstr(":"), number_text(b->arena, matches[i].line + 1)};
		row->right = joined(b->arena, parts, 2);
		row->score = 0;
		rt_quick_span* span = (rt_quick_span*)dd_arena_alloc_uninit(b->arena, sizeof(rt_quick_span),
		                                                            _Alignof(rt_quick_span));
		if (span != NULL)
		{
			span->offset = (uint32_t)((size_t)matches[i].column - snippet_at);
			span->length = (uint32_t)matches[i].length;
			row->spans = span;
			row->span_count = 1;
		}
	}
	const txt_selection selection = txt_buffer_selection(buffer);
	const int32_t next = next_match_index(matches, n, selection, true);
	b->selected = next > 0 ? next : 0;
}

// ---- Text in files, folders, and the recent folders -------------------------------------------------------------------------

static void text_rows(rt_build* b, dd_string text)
{
	if (text.len == 0)
	{
		b->message = dd_string_cstr("Type text to search for in the folder's files");
		return;
	}
	rt_draft* row = add_row(b);
	if (row == NULL) return;
	row->kind = RT_QUICK_TEXT_SEARCH;
	row->icon = RT_ICON_TEXT_SEARCH;
	row->label = joined(b->arena, (const dd_string[]){dd_string_cstr("Search files for '"), text, dd_string_cstr("'")},
	                    3);
	row->description = dd_string_cstr("in the search panel");
	row->edit_text = own(b->arena, text);
}

// The workspace folders the box lists, other than the root: Open Recent's rows.
static void recent_folder_rows(rt_build* b, dd_string text)
{
	rt_app* app = rt_state();
	const dd_string root = rt_flow_root();
	txt_fuzzy_query query;
	prepare_fuzzy(text, b->arena, &query);
	const size_t first = b->count;
	for (size_t i = 0; i < app->session.recent_folders.count; ++i)
	{
		const dd_string folder = rt_text_list_get(&app->session.recent_folders, i);
		if (folder.len == 0 || rt_path_compare(folder, root) == 0) continue;
		const dd_string leaf = rt_path_leaf(folder);
		int32_t score = 0;
		if (query.terms.len != 0)
		{
			score = score_of(&query, leaf, folder, b->arena);
			if (score <= 0) continue;
		}
		rt_draft* row = add_row(b);
		if (row == NULL) break;
		row->kind = RT_QUICK_FOLDER;
		row->icon = RT_ICON_FOLDER;
		row->label = leaf;
		row->description = folder;
		row->path = folder;
		row->score = score;
		if (query.terms.len != 0) add_label_spans(row, &query, leaf, folder, b->arena);
	}
	if (query.terms.len != 0) sort_rows(b->rows + first, b->count - first);
	else
	{
		rt_draft* open = add_row(b);
		if (open != NULL)
		{
			open->kind = RT_QUICK_OPEN_FOLDER;
			open->icon = RT_ICON_OPEN_FOLDER;
			open->label = dd_string_cstr("Open Folder...");
			open->right = keys_of(b->arena, RT_CMD_FILE_OPEN_FOLDER);
		}
	}
	if (b->count == 0) b->message = dd_string_cstr("No folder matches");
}

// The entries of the listing whose folder is the one given (relative to the root, in either separator).
static bool same_folder_text(dd_string a, dd_string b)
{
	if (a.len != b.len) return false;
	for (size_t i = 0; i < a.len; ++i)
	{
		const uint8_t x = rt_path_is_separator(a.p[i]) ? (uint8_t)'/' : a.p[i];
		const uint8_t y = rt_path_is_separator(b.p[i]) ? (uint8_t)'/' : b.p[i];
		if (x != y) return false;
	}
	return true;
}

// The folder a breadcrumb lists, entered by the typed folders before the last separator (folder_provider): its entries,
// filtered by the rest of the text, folders first until something is typed.
static void folder_rows(rt_build* b, dd_string text, dd_string folder)
{
	const dd_string root = rt_flow_root();
	size_t split = text.len;
	while (split > 0 && !rt_path_is_separator(text.p[split - 1])) --split;
	const bool within_any = split > 0;
	const dd_string within = within_any ? ld_string_sub(text, 0, split) : (dd_string){0};
	const dd_string filter = within_any ? sub(text, split) : text;

	dd_string target = folder;
	size_t at = 0;
	while (at < within.len)
	{
		size_t end = at;
		while (end < within.len && !rt_path_is_separator(within.p[end])) ++end;
		if (end > at)
		{
			dd_string next = {0};
			if (rt_path_join(b->arena, target, ld_string_sub(within, at, end - at), &next) == DD_OK) target = next;
		}
		at = end + 1;
	}

	if (within_any)
	{
		rt_draft* up = add_row(b);
		if (up != NULL)
		{
			dd_string trimmed = ld_string_sub(within, 0, within.len - 1);
			size_t cut = trimmed.len;
			while (cut > 0 && !rt_path_is_separator(trimmed.p[cut - 1])) --cut;
			up->kind = RT_QUICK_FOLDER_ENTRY;
			up->target = 1;
			up->icon = RT_ICON_FOLDER;
			up->label = dd_string_cstr("..");
			up->edit_text = cut > 0 ? ld_string_sub(trimmed, 0, cut) : (dd_string){0};
			up->accept_on_enter = 1;
		}
	}

	txt_fuzzy_query query;
	prepare_fuzzy(filter, b->arena, &query);
	const dd_string target_rel = relative_of(root, target);
	const bool inside = root.len != 0 && rt_path_contains(root, target);
	const size_t first = b->count;
	size_t total = 0;
	const dd_block* listing = rt_workspace_files();
	const rt_workspace_file* entries = listing != NULL ? rt_workspace_files_in(listing, &total) : NULL;
	for (size_t i = 0; inside && i < total; ++i)
	{
		const dd_string relative = dd_block_string(listing, entries[i].path);
		const size_t slash = name_offset(relative);
		const dd_string parent = slash > 0 ? ld_string_sub(relative, 0, slash - 1) : (dd_string){0};
		if (!(slash == 0 ? target_rel.len == 0 : same_folder_text(parent, target_rel))) continue;
		const dd_string name = dd_block_string(listing, entries[i].name);
		const bool folder_entry = !entry_is_file(&entries[i]);
		int32_t score = 0;
		if (query.terms.len != 0)
		{
			score = score_of(&query, name, (dd_string){0}, b->arena);
			if (score <= 0) continue;
		}
		rt_draft* row = add_row(b);
		if (row == NULL) break;
		row->label = name;
		row->icon = folder_entry ? RT_ICON_FOLDER : RT_ICON_DOCUMENT;
		row->kind = RT_QUICK_FOLDER_ENTRY;
		row->score = folder_entry ? score + 1 : score;
		row->accept_on_enter = folder_entry ? 1u : 0u;
		row->target = folder_entry ? 1u : 0u;
		if (folder_entry)
		{
			const uint8_t sep = rt_path_separator();
			const dd_string separator = ld_string_make(&sep, 1);
			const dd_string joined_parts[] = {within, name, separator};
			row->edit_text = joined(b->arena, joined_parts, 3);
		}
		else
		{
			row->edit_text = joined(b->arena, (const dd_string[]){within, name}, 2);
			dd_string abs = {0};
			if (rt_path_join(b->arena, target, name, &abs) == DD_OK) row->path = abs;
		}
		if (query.terms.len != 0) add_label_spans(row, &query, name, (dd_string){0}, b->arena);
	}
	if (query.terms.len == 0)
	{
		for (size_t i = first + 1; i < b->count; ++i)
		{
			const rt_draft item = b->rows[i];
			size_t pos = i;
			while (pos > first && (item.accept_on_enter > b->rows[pos - 1].accept_on_enter ||
			                       (item.accept_on_enter == b->rows[pos - 1].accept_on_enter &&
			                        txt_icmp(item.label, b->rows[pos - 1].label) < 0)))
			{
				b->rows[pos] = b->rows[pos - 1];
				--pos;
			}
			b->rows[pos] = item;
		}
	}
	else sort_rows(b->rows + first, b->count - first);
	if (within_any && b->count > 1) b->selected = 1;
	if (b->count == first)
		b->message = query.terms.len == 0 ? dd_string_cstr("This folder is empty")
		                                  : dd_string_cstr("Nothing here matches");
}

// ---- The answer ------------------------------------------------------------------------------------------------------------

static void layout_answer(dd_packer* p, const void* draft)
{
	const rt_answer_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(rt_answer_head), 8);
	const dd_ref message = dd_pack_string(p, d->message);
	const dd_span rows = dd_pack_array(p, d->count, sizeof(rt_quick_row), _Alignof(rt_quick_row));
	rt_quick_row* out = dd_packer_records(p, rows);
	for (size_t i = 0; i < d->count; ++i)
	{
		const rt_draft* r = &d->rows[i];
		const dd_ref label = dd_pack_string(p, r->label);
		const dd_ref description = dd_pack_string(p, r->description);
		const dd_ref right = dd_pack_string(p, r->right);
		const dd_ref path = dd_pack_string(p, r->path);
		const dd_ref section = dd_pack_string(p, r->section);
		const dd_ref edit_text = dd_pack_string(p, r->edit_text);
		const dd_span spans = r->span_count != 0
		                          ? dd_pack_array(p, r->span_count, sizeof(rt_quick_span), _Alignof(rt_quick_span))
		                          : (dd_span){0, 0};
		if (out != NULL)
		{
			rt_quick_row* o = &out[i];
			o->label = label;
			o->description = description;
			o->right = right;
			o->path = path;
			o->section = section;
			o->edit_text = edit_text;
			o->spans = spans;
			o->spans_count = r->span_count;
			o->kind = r->kind;
			o->target = r->target;
			o->line = r->line;
			o->column = r->column;
			o->length = r->length;
			o->score = r->score;
			o->icon = r->icon;
			o->accept_on_enter = r->accept_on_enter;
			if (r->span_count != 0)
				memcpy(dd_packer_records(p, spans), r->spans, r->span_count * sizeof(rt_quick_span));
		}
	}
	rt_answer_head* h = dd_packer_at(p, head);
	if (h != NULL)
	{
		h->rows = rows;
		h->message = message;
		h->row_count = (uint32_t)d->count;
		h->query = d->query;
		h->selected = d->selected;
	}
}

static const rt_answer_head* answer_head(void)
{
	return (const rt_answer_head*)rt_state()->quick.answer;
}

// ---- The public contract ----------------------------------------------------------------------------------------------------

dd_status rt_quick_query(rt_address_prefix prefix, dd_string text, dd_string folder, uint32_t query_number)
{
	rt_quick_state* q = &rt_state()->quick;
	dd_status status = rt_quick_catalog_refresh();
	if (status != DD_OK)
	{
		return status;
	}
	const dd_arena_mark mark = dd_arena_save(&q->scratch);
	const dd_block* block = NULL;
	rt_draft* rows = (rt_draft*)dd_arena_alloc_uninit(&q->scratch, RT_QUICK_ROWS_MAX * sizeof(rt_draft),
	                                                  _Alignof(rt_draft));
	if (rows == NULL) status = DD_NO_MEMORY;
	else
	{
		rt_build b = {
			.arena = &q->scratch,
			.rows = rows,
			.count = 0,
			.cap = RT_QUICK_ROWS_MAX,
			.message = {0},
			.selected = -1,
		};
		switch (prefix)
		{
		case RT_PREFIX_COMMAND: command_rows(&b, text); break;
		case RT_PREFIX_LINE: line_rows(&b, text); break;
		case RT_PREFIX_SYMBOL: symbol_rows(&b, text); break;
		case RT_PREFIX_WORKSPACE_SYMBOL: workspace_rows(&b, text); break;
		case RT_PREFIX_DOCUMENT_TEXT: find_rows(&b, text); break;
		case RT_PREFIX_TEXT: text_rows(&b, text); break;
		case RT_PREFIX_RECENT_FOLDERS: recent_folder_rows(&b, text); break;
		case RT_PREFIX_FOLDER_PICK: folder_rows(&b, text, folder); break;
		case RT_PREFIX_FILE:
		case RT_PREFIX_HELP:
		case RT_PREFIX_ENTRY: file_rows(&b, text); break;
		}
		const rt_answer_draft draft = {
			.rows = b.rows,
			.count = b.count,
			.message = b.message,
			.query = query_number,
			.selected = b.selected,
		};
		block = rt_pack(layout_answer, &draft, RQAN_MAGIC, RQ_VERSION);
		if (block == NULL) status = DD_NO_MEMORY;
	}
	dd_arena_restore(&q->scratch, mark);
	if (status != DD_OK) return status;

	if (q->answer != NULL) rt_block_free(q->answer);
	q->answer = block;
	q->answered = query_number;
	q->query_number = query_number;
	rt_address_answer(query_number);
	return DD_OK;
}

const rt_quick_row* rt_quick_rows(size_t* count)
{
	const rt_answer_head* head = answer_head();
	if (head == NULL)
	{
		*count = 0;
		return NULL;
	}
	return dd_block_array(&head->header, head->rows, sizeof(rt_quick_row), _Alignof(rt_quick_row), count);
}

dd_string rt_quick_text(dd_ref ref)
{
	const rt_answer_head* head = answer_head();
	return head == NULL ? (dd_string){0} : dd_block_string(&head->header, ref);
}

dd_string rt_quick_message(void)
{
	const rt_answer_head* head = answer_head();
	return head == NULL ? (dd_string){0} : dd_block_string(&head->header, head->message);
}

void rt_quick_answer_info(uint32_t* query, int32_t* selected, dd_string* message)
{
	const rt_answer_head* head = answer_head();
	*query = head == NULL ? 0 : head->query;
	*selected = head == NULL ? -1 : head->selected;
	*message = rt_quick_message();
}

const rt_quick_span* rt_quick_spans(const rt_quick_row* row, size_t* count)
{
	const rt_answer_head* head = answer_head();
	*count = 0;
	if (head == NULL || row->spans_count == 0) return NULL;
	return dd_block_array(&head->header, row->spans, sizeof(rt_quick_span), _Alignof(rt_quick_span), count);
}

// An integer after the last colon of text, when that is all that follows it; rest receives the text before it.
static bool take_number(dd_string text, dd_string* rest, int64_t* value)
{
	size_t colon = text.len;
	while (colon > 0 && text.p[colon - 1] != ':') --colon;
	if (colon == 0 || colon >= text.len) return false;
	const dd_string digits = sub(text, colon);
	int64_t number = 0;
	if (!parse_int(digits, &number) || number > INT32_MAX || number < INT32_MIN) return false;
	*value = number;
	*rest = ld_string_sub(text, 0, colon - 1);
	return true;
}

void rt_quick_parse_position(dd_string text, dd_string* pattern, int32_t* line, int32_t* column)
{
	*pattern = text;
	*line = 0;
	*column = 0;
	dd_string rest = text;
	int64_t last = 0;
	if (!take_number(text, &rest, &last)) return;
	int64_t first = 0;
	dd_string before = rest;
	if (take_number(rest, &before, &first))
	{
		*line = (int32_t)first;
		*column = (int32_t)last;
	}
	else *line = (int32_t)last;
	*pattern = before;
}

void rt_quick_job_done(rt_ticket ticket, const dd_block* result)
{
	(void)ticket;
	if (result != NULL) rt_block_free(result);
}

size_t rt_quick_find_text(const dd_string* lines, size_t count, dd_string text, size_t limit, rt_quick_match* out)
{
	return find_matches(lines, count, text, limit, (rt_match*)out);
}

int32_t rt_quick_next_match(const rt_quick_match* matches, size_t count, txt_selection selection, bool forward)
{
	return next_match_index((const rt_match*)matches, count, selection, forward);
}

void rt_quick_free(void)
{
	rt_quick_state* q = &rt_state()->quick;
	if (q->catalog != NULL)
	{
		rt_block_free(q->catalog);
		q->catalog = NULL;
	}
	q->cataloged = false;
	if (q->answer != NULL)
	{
		rt_block_free(q->answer);
		q->answer = NULL;
	}
	dd_arena_free(&q->scratch);
	q->query_number = 0;
	q->answered = 0;
}
