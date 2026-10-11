// This file is part of Rethinkify.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

#include "rt_history.h"
#include "rt_app.h"
#include "rt_code.h"
#include "rt_icons.h"
#include "rt_palette.h"
#include "rt_path.h"
#include "rt_ui.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/text/syntax.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	HISTORY_HEADING = RT_ACT_HISTORY + 1,
	HISTORY_COUNT,
	HISTORY_LIST,
	HISTORY_MORE,
	HISTORY_SUBJECT,
	HISTORY_HASH,
	HISTORY_ADDED,
	HISTORY_REMOVED,
	HISTORY_CODE,
	HISTORY_PAGE = 200,
};

enum
{
	FIELD_KEY = 1,
	FIELD_TITLE,
	FIELD_SUBTITLE,
	FIELD_BADGE,
	FIELD_ICON,
	FIELD_COLOR,
	FIELD_STATE,
};

// clang-format off
static const ui_def list_def[] = {
	{.kind = UI_COLUMN, .children = 4, .flags = UI_PANEL, .state = offsetof(rt_history_list, panel)},
	{.kind = UI_ROW, .children = 2, .height = 38, .pad_x = 12, .gap = 8,
	 .flags = UI_CHROME, .state = offsetof(rt_history_list, header)},
	{.kind = UI_LABEL, .id = HISTORY_HEADING, .grow = 1, .style = UI_TEXT_STRONG,
	 .state = offsetof(rt_history_list, heading), .buffer = offsetof(rt_history_list, title),
	 .capacity = sizeof(((rt_history_list*)0)->title)},
	{.kind = UI_LABEL, .id = HISTORY_COUNT, .style = UI_TEXT_BADGE, .flags = UI_HIDDEN,
	 .state = offsetof(rt_history_list, count_label), .buffer = offsetof(rt_history_list, count_text),
	 .capacity = sizeof(((rt_history_list*)0)->count_text)},
	{.kind = UI_SEPARATOR, .state = offsetof(rt_history_list, rule)},
	{.kind = UI_LIST, .id = HISTORY_LIST, .grow = 1, .flags = UI_SCROLL_SPLIT_RAIL,
	 .state = offsetof(rt_history_list, list)},
	{.kind = UI_BUTTON, .id = HISTORY_MORE, .height = 36, .style = UI_BUTTON_FLAT, .flags = UI_HIDDEN | UI_FOCUSABLE,
	 .text = DD_STR("Load older commits"), .state = offsetof(rt_history_list, more)},
};

static const ui_def patch_def[] = {
	{.kind = UI_COLUMN, .children = 3},
	{.kind = UI_COLUMN, .children = 2, .pad_x = 12, .pad_y = 8, .gap = 4, .flags = UI_PANEL,
	 .state = offsetof(rt_history_patch, header)},
	{.kind = UI_LABEL, .id = HISTORY_SUBJECT, .style = UI_TEXT_STRONG, .flags = UI_WRAP,
	 .state = offsetof(rt_history_patch, subject), .buffer = offsetof(rt_history_patch, comment),
	 .capacity = sizeof(((rt_history_patch*)0)->comment)},
	{.kind = UI_ROW, .children = 4, .gap = 10},
	{.kind = UI_LABEL, .id = HISTORY_HASH, .style = UI_TEXT_CODE, .flags = UI_HIDDEN,
	 .state = offsetof(rt_history_patch, hash_label), .buffer = offsetof(rt_history_patch, hash_text),
	 .capacity = sizeof(((rt_history_patch*)0)->hash_text)},
	{.kind = UI_LABEL, .id = HISTORY_HEADING, .grow = 1, .style = UI_TEXT_MUTED,
	 .state = offsetof(rt_history_patch, heading), .buffer = offsetof(rt_history_patch, title),
	 .capacity = sizeof(((rt_history_patch*)0)->title)},
	{.kind = UI_LABEL, .id = HISTORY_ADDED, .style = UI_TEXT_CODE, .flags = UI_HIDDEN,
	 .state = offsetof(rt_history_patch, added_label), .buffer = offsetof(rt_history_patch, added_text),
	 .capacity = sizeof(((rt_history_patch*)0)->added_text)},
	{.kind = UI_LABEL, .id = HISTORY_REMOVED, .style = UI_TEXT_CODE, .flags = UI_HIDDEN,
	 .state = offsetof(rt_history_patch, removed_label), .buffer = offsetof(rt_history_patch, removed_text),
	 .capacity = sizeof(((rt_history_patch*)0)->removed_text)},
	{.kind = UI_SEPARATOR, .state = offsetof(rt_history_patch, rule)},
	{.kind = UI_CODE, .id = HISTORY_CODE, .grow = 1, .text = DD_STR("Commit diff"),
	 .state = offsetof(rt_history_patch, code), .buffer = offsetof(rt_history_patch, find),
	 .capacity = sizeof(((rt_history_patch*)0)->find)},
};

typedef struct history_row
{
	uint64_t key;
	dd_string title;
	dd_string subtitle;
	dd_string badge;
	uint32_t icon;
	ui_color color;
	uint8_t state;
} history_row;

