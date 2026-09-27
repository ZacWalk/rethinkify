// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The document views: the editor, read-only text, Markdown, hex and Changes diff, as one view in
// RT_SLOT_DOCS. A reveal takes effect after binding. The clipboard and selection commands run on the active buffer.
#include "rt_docview.h"

#include "rt_address.h"
#include "rt_app.h"
#include "rt_changes.h"
#include "rt_chrome.h"
#include "rt_cparse.h"
#include "rt_code.h"
#include "rt_diffview.h"
#include "rt_doc.h"
#include "rt_find.h"
#include "rt_flow.h"
#include "rt_menu.h"
#include "rt_palette.h"
#include "rt_path.h"
#include "rt_resolve.h"
#include "rt_review.h"
#include "rt_settings.h"
#include "rt_tree.h"
#include "rt_ui.h"

#include "libdesktop/platform/clipboard.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/syntax.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
	RT_DOC_PAGE_EMPTY = 0,
	RT_DOC_PAGE_CODE = 1,
	RT_DOC_PAGE_MARKDOWN = 2,
	RT_DOC_PAGE_HEX = 3,
	RT_DOC_PAGE_DIFF = 4,
	RT_DOC_PAGE_CSV = 5,
	RT_DOC_PAGE_FOLDER = 6,
};

// clang-format off
static const ui_def docview_def[] = {
	{.kind = UI_SWITCH, .children = 7, .id = RT_DOCVIEW_SWITCH, .grow = 1, .state = offsetof(rt_docview_block, pages)},
	{.kind = UI_COLUMN, .children = 4, .id = RT_DOCVIEW_EMPTY, .grow = 1, .pad = 24, .gap = 12,
	 .state = offsetof(rt_docview_block, empty)},
	{.kind = UI_LABEL, .id = RT_DOCVIEW_EMPTY_HEADING, .style = UI_TEXT_HEADING,
	 .state = offsetof(rt_docview_block, empty_heading), .buffer = offsetof(rt_docview_block, empty_text),
	 .capacity = sizeof(((rt_docview_block*)0)->empty_text)},
	{.kind = UI_BUTTON, .id = RT_DOCVIEW_OPEN_FOLDER, .align = UI_ALIGN_START, .icon = RT_ICON_OPEN_FOLDER,
	 .text = DD_STR("Open Folder"), .command = RT_CMD_ID_BASE + RT_CMD_FILE_OPEN_FOLDER,
	 .state = offsetof(rt_docview_block, open_folder)},
	{.kind = UI_LABEL, .id = RT_DOCVIEW_RECENT_HEADING, .style = UI_TEXT_MUTED, .text = DD_STR("Recent folders"),
	 .state = offsetof(rt_docview_block, recent_heading), .flags = UI_HIDDEN},
	{.kind = UI_LIST, .id = RT_DOCVIEW_RECENT, .grow = 1, .text = DD_STR("Recent folders"),
	 .state = offsetof(rt_docview_block, recent), .flags = UI_LIST_LINKS | UI_HIDDEN},
	{.kind = UI_COLUMN, .children = 2, .id = RT_DOCVIEW_CODE_PAGE, .grow = 1, .state = offsetof(rt_docview_block, code_page)},
	{.kind = UI_COLUMN, .children = 1, .id = RT_DOCVIEW_SCOPE_STRIP, .height = 25,
	 .state = offsetof(rt_docview_block, scope_strip), .flags = UI_HIDDEN},
	{.kind = UI_BUTTON, .id = RT_DOCVIEW_SCOPE, .grow = 1, .style = UI_BUTTON_LINK,
	 .state = offsetof(rt_docview_block, scope), .flags = UI_HIDDEN,
	 .buffer = offsetof(rt_docview_block, scope_text), .capacity = sizeof(((rt_docview_block*)0)->scope_text)},
	{.kind = UI_CODE, .id = RT_DOCVIEW_CODE, .grow = 1, .state = offsetof(rt_docview_block, code),
	 .buffer = offsetof(rt_docview_block, find_text), .capacity = sizeof(((rt_docview_block*)0)->find_text),
	 .text = DD_STR("Document")},
	{.kind = UI_MARKDOWN, .id = RT_DOCVIEW_MARKDOWN, .grow = 1, .state = offsetof(rt_docview_block, markdown),
	 .text = DD_STR("Markdown"), .flags = UI_FOCUSABLE},
	{.kind = UI_HEX, .id = RT_DOCVIEW_HEX, .grow = 1, .state = offsetof(rt_docview_block, hex),
	 .text = DD_STR("Hex")},
	{.kind = UI_DIFF, .id = RT_DOCVIEW_DIFF, .grow = 1, .state = offsetof(rt_docview_block, diff),
	 .text = DD_STR("Changes")},
	{.kind = UI_TABLE, .id = RT_DOCVIEW_CSV, .grow = 1, .state = offsetof(rt_docview_block, csv),
	 .text = DD_STR("CSV records")},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .pad = 12, .gap = 8},
	{.kind = UI_LABEL, .id = RT_DOCVIEW_FOLDER_HEADING, .style = UI_TEXT_HEADING,
	 .state = offsetof(rt_docview_block, folder_heading), .buffer = offsetof(rt_docview_block, folder_text),
	 .capacity = sizeof(((rt_docview_block*)0)->folder_text)},
	{.kind = UI_LIST, .id = RT_DOCVIEW_FOLDER_FILES, .grow = 1, .state = offsetof(rt_docview_block, folder_files),
	 .text = DD_STR("Changed files")},
};
// clang-format on

static rt_doc* active_doc(const rt_app* app)
{
	return rt_docs_active(&app->docs);
}

static dd_arena* scratch_arena(rt_app* app)
{
	if (app->docview.hooks.chunk_size == 0) dd_arena_init_growable(&app->docview.hooks, rt_alloc(), 16 * 1024);
	return &app->docview.hooks;
}

// The focused view is a text document, and it is the document pane's (the Changes view takes the pane when shown).
static bool text_focused(const rt_app* app)
{
	return app->flow.focus == RT_FOCUS_TEXT && active_doc(app) != NULL && !rt_changes_shown() &&
	       app->flow.changes_folder.len == 0;
}

// Typing changes the document: an editor, not Read, and a document the buffer lets change.
static bool editable_here(const rt_app* app, rt_doc* doc)
{
	return doc != NULL && app->flow.mode.content == RT_VIEW_EDIT_TEXT && !app->settings.navigate &&
	       txt_buffer_query_editable(rt_doc_buffer(doc));
}

static txt_buffer* focused_buffer(rt_app* app)
{
	return text_focused(app) ? rt_doc_buffer(active_doc(app)) : NULL;
}