static const ui_field fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(history_row, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(history_row, title)},
	{.use = UI_USE_SUBTITLE, .type = UI_TYPE_STRING, .at = offsetof(history_row, subtitle)},
	{.use = UI_USE_BADGE, .type = UI_TYPE_STRING, .at = offsetof(history_row, badge)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(history_row, icon)},
	{.use = UI_USE_COLOR, .type = UI_TYPE_COLOR, .at = offsetof(history_row, color)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(history_row, state)},
};

static const ui_def commit_row_def[] = {
	{.kind = UI_ROW, .children = 2, .pad_x = 10, .pad_y = 6, .gap = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ICON, .style = UI_ICON_RECORD, .field = FIELD_ICON},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = 2, .align = UI_ALIGN_STRETCH},
	{.kind = UI_LABEL, .field = FIELD_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .field = FIELD_SUBTITLE},
};

static const ui_def file_row_def[] = {
	{.kind = UI_ROW, .children = 2, .pad_x = 10, .pad_y = 5, .gap = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = 2, .align = UI_ALIGN_STRETCH},
	{.kind = UI_LABEL, .field = FIELD_TITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_SMALL, .field = FIELD_SUBTITLE},
	{.kind = UI_LABEL, .style = UI_TEXT_BADGE, .align = UI_JUSTIFY_END, .field = FIELD_BADGE},
};

static const ui_template commit_template = {
	commit_row_def, (uint32_t)(sizeof commit_row_def / sizeof commit_row_def[0]), 0, 0};
static const ui_template file_template = {
	file_row_def, (uint32_t)(sizeof file_row_def / sizeof file_row_def[0]), 0, 0};
// clang-format on

typedef struct history_source
{
	dd_ref name;
	dd_ref path;
} history_source;

typedef struct history_request
{
	dd_block block;
	rt_history_step step;
	uint32_t limit;
	dd_ref git;
	dd_span repos;
	dd_ref repo;
	dd_ref hash;
	dd_ref path;
	dd_ref old_path;
} history_request;

static const rt_git_entry* selected_commit(const rt_history_state* s)
{
	size_t count = 0;
	const rt_git_entry* rows = rt_git_entries(s->commits.data, &count);
	return s->commits.selected < count ? &rows[s->commits.selected] : NULL;
}

static const rt_git_file* selected_file(const rt_history_state* s)
{
	size_t count = 0;
	const rt_git_file* rows = rt_git_files(s->files.data, &count);
	return s->files.selected < count ? &rows[s->files.selected] : NULL;
}

static ui_color status_color(char code)
{
	switch (code)
	{
	case 'A': return rt_rgb(90, 207, 146);
	case 'M': return rt_level_colour(1);
	case 'D': return rt_rgb(255, 126, 128);
	case 'R':
	case 'C': return rt_palette_current()->accent;
	default: return rt_level_colour(0);
	}
}

// One deterministic muted-vibrant hue per repository so cross-repository timelines distinguish repos at a glance.
static ui_color repo_color(dd_string name)
{
	static const ui_color hues[] = {
		UINT32_C(0xFFEE9654), // sky blue (accent)
		UINT32_C(0xFF92CF5A), // mint green
		UINT32_C(0xFF48ACEC), // warm amber
		UINT32_C(0xFFD890B8), // soft orchid
		UINT32_C(0xFFD4C458), // teal cyan
		UINT32_C(0xFF8088F0), // soft coral
	};
	const rt_workspace_state* ws = &rt_state()->workspace;
	if (ws->repo_count <= 1) return hues[0];
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < name.len; ++i) h = (h ^ name.p[i]) * 16777619u;
	return hues[h % (sizeof hues / sizeof hues[0])];
}

static void show_if_open(ui_view* view, uint32_t id, bool shown)
{
	if (ui_view_shown(view)) ui_show(view, id, shown);
}

static void set_count(rt_history_list* list, size_t count, bool has_count)
{
	if (has_count) (void)snprintf(list->count_text, sizeof list->count_text, "%zu", count);
	else list->count_text[0] = '\0';
	show_if_open(&list->view, HISTORY_COUNT, has_count);
}

static void set_patch_stats(rt_history_patch* p, uint32_t added, uint32_t removed, bool shown)
{
	if (shown && added != 0) (void)snprintf(p->added_text, sizeof p->added_text, "+%" PRIu32, added);
	else p->added_text[0] = '\0';
	if (shown && removed != 0) (void)snprintf(p->removed_text, sizeof p->removed_text, "\xE2\x88\x92%" PRIu32, removed);
	else p->removed_text[0] = '\0';
	p->added_label.color = rt_rgb(90, 207, 146);
	p->removed_label.color = rt_rgb(255, 126, 128);
	show_if_open(&p->view, HISTORY_ADDED, shown && added != 0);
	show_if_open(&p->view, HISTORY_REMOVED, shown && removed != 0);
}

static void pack_request(dd_packer* pack, const void* draft)
{
	const rt_history_state* s = draft;
	const dd_ref head = dd_pack_space(pack, sizeof(history_request), _Alignof(history_request));
	history_request request = {.step = s->pending, .limit = s->limit};
	request.git = dd_pack_string(pack, rt_git_executable());
	if (s->pending == RT_HISTORY_LOG)
	{
		const size_t count = rt_state()->workspace.repo_count;
		request.repos = dd_pack_array(pack, count, sizeof(history_source), _Alignof(history_source));
		history_source* sources = dd_packer_records(pack, request.repos);
		for (size_t i = 0; i < count; ++i)
		{
			rt_repo repo = {0};
			history_source source = {0};
			if (rt_workspace_repo_at(i, &repo) && repo.git)
			{
				source.name = dd_pack_string(pack, repo.name);
				source.path = dd_pack_string(pack, repo.path);
			}
			if (sources != NULL) sources[i] = source;
		}
	}
	else
	{
		const rt_git_entry* entry = selected_commit(s);
		if (entry != NULL)
		{
			request.repo = dd_pack_string(pack, dd_block_string(s->commits.data, entry->repo));
			request.hash = dd_pack_string(pack, dd_block_string(s->commits.data, entry->hash));
		}
		if (s->pending == RT_HISTORY_PATCH)
		{
			const rt_git_file* file = selected_file(s);
			if (file != NULL)
			{
				request.path = dd_pack_string(pack, dd_block_string(s->files.data, file->path));
				request.old_path = dd_pack_string(pack, dd_block_string(s->files.data, file->old_path));
			}
		}
	}
	history_request* target = dd_packer_at(pack, head);
	if (target != NULL) *target = request;
}

static bool cancelled(void* ctx)
{
	const rt_history_work* work = ctx;
	return sys_atomic_load_u32(&work->cancel) != 0;
}

static void read_history(void* ctx, rt_ticket ticket)
{
	rt_history_work* work = ctx;
	const dd_block* block = work->input.block;
	const history_request* r = (const history_request*)block;
	const rt_git_reader reader = {dd_block_string(block, r->git), cancelled, ctx};
	const dd_block* result = NULL;
	if (r->step == RT_HISTORY_LOG)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, rt_alloc(), 4096);
		size_t count = 0;
		const history_source* repos = dd_block_array(block, r->repos, sizeof *repos, _Alignof(history_source), &count);
		rt_git_source* sources = dd_arena_array(&scratch, count + 1, sizeof *sources, _Alignof(rt_git_source));
		work->status = DD_NO_MEMORY;
		if (sources != NULL)
		{
			size_t n = 0;
			for (size_t i = 0; i < count; ++i)
			{
				const dd_string path = dd_block_string(block, repos[i].path);
				if (path.len != 0) sources[n++] = (rt_git_source){dd_block_string(block, repos[i].name), path};
			}
			work->status = rt_git_timeline(&reader, sources, n, r->limit, &result);
		}
		dd_arena_free(&scratch);
	}
	else
	{
		const dd_string repo = dd_block_string(block, r->repo);
		const dd_string hash = dd_block_string(block, r->hash);
		work->status = r->step == RT_HISTORY_FILES ? rt_git_changed_files(&reader, repo, hash, &result)
		                                           : rt_git_patch(&reader, repo, hash, dd_block_string(block, r->path),
		                                                          dd_block_string(block, r->old_path), &result);
	}
	rt_job_deliver(work->jobs, ticket, result);
}

static void clear_list(rt_history_list* list)
{
	if (ui_view_shown(&list->view)) ui_unbind(&list->view, HISTORY_LIST);
	dd_arena_free(&list->rows);
	rt_block_free(list->data);
	list->data = NULL;
	list->selected = 0;
	set_count(list, 0, false);
}

static void clear_patch(rt_history_patch* p)
{
	if (ui_view_shown(&p->view)) ui_unbind(&p->view, HISTORY_CODE);
	dd_arena_free(&p->ranges);
	p->title[0] = '\0';
	p->hash_text[0] = '\0';
	show_if_open(&p->view, HISTORY_HASH, false);
	set_patch_stats(p, 0, 0, false);
}

static void failed(rt_history_state* s, dd_status status)
{
	s->landing = RT_HISTORY_LAND_NONE;
	if (status == DD_LIMIT)
	{
		(void)snprintf(s->message, sizeof s->message, "Diff exceeds the 8 MB display limit.");
	}
	else
	{
		const dd_string why = dd_status_name(status);
		(void)snprintf(s->message, sizeof s->message, "Could not load history: %.*s. Press F5 to retry.", (int)why.len,
		               why.p);
	}
	if (status != DD_LIMIT) s->patch.comment[0] = '\0';
	s->patch.hash_text[0] = '\0';
	show_if_open(&s->patch.view, HISTORY_HASH, false);
	set_patch_stats(&s->patch, 0, 0, false);
	(void)snprintf(s->patch.title, sizeof s->patch.title, "%s", s->message);
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_STATUS);
}