static int range_order(const void* a, const void* b)
{
	const ui_text_range* l = a;
	const ui_text_range* r = b;
	if (l->from.y != r->from.y) return l->from.y < r->from.y ? -1 : 1;
	if (l->from.x != r->from.x) return l->from.x < r->from.x ? -1 : 1;
	if (l->to.y != r->to.y) return l->to.y < r->to.y ? -1 : 1;
	if (l->to.x != r->to.x) return l->to.x < r->to.x ? -1 : 1;
	return 0;
}

static size_t margin_lines(rt_range_view ranges, size_t line_count, ui_text_range* out)
{
	size_t n = 0;
	for (size_t i = 0; i < ranges.len; ++i)
	{
		const rt_line_range range = ranges.p[i];
		if (range.first < 0 || range.last < range.first) continue;
		for (size_t y = (size_t)range.first; y <= (size_t)range.last && y < line_count; ++y)
		{
			const txt_location at = {0, (int32_t)y};
			if (out != NULL) out[n] = (ui_text_range){.from = at, .to = at, .kind = UI_RANGE_CHANGED};
			++n;
		}
	}
	return n;
}

static dd_status doc_ranges(const rt_doc* doc, ui_document* out, dd_arena* arena)
{
	const txt_selection* matches = NULL;
	size_t match_count = 0;
	const dd_status found = rt_find_ranges(out->buffer, &matches, &match_count);
	if (found != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("document find highlights"), dd_status_name(found));
		match_count = 0;
	}

	const rt_changes_model* model = rt_changes_current();
	const bool compared = model != NULL && rt_path_compare(rt_changes_path(), rt_doc_path(doc)) == 0 &&
	                      (model->flags & (RT_CHANGES_GIT_FAILED | RT_CHANGES_BASELINE_NOT_TEXT)) == 0;
	const rt_range_view baseline = compared ? (rt_range_view){0} : rt_review_added_ranges(rt_doc_path(doc));
	const rt_range_view disk = compared ? (rt_range_view){0} : rt_doc_reloaded_ranges(doc);
	size_t changed_cap = 0;
	const size_t line_count = txt_buffer_line_count(out->buffer);
	if (!dd_add_size(margin_lines(baseline, line_count, NULL), margin_lines(disk, line_count, NULL), &changed_cap))
		return DD_LIMIT;
	if (compared) changed_cap = model->added;
	size_t total_cap = 0;
	if (!dd_add_size(match_count, changed_cap, &total_cap)) return DD_LIMIT;
	if (total_cap == 0) return DD_OK;

	ui_text_range* ranges = dd_arena_array(arena, total_cap, sizeof *ranges, _Alignof(ui_text_range));
	if (ranges == NULL) return DD_NO_MEMORY;

	size_t n = 0;
	for (size_t i = 0; i < match_count; ++i)
	{
		ranges[n++] = (ui_text_range){
			.from = matches[i].start,
			.to = matches[i].end,
			.kind = (uint32_t)UI_RANGE_MATCH,
			.value = (uint32_t)i + 1,
		};
	}
	// A zero-width range paints the gutter bar without tinting the source text.
	if (compared)
	{
		const rt_diff_rows rows = rt_state()->diff.rows;
		for (size_t i = 0; i < rows.len; ++i)
		{
			const rt_diff_row row = rows.p[i];
			if (row.kind == RT_DIFF_SAME || row.right < 0 || (size_t)row.right >= line_count) continue;
			ranges[n++] = (ui_text_range){.from = {0, row.right}, .to = {0, row.right}, .kind = UI_RANGE_CHANGED};
		}
	}
	n += margin_lines(baseline, line_count, ranges + n);
	n += margin_lines(disk, line_count, ranges + n);
	if (n > 1) qsort(ranges, n, sizeof *ranges, range_order);
	out->ranges = ranges;
	out->range_count = (uint32_t)n;
	return DD_OK;
}

static void bind_code(rt_app* app, rt_doc* doc, bool plain_csv)
{
	rt_docview_state* d = &app->docview;
	rt_docview_block* v = &d->view;
	const dd_string path = rt_doc_path(doc);
	const uint64_t key = rt_path_key(path);
	const rt_language lang = rt_code_language_of(path);
	txt_buffer* buffer = rt_doc_buffer(doc);

	ui_show(&v->view, RT_DOCVIEW_SCOPE_STRIP, app->flow.mode.content == RT_VIEW_EDIT_TEXT && lang != RT_LANG_NONE);

	dd_arena* arena = scratch_arena(app);
	dd_arena_restore(arena, (dd_arena_mark){0});

	ui_document document;
	memset(&document, 0, sizeof document);
	document.buffer = buffer;
	document.language = plain_csv ? (uint32_t)TXT_LANG_PLAIN : (uint32_t)rt_code_syntax_of(path);
	document.flags = UI_DOC_NUMBERS | UI_DOC_MINIMAP | UI_DOC_CURRENT;
	if (app->settings.word_wrap) document.flags |= UI_DOC_WRAP;
	if (txt_buffer_spell_check(buffer)) document.flags |= UI_DOC_SPELL;
	if (app->settings.navigate)
	{
		document.flags |= UI_DOC_NAVIGATE;
		if (!plain_csv && lang != RT_LANG_NONE) document.flags |= UI_DOC_QUERY_LINKS;
	}
	if (d->hover_key != 0)
	{
		d->hover_key = 0;
		rt_flow_invalidate(RT_INVALID_STATUS);
	}
	document.generation = d->doc_generation;

	if (editable_here(app, doc)) v->code.control.flags &= ~(uint32_t)UI_READ_ONLY;
	else v->code.control.flags |= (uint32_t)UI_READ_ONLY;
	v->code.zoom = (float)rt_flow_zoom_percent(RT_ZOOM_TEXT);

	const dd_status range_status = doc_ranges(doc, &document, arena);
	if (range_status != DD_OK)
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("document ranges"), dd_status_name(range_status));
	}
	const bool new_buffer = v->code.document.buffer != buffer || v->code.document.generation != document.generation;
	(void)ui_bind_document(&v->view, RT_DOCVIEW_CODE, document);
	if (d->reveal_key == key && d->reveal_at.y >= 0)
	{
		ui_reveal(&v->view, RT_DOCVIEW_CODE, (uint64_t)d->reveal_at.y + 1);
		d->reveal_key = 0;
	}
	else if (new_buffer) ui_reveal(&v->view, RT_DOCVIEW_CODE, (uint64_t)txt_buffer_cursor(buffer).y + 1);
}