// At most one process in flight. Arrow-key repeats replace the pending selection rather than filling a strand.
static void start_pending(rt_history_state* s)
{
	if (s->pending == RT_HISTORY_IDLE || !s->shown) return;
	if (s->running != RT_HISTORY_IDLE)
	{
		sys_atomic_store_u32(&s->work.cancel, 1);
		return;
	}
	if (s->pending != RT_HISTORY_LOG && selected_commit(s) == NULL)
	{
		s->pending = RT_HISTORY_IDLE;
		return;
	}
	if (s->pending == RT_HISTORY_PATCH && selected_file(s) == NULL)
	{
		s->pending = RT_HISTORY_IDLE;
		return;
	}
	const dd_block* snapshot = rt_pack(pack_request, s, UINT32_C(0x51544852), 1);
	s->running = s->pending;
	s->pending = RT_HISTORY_IDLE;
	dd_status status = DD_NO_MEMORY;
	if (snapshot != NULL)
	{
		rt_jobs* jobs = &rt_state()->jobs;
		s->work.jobs = jobs;
		rt_input_init(&s->work.input, snapshot);
		sys_atomic_store_u32(&s->work.cancel, 0);
		const rt_ticket ticket = rt_job_begin(jobs, RT_JOB_TIMELINE);
		status = rt_job_run_input(jobs, ticket, &s->work.input, read_history, &s->work);
		if (status != DD_OK) rt_input_release(&s->work.input);
	}
	if (status != DD_OK)
	{
		s->running = RT_HISTORY_IDLE;
		failed(s, status);
	}
}

static void request(rt_history_state* s, rt_history_step step)
{
	const rt_git_entry* entry = selected_commit(s);
	const rt_git_file* file = selected_file(s);
	if (step != RT_HISTORY_LOG && entry == NULL) return;
	if (step == RT_HISTORY_PATCH && file == NULL) return;
	s->pending = step;
	clear_patch(&s->patch);
	if (step != RT_HISTORY_PATCH)
	{
		if (step == RT_HISTORY_LOG && file != NULL)
			s->restore_file = rt_path_key(dd_block_string(s->files.data, file->path));
		clear_list(&s->files);
		(void)snprintf(s->files.title, sizeof s->files.title, "Changed files");
	}
	if (step == RT_HISTORY_LOG)
	{
		show_if_open(&s->commits.view, HISTORY_MORE, false);
		(void)snprintf(s->commits.title, sizeof s->commits.title, "Commits");
		(void)snprintf(s->patch.comment, sizeof s->patch.comment, "Reading commit history...");
	}
	else
	{
		const dd_string subject = dd_block_string(s->commits.data, entry->subject);
		const dd_string hash = dd_block_string(s->commits.data, entry->hash);
		const int hash_len = hash.len > 10 ? 10 : (int)hash.len;
		(void)snprintf(s->patch.comment, sizeof s->patch.comment, "%.*s", (int)subject.len, subject.p);
		(void)snprintf(s->patch.hash_text, sizeof s->patch.hash_text, "%.*s", hash_len, hash.p);
		s->patch.hash_label.color = rt_palette_current()->accent;
		show_if_open(&s->patch.view, HISTORY_HASH, hash_len > 0);
		if (step == RT_HISTORY_PATCH)
		{
			const dd_string path = dd_block_string(s->files.data, file->path);
			(void)snprintf(s->patch.title, sizeof s->patch.title, "%.*s", (int)path.len, path.p);
		}
	}
	(void)snprintf(s->message, sizeof s->message, "%s",
	               step == RT_HISTORY_LOG     ? "Reading repositories..."
	               : step == RT_HISTORY_FILES ? "Reading changed files..."
	                                          : "Loading diff...");
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_STATUS);
	start_pending(s);
}

// Scrolls to the selected row, which the arrow keys then go on from.
static void reveal_selected(rt_history_list* list)
{
	list->list.items.focus = list->selected + 1;
	list->list.items.anchor = list->selected + 1;
	ui_reveal(&list->view, HISTORY_LIST, list->selected + 1);
}

static dd_status bind_list(rt_history_list* list, bool commits)
{
	size_t count = 0;
	const dd_block* data = list->data;
	const rt_git_entry* entries = commits ? rt_git_entries(data, &count) : NULL;
	const rt_git_file* files = commits ? NULL : rt_git_files(data, &count);
	(void)snprintf(list->title, sizeof list->title, "%s", commits ? "Commits" : "Changed files");
	set_count(list, count, count != 0);
	if (count == 0) return DD_OK;
	dd_arena* arena = &list->rows;
	dd_arena_init_growable(arena, rt_alloc(), 16384);
	history_row* rows = dd_arena_array(arena, count, sizeof *rows, _Alignof(history_row));
	if (rows == NULL) return DD_NO_MEMORY;
	list->records = rows;
	for (size_t i = 0; i < count; ++i)
	{
		history_row* row = &rows[i];
		*row = (history_row){.key = i + 1,
		                     .state = rt_sidebar_item_state(i == list->selected, i == list->selected, false)};
		if (commits)
		{
			const rt_git_entry* e = &entries[i];
			row->title = dd_block_string(data, e->subject);
			if (row->title.len == 0) row->title = dd_string_cstr("(No subject)");
			const dd_string repo = dd_block_string(data, e->name);
			const dd_string author = dd_block_string(data, e->author);
			dd_string date = {0};
			const dd_status status = rt_code_format_day(rt_code_unix_to_day(e->timestamp), arena, &date);
			if (status != DD_OK) return status;
			char buf[512];
			(void)snprintf(buf, sizeof buf, "%.*s \xC2\xB7 %.*s \xC2\xB7 %.*s", (int)repo.len, repo.p, (int)date.len,
			               date.p, (int)author.len, author.p);
			row->subtitle = dd_arena_string(arena, dd_string_cstr(buf));
			if (row->subtitle.p == NULL) return DD_NO_MEMORY;
			row->icon = RT_ICON_BRANCH;
			row->color = repo_color(repo);
		}
		else
		{
			const dd_string path = dd_block_string(data, files[i].path);
			const dd_string old_path = dd_block_string(data, files[i].old_path);
			row->title = rt_path_leaf(path);
			if (old_path.len != 0)
			{
				char buf[512];
				(void)snprintf(buf, sizeof buf, "\xE2\x86\x90 %.*s", (int)old_path.len, old_path.p);
				row->subtitle = dd_arena_string(arena, dd_string_cstr(buf));
				if (row->subtitle.p == NULL) return DD_NO_MEMORY;
			}
			else
			{
				row->subtitle = path.len > row->title.len ? dd_string_make(path.p, path.len - row->title.len - 1)
				                                          : dd_string_cstr(".");
			}
			row->badge = dd_string_make((const uint8_t*)&files[i].status, 1);
			row->color = status_color(files[i].status);
		}
	}
	if (!ui_view_shown(&list->view)) return DD_OK;
	const ui_binding binding = {.records = rows,
	                            .stride = sizeof *rows,
	                            .count = (uint32_t)count,
	                            .fields = fields,
	                            .field_count = sizeof fields / sizeof fields[0],
	                            .templates = commits ? &commit_template : &file_template,
	                            .template_count = 1};
	const dd_status status = ui_bind(&list->view, HISTORY_LIST, binding);
	if (status == DD_OK) reveal_selected(list);
	return status;
}

// Chooses the row at index as a press on it would, with nothing read yet.
static void choose_row(rt_history_list* list, size_t index)
{
	const ui_binding* b = &list->list.items.binding;
	const size_t was = list->selected;
	list->selected = index;
	if (!ui_view_shown(&list->view) || b->records == NULL || index >= b->count) return;
	history_row* rows = list->records;
	for (size_t i = 0; i < b->count; ++i)
		if (i == was || rows[i].state != 0) rows[i].state = 0;
	rows[index].state = rt_sidebar_item_state(true, true, false);
	ui_changed_selection(&list->view, HISTORY_LIST);
	reveal_selected(list);
}

// Skips the redundant git header preamble (diff --git / index / --- / +++) when a unified hunk follows.
static dd_string patch_body(dd_string text)
{
	for (size_t i = 0; i + 2 < text.len; ++i)
	{
		if ((i == 0 || text.p[i - 1] == '\n') && text.p[i] == '@' && text.p[i + 1] == '@' && text.p[i + 2] == ' ')
		{
			return dd_string_make(text.p + i, text.len - i);
		}
	}
	return text;
}

static dd_status bind_patch(rt_history_state* s, dd_string text)
{
	rt_history_patch* p = &s->patch;
	const rt_git_file* file = selected_file(s);
	if (file == NULL) return DD_NOT_FOUND;
	const dd_string body = patch_body(text);
	if (p->text == NULL)
	{
		const txt_buffer_config cfg = {.alloc = rt_alloc()};
		const dd_status status = txt_buffer_create(&cfg, rt_alloc(), &p->text);
		if (status != DD_OK) return status;
	}
	const dd_status status = txt_buffer_set_text(p->text, body);
	if (status != DD_OK) return status;
	txt_buffer_set_read_only(p->text, true);
	dd_arena_init_growable(&p->ranges, rt_alloc(), 4096);
	const dd_string path = dd_block_string(s->files.data, file->path);
	ui_document doc = {.buffer = p->text,
	                   .flags = UI_DOC_NAVIGATE | UI_DOC_NUMBERS | UI_DOC_MINIMAP,
	                   .generation = ++p->version,
	                   .language = (uint32_t)rt_code_syntax_of(path)};
	size_t count = 0;
	bool has_hunk = false;
	for (size_t i = 0; i < body.len; ++i)
	{
		if (i != 0 && body.p[i - 1] != '\n') continue;
		const uint8_t c = body.p[i];
		if (c == '@' && i + 2 < body.len && body.p[i + 1] == '@' && body.p[i + 2] == ' ') has_hunk = true;
		if (has_hunk && (c == '+' || c == '-' || c == '@')) ++count;
	}
	ui_text_range* ranges = count != 0 ? dd_arena_array(&p->ranges, count, sizeof *ranges, _Alignof(ui_text_range))
	                                   : NULL;
	if (ranges == NULL && count != 0) return DD_NO_MEMORY;
	doc.ranges = ranges;
	uint32_t line = 0;
	uint32_t added = 0;
	uint32_t removed = 0;
	bool hunk = false;
	size_t line_start = 0;
	for (size_t i = 0; i <= body.len; ++i)
	{
		if (i < body.len && body.p[i] != '\n') continue;
		const size_t line_len = i - line_start;
		if (line_len > 0)
		{
			const uint8_t c = body.p[line_start];
			if (c == '@' && line_len >= 3 && body.p[line_start + 1] == '@' && body.p[line_start + 2] == ' ')
				hunk = true;
			if (hunk && (c == '+' || c == '-' || c == '@'))
			{
				const uint32_t kind = c == '+'   ? (uint32_t)UI_RANGE_ADDED
				                      : c == '-' ? (uint32_t)UI_RANGE_REMOVED
				                                 : (uint32_t)UI_RANGE_HUNK;
				if (c == '+') ++added;
				else if (c == '-') ++removed;
				if (doc.range_count < count)
				{
					ranges[doc.range_count++] = (ui_text_range){
						.from = {0, (int32_t)line},
						.to = {(int32_t)line_len, (int32_t)line},
						.kind = kind,
					};
				}
			}
		}
		line_start = i + 1;
		++line;
	}
	set_patch_stats(p, added, removed, hunk);
	if (!ui_view_shown(&p->view)) return DD_OK;
	return ui_bind_document(&p->view, HISTORY_CODE, doc);
}