static void bind_markdown(rt_app* app, rt_doc* doc)
{
	rt_docview_state* d = &app->docview;
	rt_docview_block* v = &d->view;
	txt_buffer* buffer = rt_doc_buffer(doc);
	if (d->md_arena.chunk_size == 0) dd_arena_init_growable(&d->md_arena, rt_alloc(), 16 * 1024);
	dd_arena_restore(&d->md_arena, (dd_arena_mark){0});
	size_t len = 0;
	const dd_status measured = txt_buffer_document(buffer, (dd_slice_u8){0}, &len);
	if (measured != DD_OK && measured != DD_TOO_SMALL) return;
	const dd_slice_u8 storage = dd_arena_bytes(&d->md_arena, len != 0 ? len : 1);
	if (storage.p == NULL) return;
	if (len != 0 && txt_buffer_document(buffer, storage, &len) != DD_OK) return;
	(void)ui_bind_text(&v->view, RT_DOCVIEW_MARKDOWN, dd_string_make(storage.p, len), ++d->md_generation);
}

static void bind_hex(rt_app* app, rt_doc* doc)
{
	rt_docview_state* d = &app->docview;
	rt_docview_block* v = &d->view;
	txt_buffer* buffer = rt_doc_buffer(doc);
	if (d->hex_arena.chunk_size == 0) dd_arena_init_growable(&d->hex_arena, rt_alloc(), 16 * 1024);
	dd_arena_restore(&d->hex_arena, (dd_arena_mark){0});
	const size_t lines = txt_buffer_line_count(buffer);
	size_t total = 0;
	for (size_t i = 0; i < lines; ++i)
	{
		if (!dd_add_size(total, txt_buffer_line(buffer, i).len, &total)) return;
	}
	const dd_slice_u8 storage = dd_arena_bytes(&d->hex_arena, total != 0 ? total : 1);
	if (storage.p == NULL) return;
	size_t at = 0;
	for (size_t i = 0; i < lines; ++i)
	{
		const dd_string line = txt_buffer_line(buffer, i);
		if (line.len != 0) memcpy(storage.p + at, line.p, line.len);
		at += line.len;
	}
	ui_bytes bytes;
	memset(&bytes, 0, sizeof bytes);
	bytes.bytes = dd_slice_u8_make(storage.p, total);
	bytes.row = 16;
	bytes.generation = ++d->hex_generation;
	(void)ui_bind_bytes(&v->view, RT_DOCVIEW_HEX, bytes);
}

static void clear_csv(rt_docview_state* d)
{
	dd_arena_free(&d->csv_arena);
	d->csv = (rt_csv){0};
	d->csv_prepared = false;
}

static dd_status prepare_csv(rt_docview_state* d, rt_doc* doc, uint32_t* line)
{
	if (rt_doc_is_truncated(doc)) return DD_LIMIT;
	txt_buffer* buffer = rt_doc_buffer(doc);
	size_t len = 0;
	dd_status st = txt_buffer_document(buffer, (dd_slice_u8){0}, &len);
	if (st != DD_OK && st != DD_TOO_SMALL) return st;
	if (len > RT_DOCUMENT_LOAD_MAX) return DD_LIMIT;
	dd_arena_init_growable(&d->csv_arena, rt_alloc(), 16 * 1024);
	dd_slice_u8 source = {0};
	if (len != 0)
	{
		source = dd_arena_bytes(&d->csv_arena, len);
		if (source.p == NULL) return DD_NO_MEMORY;
		st = txt_buffer_document(buffer, source, &len);
		if (st != DD_OK) return st;
	}
	return rt_csv_parse(&d->csv_arena, dd_string_make(source.p, len), &d->csv, line);
}

static void csv_problem(dd_status st, uint32_t line)
{
	if (st == DD_INVALID_ARGUMENT)
	{
		char message[112];
		(void)snprintf(message, sizeof message, "Malformed CSV record at line %" PRIu32 "; showing source text.",
		               line + 1);
		rt_chrome_set_message(dd_string_cstr(message));
	}
	else if (st == DD_TOO_LARGE)
		rt_chrome_set_message(dd_string_cstr("CSV has more than 32 columns; showing source text."));
	else if (st == DD_LIMIT)
		rt_chrome_set_message(dd_string_cstr("CSV is too large to preview as a table; showing source text."));
	else
	{
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("CSV preview"), dd_status_name(st));
		rt_chrome_set_message(dd_string_cstr("Could not show the CSV table; showing source text."));
	}
}

static dd_status bind_csv(rt_docview_state* d)
{
	d->csv_fields[0] = (ui_field){.at = offsetof(rt_csv_row, key), .use = UI_USE_KEY, .type = UI_TYPE_U64};
	d->csv_fields[1] = (ui_field){.at = offsetof(rt_csv_row, state), .use = UI_USE_STATE, .type = UI_TYPE_U8};
	for (uint32_t i = 0; i < d->csv.columns; ++i)
	{
		dd_string label = d->csv.headers[i];
		if (label.len == 0)
		{
			(void)snprintf(d->csv_headings[i], sizeof d->csv_headings[i], "Column %" PRIu32, i + 1);
			label = dd_string_cstr(d->csv_headings[i]);
		}
		d->csv_fields[i + 2] = (ui_field){
			.at = (uint32_t)(offsetof(rt_csv_row, cells) + i * sizeof(dd_string)),
			.use = UI_USE_COLUMN,
			.type = UI_TYPE_STRING,
			.width = 160,
			.text = label,
		};
	}
	const ui_binding binding = {
		.fields = d->csv_fields,
		.field_count = d->csv.columns + 2,
		.records = d->csv.rows,
		.count = d->csv.count,
		.stride = d->csv.stride != 0 ? d->csv.stride : sizeof(rt_csv_row),
	};
	return ui_bind(&d->view.view, RT_DOCVIEW_CSV, binding);
}

void rt_docview_init(void)
{
	rt_docview_block* v = &rt_state()->docview.view;
	v->view.def = docview_def;
	v->view.count = (uint32_t)(sizeof docview_def / sizeof docview_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("documents");
}

ui_view* rt_docview_view(void)
{
	return &rt_state()->docview.view.view;
}

static void bind_folder(rt_docview_state* d, dd_string folder)
{
	rt_docview_block* v = &d->view;
	dd_arena next;
	dd_arena_init_growable(&next, rt_alloc(), 16384);
	ui_binding binding = {0};
	bool incomplete;
	dd_status status = rt_tree_changes(folder, &next, &binding, &incomplete);
	if (status == DD_OK) status = ui_bind(&v->view, RT_DOCVIEW_FOLDER_FILES, binding);
	if (status != DD_OK)
	{
		ui_unbind(&v->view, RT_DOCVIEW_FOLDER_FILES);
		(void)snprintf(v->folder_text, sizeof v->folder_text, "Could not list changes");
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("List folder changes"), dd_status_name(status));
	}
	else if (incomplete && binding.count == 0)
		(void)snprintf(v->folder_text, sizeof v->folder_text, "Git status unavailable");
	else if (binding.count == 0) (void)snprintf(v->folder_text, sizeof v->folder_text, "No changes in this folder");
	else
		(void)snprintf(v->folder_text, sizeof v->folder_text, "%" PRIu32 " changed file%s%s", binding.count,
		               binding.count == 1 ? "" : "s", incomplete ? " (partial Git status)" : "");
	dd_arena_free(&d->folder_arena);
	d->folder_arena = next;
}

// The start of an empty view: what is missing, and the recent folders other than the open one.
static void bind_empty(rt_app* app)
{
	rt_docview_state* d = &app->docview;
	rt_docview_block* v = &d->view;
	const rt_text_list* folders = &app->session.recent_folders;
	const dd_string root = rt_flow_root();
	(void)snprintf(v->empty_text, sizeof v->empty_text, "%s", root.len != 0 ? "No file is open" : "No folder is open");

	dd_arena next;
	dd_arena_init_growable(&next, rt_alloc(), 4096);
	rt_side_record* rows = dd_arena_array(&next, folders->count + 1, sizeof *rows, _Alignof(rt_side_record));
	uint32_t count = 0;
	for (size_t i = 0; rows != NULL && i < folders->count; ++i)
	{
		const dd_string folder = rt_text_list_get(folders, i);
		if (folder.len == 0 || (root.len != 0 && rt_path_compare(folder, root) == 0)) continue;
		rows[count++] = (rt_side_record){.key = i + 1, .title = dd_arena_string(&next, folder), .icon = RT_ICON_FOLDER};
	}
	if (next.failed || ui_bind(&v->view, RT_DOCVIEW_RECENT, rt_file_binding(rows, count)) != DD_OK)
	{
		ui_unbind(&v->view, RT_DOCVIEW_RECENT);
		count = 0;
	}
	ui_show(&v->view, RT_DOCVIEW_RECENT_HEADING, count != 0);
	ui_show(&v->view, RT_DOCVIEW_RECENT, count != 0);
	dd_arena_free(&d->recent_arena);
	d->recent_arena = next;
}

static void open_folder_file(rt_app* app, uint64_t key)
{
	const ui_binding* binding = &app->docview.view.folder_files.items.binding;
	const rt_side_record* rows = binding->records;
	for (uint32_t i = 0; i < binding->count; ++i)
	{
		if (rows[i].key != key) continue;
		dd_arena tmp;
		dd_arena_init_growable(&tmp, rt_alloc(), 4096);
		dd_string path;
		if (rt_path_join(&tmp, app->flow.changes_folder, rows[i].title, &path) != DD_OK)
			rt_flow_message(dd_string_cstr("Could not open the changed file."));
		else if (rows[i].deleted)
		{
			rt_flow_record();
			(void)rt_changes_show(path, false);
		}
		else (void)rt_flow_open_path(path, 0, 0);
		dd_arena_free(&tmp);
		return;
	}
}

void rt_docview_sync(uint32_t bits)
{
	(void)bits;
	rt_app* app = rt_state();
	rt_docview_state* d = &app->docview;
	rt_docview_block* v = &d->view;
	rt_doc* doc = active_doc(app);
	const uint64_t key = doc != NULL ? rt_path_key(rt_doc_path(doc)) : 0;
	const uint64_t rev = doc != NULL ? txt_buffer_revision(rt_doc_buffer(doc)) : 0;
	const bool doc_changed = d->bound_doc != doc || d->bound_key != key;
	const bool text_changed = doc_changed || rev != d->bound_rev;
	if (text_changed)
	{
		d->bound_doc = doc;
		d->bound_key = key;
		d->bound_rev = rev;
		if (doc_changed) ++d->doc_generation;
		(void)rt_cparse_request();
	}

	uint32_t page = RT_DOC_PAGE_EMPTY;
	bool csv_parsed = false;
	if (app->flow.changes_folder.len != 0) page = RT_DOC_PAGE_FOLDER;
	else if (rt_changes_shown())
	{
		page = RT_DOC_PAGE_DIFF;
	}
	else if (doc != NULL)
	{
		switch (app->flow.mode.content)
		{
		case RT_VIEW_MARKDOWN: page = RT_DOC_PAGE_MARKDOWN; break;
		case RT_VIEW_HEX: page = RT_DOC_PAGE_HEX; break;
		case RT_VIEW_CSV:
			if (text_changed || !d->csv_prepared)
			{
				if (d->bound_page == RT_DOC_PAGE_CSV) ui_unbind(&v->view, RT_DOCVIEW_CSV);
				clear_csv(d);
				uint32_t line = 0;
				d->csv_status = prepare_csv(d, doc, &line);
				if (d->csv_status != DD_OK)
				{
					clear_csv(d);
					csv_problem(d->csv_status, line);
				}
				d->csv_prepared = true;
				csv_parsed = true;
			}
			page = d->csv_status == DD_OK ? RT_DOC_PAGE_CSV : RT_DOC_PAGE_CODE;
			break;
		case RT_VIEW_EDIT_TEXT:
		case RT_VIEW_NONE: page = RT_DOC_PAGE_CODE; break;
		}
	}

	v->pages.shown = page;
	if (!ui_view_shown(&v->view)) return;

	const bool page_changed = d->bound_page != page;
	if (page_changed)
	{
		if (d->bound_page == RT_DOC_PAGE_DIFF && !doc_changed && doc != NULL && d->reveal_key != key)
		{
			const int32_t line = rt_diffview_shown_line(key);
			if (line >= 0)
			{
				d->reveal_at = (txt_location){0, line};
				d->reveal_key = key;
			}
		}
		if (d->bound_page == RT_DOC_PAGE_CODE)
		{
			d->hover_key = 0;
			ui_unbind(&v->view, RT_DOCVIEW_CODE);
		}
		else if (d->bound_page == RT_DOC_PAGE_MARKDOWN) ui_unbind(&v->view, RT_DOCVIEW_MARKDOWN);
		else if (d->bound_page == RT_DOC_PAGE_HEX) ui_unbind(&v->view, RT_DOCVIEW_HEX);
		else if (d->bound_page == RT_DOC_PAGE_DIFF) ui_unbind(&v->view, RT_DOCVIEW_DIFF);
		else if (d->bound_page == RT_DOC_PAGE_CSV) ui_unbind(&v->view, RT_DOCVIEW_CSV);
		else if (d->bound_page == RT_DOC_PAGE_FOLDER)
		{
			ui_unbind(&v->view, RT_DOCVIEW_FOLDER_FILES);
			dd_arena_free(&d->folder_arena);
		}
		else if (d->bound_page == RT_DOC_PAGE_EMPTY)
		{
			ui_unbind(&v->view, RT_DOCVIEW_RECENT);
			dd_arena_free(&d->recent_arena);
		}
		d->bound_page = page;
		ui_update_view(&v->view); // the page needs its size before anything is revealed on it
		rt_flow_invalidate(RT_INVALID_TITLE);
	}
	if (app->flow.mode.content != RT_VIEW_CSV || page == RT_DOC_PAGE_DIFF || doc == NULL) clear_csv(d);

	switch (page)
	{
	case RT_DOC_PAGE_CODE: bind_code(app, doc, app->flow.mode.content == RT_VIEW_CSV); break;
	case RT_DOC_PAGE_MARKDOWN: bind_markdown(app, doc); break;
	case RT_DOC_PAGE_HEX: bind_hex(app, doc); break;
	case RT_DOC_PAGE_DIFF:
		rt_diffview_sync(&v->view, RT_DOCVIEW_DIFF);
		if (d->reveal_key == key) d->reveal_key = 0; // the changes took the line when it was asked for
		break;
	case RT_DOC_PAGE_FOLDER: bind_folder(d, app->flow.changes_folder); break;
	case RT_DOC_PAGE_CSV:
		if (page_changed || csv_parsed)
		{
			d->csv_status = bind_csv(d);
			if (d->csv_status != DD_OK)
			{
				csv_problem(d->csv_status, 0);
				page = v->pages.shown = d->bound_page = RT_DOC_PAGE_CODE;
				bind_code(app, doc, true);
				break;
			}
		}
		if (d->reveal_key == key && d->reveal_at.y >= 0)
		{
			ui_reveal(&v->view, RT_DOCVIEW_CSV, rt_csv_key_at_line(&d->csv, (uint32_t)d->reveal_at.y));
			d->reveal_key = 0;
		}
		break;
	case RT_DOC_PAGE_EMPTY:
	default: bind_empty(app); break;
	}
	ui_update_view(&v->view);
	if (page_changed && page == RT_DOC_PAGE_DIFF && app->flow.focus == RT_FOCUS_DIFF) rt_docview_focus();
	if ((d->focus_text || page_changed) && app->flow.focus == RT_FOCUS_TEXT) rt_docview_focus();
	d->focus_text = false;
	if (d->focus_page && page == RT_DOC_PAGE_DIFF)
	{
		if (app->address.open) rt_address_close();
		rt_docview_focus();
	}
	d->focus_page = false;
}