// Whether line of the patch begins a change.
static bool starts_change(const txt_buffer* text, int32_t line)
{
	const dd_string row = txt_buffer_line(text, (size_t)line);
	return row.len >= 3 && row.p[0] == '@' && row.p[1] == '@' && row.p[2] == ' ';
}

// The line the next or previous change from line begins on; -1 for none. To begin from outside the patch, line is -1 or its
// line count.
static int32_t change_from(const txt_buffer* text, int32_t line, bool forward)
{
	const int32_t count = (int32_t)txt_buffer_line_count(text);
	for (int32_t i = forward ? line + 1 : line - 1; i >= 0 && i < count; i += forward ? 1 : -1)
		if (starts_change(text, i)) return i;
	return -1;
}

static void go_to_change(rt_history_patch* p, int32_t line)
{
	enum
	{
		BELOW = 8, // the lines of the change shown with its first
	};
	const txt_location at = {0, line};
	txt_buffer_select(p->text, (txt_selection){at, at});
	if (!ui_view_shown(&p->view)) return;
	const int32_t last = (int32_t)txt_buffer_line_count(p->text) - 1;
	ui_reveal(&p->view, HISTORY_CODE, (uint64_t)(line + BELOW < last ? line + BELOW : last) + 1);
	ui_reveal(&p->view, HISTORY_CODE, (uint64_t)line + 1);
	if (!rt_state()->address.open) (void)ui_focus(&p->view, HISTORY_CODE);
}

// The patch a step went to has been read: its first or last change, or its start when it has none, as a binary file's.
static void land(rt_history_state* s)
{
	const uint32_t landing = s->landing;
	s->landing = RT_HISTORY_LAND_NONE;
	if (landing == RT_HISTORY_LAND_NONE) return;
	const bool first = (landing & RT_HISTORY_LAND_FIRST) != 0;
	const int32_t line = change_from(s->patch.text, first ? -1 : (int32_t)txt_buffer_line_count(s->patch.text), first);
	go_to_change(&s->patch, line >= 0 ? line : 0);
}

static bool step_commit(rt_history_state* s, bool forward, uint32_t landing)
{
	size_t count = 0;
	(void)rt_git_entries(s->commits.data, &count);
	const size_t at = s->commits.selected;
	if (forward ? at + 1 >= count : at == 0 || count == 0)
	{
		s->landing = RT_HISTORY_LAND_NONE;
		(void)snprintf(s->message, sizeof s->message, "%s",
		               !forward ? "That is the newest change"
		               : rt_git_more(s->commits.data)
		                   ? "That is the oldest change loaded; Load older commits lists more"
		                   : "That is the oldest change");
		rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_STATUS);
		return false;
	}
	choose_row(&s->commits, forward ? at + 1 : at - 1);
	s->restore_file = 0;
	s->landing = landing;
	request(s, RT_HISTORY_FILES);
	return true;
}

static bool step_file(rt_history_state* s, bool forward, uint32_t change)
{
	if (selected_commit(s) == NULL) return false;
	if (s->landing != RT_HISTORY_LAND_NONE) return true; // the step already under way
	const uint32_t landing = change | (forward ? 0u : (uint32_t)RT_HISTORY_LAND_LAST_FILE);
	size_t count = 0;
	(void)rt_git_files(s->files.data, &count);
	const size_t at = s->files.selected;
	if (forward ? at + 1 < count : at > 0 && at < count)
	{
		choose_row(&s->files, forward ? at + 1 : at - 1);
		s->landing = change;
		request(s, RT_HISTORY_PATCH);
		return true;
	}
	return step_commit(s, forward, landing);
}

bool rt_history_step_file(bool forward)
{
	return step_file(&rt_state()->timeline, forward, RT_HISTORY_LAND_FIRST);
}

bool rt_history_step_change(bool forward)
{
	rt_history_state* s = &rt_state()->timeline;
	const uint32_t change = forward ? RT_HISTORY_LAND_FIRST : RT_HISTORY_LAND_LAST;
	if (selected_commit(s) == NULL) return false;
	if (s->landing != RT_HISTORY_LAND_NONE) return true;
	if (s->pending != RT_HISTORY_IDLE || s->running != RT_HISTORY_IDLE)
	{
		// What was chosen is still being read: the step goes to a change of it.
		s->landing = change;
		return true;
	}
	if (s->patch.text != NULL && selected_file(s) != NULL)
	{
		const int32_t line = change_from(s->patch.text, (int32_t)txt_buffer_cursor(s->patch.text).y, forward);
		if (line >= 0)
		{
			go_to_change(&s->patch, line);
			return true;
		}
	}
	return step_file(s, forward, change);
}

bool rt_history_can_step(void)
{
	return selected_commit(&rt_state()->timeline) != NULL;
}