void rt_docview_focus(void)
{
	const rt_docview_state* d = &rt_state()->docview;
	uint32_t id = 0;
	switch (d->bound_page)
	{
	case RT_DOC_PAGE_CODE: id = RT_DOCVIEW_CODE; break;
	case RT_DOC_PAGE_MARKDOWN: id = RT_DOCVIEW_MARKDOWN; break;
	case RT_DOC_PAGE_HEX: id = RT_DOCVIEW_HEX; break;
	case RT_DOC_PAGE_CSV: id = RT_DOCVIEW_CSV; break;
	case RT_DOC_PAGE_DIFF: id = RT_DOCVIEW_DIFF; break;
	default: break;
	}
	if (id != 0) (void)ui_focus(&rt_state()->docview.view.view, id);
}

// The declarations that enclose a 0-based line, outermost first, as "outer > inner  (line 12)", and the innermost one's line.
static bool enclosing_scopes(const rt_doc* doc, const int32_t line, char* text, const size_t cap, int32_t* scope_line)
{
	*scope_line = -1;
	const dd_string path = rt_doc_path(doc);
	uint32_t file = 0;
	if (line <= 0 || path.len == 0 || rt_code_language_of(path) == RT_LANG_NONE || !rt_index_find_file(path, &file))
		return false;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	rt_symbol_view scopes = {NULL, 0};
	const dd_status status = rt_index_enclosing_all(file, (uint32_t)line, &scratch, &scopes);
	char tail[32];
	enum
	{
		TAIL_ROOM = sizeof tail
	};
	ld_string_buf b = ld_string_buf_make(dd_slice_u8_make((uint8_t*)text, cap - TAIL_ROOM));
	for (size_t i = 0; status == DD_OK && i < scopes.len; ++i)
	{
		if (scopes.p[i].line >= (uint32_t)line) continue;
		if (*scope_line >= 0) ld_string_buf_add(&b, dd_string_cstr(" \xE2\x80\xBA "));
		ld_string_buf_add(&b, rt_index_name(scopes.p[i].name));
		*scope_line = (int32_t)scopes.p[i].line;
	}
	dd_arena_free(&scratch);
	const size_t len = ld_string_buf_text(&b).len;
	(void)snprintf(text + len, cap - len, "  (line %d)", (int)*scope_line + 1);
	return *scope_line >= 0;
}

void rt_docview_sync_scope(void)
{
	rt_app* app = rt_state();
	rt_docview_state* d = &app->docview;
	rt_docview_block* v = &d->view;
	const rt_doc* doc = active_doc(app);
	if (!ui_view_shown(&v->view)) return;
	if (doc == NULL || d->bound_page != RT_DOC_PAGE_CODE || app->flow.mode.content != RT_VIEW_EDIT_TEXT)
	{
		if (d->scope_cached) ui_show(&v->view, RT_DOCVIEW_SCOPE, false);
		d->scope_cached = false;
		return;
	}
	const rt_input* index = rt_index_input();
	const dd_block* index_block = index != NULL ? index->block : NULL;
	const uint32_t top = v->code.first_line;
	if (d->scope_cached && d->scope_document == d->doc_generation && d->scope_revision == d->bound_rev &&
	    d->scope_top == top && d->scope_index == index_block && d->scope_overlay == app->symbols.symbols)
		return;

	d->scope_cached = true;
	d->scope_document = d->doc_generation;
	d->scope_revision = d->bound_rev;
	d->scope_top = top;
	d->scope_index = index_block;
	d->scope_overlay = app->symbols.symbols;
	char text[sizeof v->scope_text];
	const bool shown = enclosing_scopes(doc, (int32_t)top, text, sizeof text, &d->scope_line);
	if (shown) (void)ui_set_text(&v->view, RT_DOCVIEW_SCOPE, dd_string_cstr(text));
	ui_show(&v->view, RT_DOCVIEW_SCOPE, shown);
}