void rt_history_position(size_t* at, size_t* count)
{
	const rt_history_state* s = &rt_state()->timeline;
	(void)rt_git_files(s->files.data, count);
	*at = s->files.selected < *count ? s->files.selected + 1 : 0;
}

const dd_block* rt_history_commits(void)
{
	return rt_state()->timeline.commits.data;
}

void rt_history_select_commit(size_t index)
{
	rt_history_state* s = &rt_state()->timeline;
	size_t count = 0;
	(void)rt_git_entries(s->commits.data, &count);
	if (index >= count) return;
	choose_row(&s->commits, index);
	s->restore_file = 0;
	s->landing = RT_HISTORY_LAND_NONE;
	// A refresh restores the selection, and reads its files (history_event).
	if (s->pending == RT_HISTORY_LOG || (s->running == RT_HISTORY_LOG && !cancelled(&s->work))) return;
	request(s, RT_HISTORY_FILES);
}

void rt_history_focus(void)
{
	rt_history_state* s = &rt_state()->timeline;
	if (ui_view_shown(&s->commits.view)) (void)ui_focus(&s->commits.view, HISTORY_LIST);
}

void rt_history_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_history_state* s = &app->timeline;
	const rt_history_step step = s->running;
	s->running = RT_HISTORY_IDLE;
	if (!rt_job_is_current(&app->jobs, ticket) || !s->shown || s->workspace != app->workspace.generation ||
	    cancelled(&s->work))
	{
		rt_block_free(result);
		if (s->shown && s->workspace != app->workspace.generation) rt_history_refresh();
		else start_pending(s);
		return;
	}
	dd_status status = s->work.status;
	if (status == DD_OK && result == NULL) status = DD_NO_MEMORY;
	if (status == DD_OK && step == RT_HISTORY_PATCH)
	{
		status = bind_patch(s, rt_git_patch_text(result));
		if (status == DD_OK) land(s);
		const rt_git_entry* entry = selected_commit(s);
		if (status == DD_OK && entry != NULL)
		{
			const dd_string name = dd_block_string(s->commits.data, entry->name);
			const dd_string author = dd_block_string(s->commits.data, entry->author);
			(void)snprintf(s->message, sizeof s->message, "%.*s \xC2\xB7 %.*s \xC2\xB7 Read-only diff", (int)name.len,
			               name.p, (int)author.len, author.p);
		}
	}
	else if (status == DD_OK)
	{
		const bool log = step == RT_HISTORY_LOG;
		rt_history_list* list = log ? &s->commits : &s->files;
		size_t selected = 0;
		const rt_git_entry* previous = selected_commit(s);
		if (log && previous != NULL)
		{
			size_t count = 0;
			bool found = false;
			const rt_git_entry* entries = rt_git_entries(result, &count);
			for (size_t i = 0; i < count; ++i)
				if (dd_string_eq(dd_block_string(result, entries[i].hash),
				                 dd_block_string(list->data, previous->hash)) &&
				    dd_string_eq(dd_block_string(result, entries[i].repo), dd_block_string(list->data, previous->repo)))
				{
					selected = i;
					found = true;
					break;
				}
			if (!found) s->restore_file = 0;
			if (s->older_from != 0 && s->older_from < count)
			{
				selected = s->older_from;
				s->restore_file = 0;
			}
		}
		else if (!log && s->restore_file != 0)
		{
			size_t count = 0;
			const rt_git_file* files = rt_git_files(result, &count);
			for (size_t i = 0; i < count; ++i)
				if (rt_path_key(dd_block_string(result, files[i].path)) == s->restore_file)
				{
					selected = i;
					break;
				}
			s->restore_file = 0;
		}
		else if (!log && (s->landing & RT_HISTORY_LAND_LAST_FILE) != 0)
		{
			size_t count = 0;
			(void)rt_git_files(result, &count);
			if (count > 0) selected = count - 1;
		}
		if (log) s->older_from = 0;
		clear_list(list);
		list->data = result;
		result = NULL;
		list->selected = selected;
		status = bind_list(list, log);
		if (log) show_if_open(&list->view, HISTORY_MORE, rt_git_more(list->data));
		if (status == DD_OK)
		{
			if (log && selected_commit(s) != NULL) request(s, RT_HISTORY_FILES);
			else if (!log && selected_file(s) != NULL) request(s, RT_HISTORY_PATCH);
			else
			{
				const char* empty = log ? "No commits in this workspace" : "No files changed in this commit";
				(void)snprintf(s->patch.title, sizeof s->patch.title, "%s", empty);
				if (log) s->patch.comment[0] = '\0';
				(void)snprintf(s->message, sizeof s->message, "%s", empty);
				// A merge has no files of its own, so a step goes on past it.
				if (!log && s->landing != RT_HISTORY_LAND_NONE)
					(void)step_commit(s, (s->landing & RT_HISTORY_LAND_LAST_FILE) == 0, s->landing);
			}
		}
	}
	rt_block_free(result);
	if (status != DD_OK) failed(s, status);
	rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_STATUS);
}

static uint32_t history_event(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	rt_history_state* s = &rt_state()->timeline;
	rt_history_list* list = ctx;
	if (s->shown && list != NULL && e->id == HISTORY_LIST && e->type == UI_EV_SELECT)
	{
		const uint64_t key = e->in.selection.focus != 0 ? e->in.selection.focus : e->item;
		if (key != 0 && key <= list->list.items.binding.count && key - 1 != list->selected)
		{
			list->selected = (size_t)(key - 1);
			s->restore_file = 0;
			s->landing = RT_HISTORY_LAND_NONE;
			// A refresh restores the latest selection by repository and hash. Don't cancel it to read the old log.
			if (list == &s->commits &&
			    (s->pending == RT_HISTORY_LOG || (s->running == RT_HISTORY_LOG && !cancelled(&s->work))))
				return UI_DONE;
			request(s, list == &s->commits ? RT_HISTORY_FILES : RT_HISTORY_PATCH);
		}
		return UI_DONE;
	}
	if (e->type == UI_EV_PRESS && e->id == HISTORY_MORE && list == &s->commits)
	{
		if (s->limit <= UINT32_MAX - HISTORY_PAGE) s->limit += HISTORY_PAGE;
		(void)rt_git_entries(s->commits.data, &s->older_from);
		request(s, RT_HISTORY_LOG);
		// The button hides while the commits are read, and the list goes on from the first older one.
		rt_history_focus();
		return UI_DONE;
	}
	return rt_ui_common(view, e, reply);
}

static dd_status init_list(ui_window* w, uint32_t slot, rt_history_list* list, const char* name)
{
	list->view = (ui_view){.def = list_def,
	                       .count = sizeof list_def / sizeof list_def[0],
	                       .size = sizeof *list,
	                       .name = dd_string_cstr(name)};
	return ui_window_set_view(w, slot, &list->view, history_event, list);
}

dd_status rt_history_init(ui_window* w)
{
	rt_history_state* s = &rt_state()->timeline;
	dd_status status = init_list(w, RT_SLOT_COMMITS, &s->commits, "commits");
	if (status == DD_OK) status = init_list(w, RT_SLOT_FILES, &s->files, "changed-files");
	s->patch.view = (ui_view){.def = patch_def,
	                          .count = sizeof patch_def / sizeof patch_def[0],
	                          .size = sizeof s->patch,
	                          .name = dd_string_cstr("patch")};
	if (status == DD_OK) status = ui_window_set_view(w, RT_SLOT_PATCH, &s->patch.view, history_event, NULL);
	return status;
}

void rt_history_reset_workspace(void)
{
	rt_history_state* s = &rt_state()->timeline;
	if (s->limit == 0) return;
	clear_list(&s->commits);
	clear_list(&s->files);
	clear_patch(&s->patch);
	s->restore_file = 0;
	s->older_from = 0;
	s->landing = RT_HISTORY_LAND_NONE;
	s->limit = HISTORY_PAGE;
	s->pending = RT_HISTORY_IDLE;
	s->message[0] = '\0';
	sys_atomic_store_u32(&s->work.cancel, 1);
}

void rt_history_refresh(void)
{
	rt_app* app = rt_state();
	rt_history_state* s = &app->timeline;
	if (!s->shown) return;
	s->workspace = app->workspace.generation;
	s->landing = RT_HISTORY_LAND_NONE;
	s->older_from = 0;
	request(s, RT_HISTORY_LOG);
}

void rt_history_show(bool show)
{
	rt_history_state* s = &rt_state()->timeline;
	if (show == s->shown) return;
	s->shown = show;
	if (show)
	{
		if (rt_state()->address.open) rt_address_close();
		if (s->limit == 0) s->limit = HISTORY_PAGE;
		rt_history_refresh();
	}
	else
	{
		s->pending = RT_HISTORY_IDLE;
		sys_atomic_store_u32(&s->work.cancel, 1);
	}
	rt_flow_invalidate(RT_INVALID_ALL);
}

bool rt_history_sync(ui_window* w)
{
	rt_history_state* s = &rt_state()->timeline;
	const bool was_shown = ui_window_slot_shown(w, RT_SLOT_COMMITS);
	ui_window_show_slot(w, RT_SLOT_SIDEBAR, !s->shown);
	ui_window_show_slot(w, RT_SLOT_DOCS, !s->shown);
	ui_window_show_slot(w, RT_SLOT_COMMITS, s->shown);
	ui_window_show_slot(w, RT_SLOT_FILES, s->shown);
	ui_window_show_slot(w, RT_SLOT_PATCH, s->shown);
	if (!s->shown) return was_shown;
	if (s->workspace != rt_state()->workspace.generation) rt_history_refresh();
	ui_update_view(&s->commits.view);
	ui_update_view(&s->files.view);
	ui_update_view(&s->patch.view);
	if (!was_shown) rt_history_focus();
	return false;
}

void rt_history_free(void)
{
	rt_history_state* s = &rt_state()->timeline;
	// Agent shutdown can precede window teardown. Release the controls before clearing their storage.
	ui_view_close(&s->patch.view);
	ui_view_close(&s->files.view);
	ui_view_close(&s->commits.view);
	rt_block_free(s->commits.data);
	rt_block_free(s->files.data);
	dd_arena_free(&s->commits.rows);
	dd_arena_free(&s->files.rows);
	dd_arena_free(&s->patch.ranges);
	if (s->patch.text != NULL) txt_buffer_destroy(s->patch.text, rt_alloc());
	*s = (rt_history_state){0};
}