dd_string rt_docview_scope_text(void)
{
	const rt_docview_state* d = &rt_state()->docview;
	return ui_view_shown(&d->view.view) && d->scope_cached && d->scope_line >= 0 &&
	               (d->view.scope.control.flags & UI_HIDDEN) == 0
	           ? dd_string_cstr(d->view.scope_text)
	           : (dd_string){0};
}

bool rt_docview_csv_preview(void)
{
	return rt_state()->docview.bound_page == RT_DOC_PAGE_CSV;
}

static bool starts_with(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && memcmp(text.p, prefix, n) == 0;
}

// A Markdown link: a web address opens in the browser, and any other target is a file beside the document.
static void open_link(rt_app* app, dd_string target, uint16_t via)
{
	if (target.len == 0) return;
	if (starts_with(target, "http://") || starts_with(target, "https://"))
	{
		if (via == UI_VIA_AGENT && !ui_agent_allows(&app->agent.allow, UI_AGENT_TIER_LAUNCH))
		{
			rt_chrome_set_message(dd_string_cstr("A web page needs the launch tier: -mcp-allow:launch"));
			return;
		}
		dd_error error;
		memset(&error, 0, sizeof error);
		(void)sys_open_url(target, &error);
		return;
	}
	dd_arena* arena = scratch_arena(app);
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_string joined = dd_string_make(NULL, 0);
	rt_doc* doc = active_doc(app);
	if (doc != NULL && rt_path_join(arena, rt_path_parent(rt_doc_path(doc)), target, &joined) == DD_OK)
		(void)rt_flow_open_path(joined, -1, -1);
	dd_arena_restore(arena, mark);
}

uint32_t rt_docview_fn(void* app_ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app_ctx;
	rt_app* app = rt_state();
	if (e->type == UI_EV_OPENED)
	{
		rt_flow_invalidate(RT_INVALID_DOCUMENT);
		return UI_DONE;
	}
	if (e->type == UI_EV_CLOSED)
	{
		app->docview.view.code.document = (ui_document){0};
		app->docview.hover_key = 0;
		rt_diffview_free();
		dd_arena_free(&app->docview.md_arena);
		dd_arena_free(&app->docview.hex_arena);
		dd_arena_free(&app->docview.folder_arena);
		dd_arena_free(&app->docview.recent_arena);
		clear_csv(&app->docview);
		dd_arena_free(&app->docview.hooks);
		app->docview.scope_cached = false;
		app->docview.bound_doc = NULL;
		app->docview.bound_page = RT_DOC_PAGE_EMPTY;
		return rt_ui_common(view, e, reply);
	}
	if (e->id == RT_DOCVIEW_FOLDER_FILES && app->flow.changes_folder.len != 0 &&
	    (e->type == UI_EV_SELECT || e->type == UI_EV_OPEN))
	{
		open_folder_file(app, e->type == UI_EV_SELECT && e->in.selection.focus != 0 ? e->in.selection.focus : e->item);
		return UI_DONE;
	}
	if (e->id == RT_DOCVIEW_RECENT && e->type == UI_EV_OPEN)
	{
		if (e->item != 0)
			(void)rt_flow_open_folder(rt_text_list_get(&app->session.recent_folders, (size_t)e->item - 1));
		return UI_DONE;
	}
	if (e->type == UI_EV_FOCUS && e->in.value == 1)
	{
		if (e->id == RT_DOCVIEW_DIFF)
		{
			rt_flow_set_focus(RT_FOCUS_DIFF);
		}
		else if (e->id == RT_DOCVIEW_CODE || e->id == RT_DOCVIEW_MARKDOWN || e->id == RT_DOCVIEW_HEX ||
		         e->id == RT_DOCVIEW_CSV || e->id == RT_DOCVIEW_SCOPE)
		{
			app->flow.focus = RT_FOCUS_TEXT;
			app->flow.last_focus = RT_FOCUS_TEXT;
			app->flow.zoom = RT_ZOOM_TEXT;
		}
	}
	if (e->id == RT_DOCVIEW_DIFF)
	{
		const uint32_t heard = rt_diffview_event(view, e, reply);
		if (heard != UI_DEFAULT) return heard;
		return rt_ui_common(view, e, reply);
	}
	if (e->id == RT_DOCVIEW_MARKDOWN)
	{
		if (e->type == UI_EV_LINK)
		{
			open_link(app, e->in.text, e->via);
			return UI_DONE;
		}
		if (e->type == UI_EV_CONTEXT)
		{
			rt_flow_set_focus(RT_FOCUS_TEXT);
			rt_menu_open_context(RT_VIEW_MARKDOWN, e->in.point);
			return UI_DONE;
		}
	}
	if (e->id == RT_DOCVIEW_HEX && e->type == UI_EV_CONTEXT)
	{
		rt_flow_set_focus(RT_FOCUS_TEXT);
		rt_menu_open_context(RT_VIEW_HEX, e->in.point);
		return UI_DONE;
	}
	if (e->id == RT_DOCVIEW_CSV)
	{
		if (e->type == UI_EV_SELECT)
		{
			rt_flow_invalidate(RT_INVALID_STATUS);
			return UI_DONE;
		}
		if (e->type == UI_EV_CONTEXT)
		{
			rt_flow_set_focus(RT_FOCUS_TEXT);
			rt_menu_open_context(RT_VIEW_CSV, e->in.point);
			return UI_DONE;
		}
	}
	if (e->id == RT_DOCVIEW_SCOPE && e->type == UI_EV_PRESS)
	{
		rt_doc* doc = active_doc(app);
		if (doc != NULL && rt_docview_scope_text().len != 0)
		{
			if (rt_flow_open_path(rt_doc_path(doc), app->docview.scope_line, 0) == DD_OK)
				rt_flow_set_focus(RT_FOCUS_TEXT);
			else rt_chrome_set_message(dd_string_cstr("Could not go to the enclosing declaration."));
		}
		return UI_DONE;
	}
	if (e->id == RT_DOCVIEW_CODE)
	{
		switch (e->type)
		{
		case UI_EV_CHANGE:
			if (e->item == 0)
			{
				(void)rt_find_set(e->in.text);
				return UI_DONE;
			}
			app->docview.bound_rev = active_doc(app) != NULL ? txt_buffer_revision(rt_doc_buffer(active_doc(app))) : 0;
			(void)rt_cparse_request();
			rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
			return UI_DONE;
		case UI_EV_SELECT: rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_STATUS); return UI_DONE;
		case UI_Q_CODE_LINK:
		{
			rt_doc* doc = active_doc(app);
			txt_selection span;
			bool passive = false;
			const uint32_t style = e->in.code_link.style;
			const bool name = style == TXT_STYLE_CODE_IDENTIFIER || style == TXT_STYLE_CODE_TYPE ||
			                  style == TXT_STYLE_CODE_FUNCTION || style == TXT_STYLE_CODE_CONSTANT;
			if (doc != NULL && app->settings.navigate && app->flow.mode.content == RT_VIEW_EDIT_TEXT &&
			    (name || (style != TXT_STYLE_CODE_COMMENT && rt_code_language_of(rt_doc_path(doc)) == RT_LANG_CPP)) &&
			    rt_resolve_link_at(rt_doc_buffer(doc), e->in.code_link.at, &span, &passive))
			{
				ui_reply_code_link(reply, span);
				if (passive) ui_reply_bool(reply, false);
				return UI_ANSWERED;
			}
			return UI_DEFAULT;
		}
		case UI_EV_CODE_LINK_HOVER:
		{
			rt_doc* doc = active_doc(app);
			app->docview.hover_key = e->in.value != 0 && doc != NULL ? rt_path_key(rt_doc_path(doc)) : 0;
			rt_flow_invalidate(RT_INVALID_STATUS);
			return UI_DONE;
		}
		case UI_EV_LINK:
			if (app->settings.navigate && e->item == 0 && active_doc(app) != NULL)
			{
				rt_flow_set_focus(RT_FOCUS_TEXT);
				(void)rt_resolve_follow_link();
				return UI_DONE;
			}
			return UI_DEFAULT;
		case UI_EV_CONTEXT:
			rt_flow_set_focus(RT_FOCUS_TEXT);
			rt_menu_open_context(app->flow.mode.content, e->in.point);
			return UI_DONE;
		case UI_EV_VIEW: rt_flow_invalidate(RT_INVALID_STATUS | RT_INVALID_TITLE); return UI_DONE;
		default: break;
		}
	}
	return rt_ui_common(view, e, reply);
}

int32_t rt_docview_current_line(void)
{
	rt_app* app = rt_state();
	const rt_docview_state* d = &app->docview;
	rt_doc* doc = active_doc(app);
	if (doc == NULL) return -1;
	if (rt_changes_shown())
	{
		int32_t line = rt_diffview_shown_line(rt_path_key(rt_doc_path(doc)));
		if (line < 0) line = rt_diffview_line();
		if (line >= 0) return line;
	}
	const int32_t caret = txt_buffer_cursor(rt_doc_buffer(doc)).y;
	const ui_code_state* code = &d->view.code;
	if (rt_changes_shown() || !ui_view_shown(&d->view.view) || d->bound_page != RT_DOC_PAGE_CODE ||
	    d->bound_doc != doc || code->lines_shown == 0)
		return caret;
	// A line asked for and not painted yet is where the reader is going, whatever still shows
	if (d->reveal_key == rt_path_key(rt_doc_path(doc)) && d->reveal_at.y >= 0) return d->reveal_at.y;
	const int64_t first = code->first_line;
	return caret >= first && caret < first + code->lines_shown ? caret : (int32_t)first;
}

void rt_docview_reveal(int32_t line)
{
	rt_app* app = rt_state();
	rt_doc* doc = active_doc(app);
	if (doc == NULL || line < 0) return;
	txt_buffer* buffer = rt_doc_buffer(doc);
	const size_t count = txt_buffer_line_count(buffer);
	if (count == 0) return;
	if ((size_t)line >= count) line = (int32_t)count - 1;
	const txt_location caret = txt_buffer_cursor(buffer);
	app->docview.reveal_at = caret.y == line ? caret : (txt_location){0, line};
	app->docview.reveal_key = rt_path_key(rt_doc_path(doc));
	app->docview.reveal_ticket += 1;
	if (ui_view_shown(&app->docview.view.view) && app->docview.bound_doc == doc &&
	    app->docview.bound_page == RT_DOC_PAGE_CODE)
	{
		ui_reveal(&app->docview.view.view, RT_DOCVIEW_CODE, (uint64_t)line + 1);
	}
	else if (rt_changes_shown() && rt_path_compare(rt_changes_path(), rt_doc_path(doc)) == 0) rt_diffview_reveal(line);
	rt_flow_invalidate(RT_INVALID_DOCUMENT);
}

dd_string rt_docview_hover_text(void)
{
	const rt_app* app = rt_state();
	rt_doc* doc = active_doc(app);
	if (app->docview.hover_key == 0 || !app->settings.navigate || app->flow.mode.content != RT_VIEW_EDIT_TEXT ||
	    rt_changes_shown() || doc == NULL || app->docview.hover_key != rt_path_key(rt_doc_path(doc)))
	{
		return (dd_string){0};
	}
	return rt_resolve_link_description(rt_doc_buffer(doc));
}

bool rt_docview_can_copy(void)
{
	rt_app* app = rt_state();
	if (text_focused(app) && app->docview.bound_page == RT_DOC_PAGE_CSV)
		return app->docview.view.csv.items.selected != 0;
	txt_buffer* buffer = focused_buffer(app);
	return buffer != NULL && txt_buffer_has_selection(buffer);
}

bool rt_docview_can_cut(void)
{
	rt_app* app = rt_state();
	txt_buffer* buffer = focused_buffer(app);
	return buffer != NULL && editable_here(app, active_doc(app)) && txt_buffer_has_selection(buffer);
}

bool rt_docview_can_paste(void)
{
	rt_app* app = rt_state();
	txt_buffer* buffer = focused_buffer(app);
	return buffer != NULL && editable_here(app, active_doc(app)) && (pf_clipboard_formats() & PF_CLIP_TEXT) != 0;
}

bool rt_docview_can_delete(void)
{
	return rt_docview_can_cut();
}

bool rt_docview_editable(void)
{
	rt_app* app = rt_state();
	return editable_here(app, active_doc(app));
}

static bool copy_csv(rt_app* app)
{
	const rt_csv* csv = &app->docview.csv;
	if (app->docview.view.csv.items.selected == 0) return false;
	dd_arena* arena = scratch_arena(app);
	const dd_arena_mark mark = dd_arena_save(arena);
	size_t size = 0;
	for (uint32_t i = 0; i < csv->count; ++i)
	{
		const rt_csv_row* row = rt_csv_at(csv, i);
		if ((row->state & UI_ITEM_SELECTED) != 0) size += row->raw.len + 1;
	}
	const dd_slice_u8 out = dd_arena_bytes(arena, size);
	dd_status st = DD_NO_MEMORY;
	if (out.p != NULL)
	{
		size_t at = 0;
		bool first = true;
		for (uint32_t i = 0; i < csv->count; ++i)
		{
			const rt_csv_row* row = rt_csv_at(csv, i);
			if ((row->state & UI_ITEM_SELECTED) == 0) continue;
			if (!first) out.p[at++] = '\n';
			first = false;
			memcpy(out.p + at, row->raw.p, row->raw.len);
			at += row->raw.len;
		}
		const pf_clip_data data = {.text = dd_string_make(out.p, at)};
		st = pf_clipboard_set(&data);
	}
	dd_arena_restore(arena, mark);
	if (st != DD_OK) rt_chrome_set_message(dd_string_cstr("Could not copy the selected CSV records."));
	return st == DD_OK;
}

bool rt_docview_copy(void)
{
	rt_app* app = rt_state();
	if (text_focused(app) && app->docview.bound_page == RT_DOC_PAGE_CSV) return copy_csv(app);
	txt_buffer* buffer = focused_buffer(app);
	if (buffer == NULL || !txt_buffer_has_selection(buffer)) return false;
	dd_arena* arena = scratch_arena(app);
	const dd_arena_mark mark = dd_arena_save(arena);
	size_t len = 0;
	dd_status st = txt_buffer_copy(buffer, (dd_slice_u8){0}, &len);
	if (st == DD_OK || st == DD_TOO_SMALL)
	{
		const dd_slice_u8 out = dd_arena_bytes(arena, len != 0 ? len : 1);
		st = out.p != NULL ? DD_OK : DD_NO_MEMORY;
		if (st == DD_OK && len != 0) st = txt_buffer_copy(buffer, out, &len);
		if (st == DD_OK)
		{
			pf_clip_data data;
			memset(&data, 0, sizeof data);
			data.text = dd_string_make(out.p, len);
			st = pf_clipboard_set(&data);
		}
	}
	dd_arena_restore(arena, mark);
	return st == DD_OK;
}

bool rt_docview_cut(void)
{
	rt_app* app = rt_state();
	if (!rt_docview_can_cut()) return false;
	txt_buffer* buffer = focused_buffer(app);
	dd_arena* arena = scratch_arena(app);
	const dd_arena_mark mark = dd_arena_save(arena);
	size_t len = 0;
	dd_status st = txt_buffer_edit_cut(buffer, (dd_slice_u8){0}, &len);
	if (st == DD_OK || st == DD_TOO_SMALL)
	{
		const dd_slice_u8 out = dd_arena_bytes(arena, len != 0 ? len : 1);
		st = out.p != NULL ? DD_OK : DD_NO_MEMORY;
		if (st == DD_OK && len != 0) st = txt_buffer_edit_cut(buffer, out, &len);
		if (st == DD_OK)
		{
			pf_clip_data data;
			memset(&data, 0, sizeof data);
			data.text = dd_string_make(out.p, len);
			st = pf_clipboard_set(&data);
		}
	}
	dd_arena_restore(arena, mark);
	if (st == DD_OK) (void)rt_cparse_request();
	return st == DD_OK;
}

bool rt_docview_paste(void)
{
	rt_app* app = rt_state();
	if (!rt_docview_can_paste()) return false;
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = rt_alloc();
	const pf_text_block* block = NULL;
	dd_status st = pf_clipboard_text(&pack, &block);
	if (st == DD_OK && block != NULL)
	{
		st = txt_buffer_edit_paste(focused_buffer(app), pf_text_string(block));
	}
	if (pack.allocated && block != NULL) dd_block_free(&block->header, rt_alloc());
	if (st == DD_OK) (void)rt_cparse_request();
	return st == DD_OK;
}

void rt_docview_select_all(void)
{
	rt_app* app = rt_state();
	if (app->docview.bound_page == RT_DOC_PAGE_CSV) return; // The focused table handles UI_CMD_SELECT_ALL.
	txt_buffer* buffer = focused_buffer(app);
	if (buffer != NULL) txt_buffer_select(buffer, txt_buffer_all(buffer));
}

bool rt_docview_delete(void)
{
	if (!rt_docview_can_delete()) return false;
	const dd_status st = txt_buffer_edit_delete(focused_buffer(rt_state()));
	if (st == DD_OK) (void)rt_cparse_request();
	return st == DD_OK;
}

void rt_docview_toggle_word_wrap(void)
{
	rt_app* app = rt_state();
	app->settings.word_wrap = !app->settings.word_wrap;
	rt_flow_invalidate(RT_INVALID_DOCUMENT);
}

// An identifier byte: a letter, a digit, an underscore, or a byte of a non-ASCII letter (its UTF-8 continuation or lead).
static bool is_word_byte(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

bool rt_docview_word_at(txt_buffer* buffer, dd_string* name)
{
	const txt_location at = txt_buffer_cursor(buffer);
	if (at.y < 0 || (size_t)at.y >= txt_buffer_line_count(buffer) || at.x < 0) return false;
	const dd_string line = txt_buffer_line(buffer, (size_t)at.y);
	size_t start = (size_t)at.x > line.len ? line.len : (size_t)at.x;
	size_t end = start;
	while (start > 0 && is_word_byte(line.p[start - 1])) --start;
	while (end < line.len && is_word_byte(line.p[end])) ++end;
	if (end == start) return false;
	*name = ld_string_sub(line, start, end - start);
	return true;
}

bool rt_docview_name_at_caret(dd_string* name)
{
	rt_doc* doc = active_doc(rt_state());
	if (doc == NULL) return false;
	return rt_docview_word_at(rt_doc_buffer(doc), name);
}

bool rt_docview_search_term(dd_string* term)
{
	rt_doc* doc = active_doc(rt_state());
	if (doc == NULL) return false;
	txt_buffer* buffer = rt_doc_buffer(doc);
	if (txt_buffer_has_selection(buffer))
	{
		const txt_selection sel = txt_buffer_selection(buffer);
		if (sel.start.y == sel.end.y && sel.start.y >= 0 && (size_t)sel.start.y < txt_buffer_line_count(buffer) &&
		    sel.start.x >= 0 && sel.end.x > sel.start.x)
		{
			const dd_string line = txt_buffer_line(buffer, (size_t)sel.start.y);
			const size_t end = (size_t)sel.end.x <= line.len ? (size_t)sel.end.x : line.len;
			if (end > (size_t)sel.start.x)
			{
				*term = ld_string_sub(line, (size_t)sel.start.x, end - (size_t)sel.start.x);
				return true;
			}
		}
	}
	return rt_docview_word_at(buffer, term);
}
