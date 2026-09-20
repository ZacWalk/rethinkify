// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The review module (app_review.cpp's model side): the review job (RT_JOB_REVIEW) and its queries over the index and
// the reverse index, the checkpoint job (RT_JOB_CHECKPOINT), the reviewed marks, the notes, the prompt's baseline, the readers of the
// review block and of a checkpoint, and the review's own actions. The model itself is in rt_review_model.c.

#include "rt_review_model.h"

#include "rt_app.h"
#include "rt_cmake.h"
#include "rt_disk.h"
#include "rt_explore.h"
#include "rt_flow.h"
#include "rt_index.h"
#include "rt_rindex.h"
#include "rt_ui.h"
#include "rt_workspace.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/date.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define REV_ARENA_CHUNK ((size_t)64 * 1024)
#define REV_UNTRACKED_BUDGET 300
#define REV_TESTS_MAX 20
#define REV_CONTAINING_MAX 40
#define REV_PROMPT_MAX_NOTE_CONTEXT 160

#if defined(_WIN32)
#define REV_SEP '\\'
#else
#define REV_SEP '/'
#endif

// A job of this package: its context from the start until its delivery is handled. The review and the checkpoint each have one,
// since a kind runs one job at a time; the context keeps the references the run needs, released when it is handled.
typedef struct rev_job
{
	rt_jobs* jobs;
	rt_ticket ticket;
	bool active; // started and not yet handled
	bool arena_ready;
	dd_arena arena; // the run's scratch and its strings: freed when the job is handled
	// the review: its snapshot (owned by the job until rt_job_take) and the references this module retained
	rt_input snapshot;
	rt_input* checkpoint;
	rt_input* index;
	rt_input* rindex;
	rt_review_verdict* verdicts;
	size_t verdict_count;
	// the review's inputs, set by the run and read by its queries
	dd_string root;
	const dd_string* include_dirs;
	size_t include_count;
	const rt_review_candidate* candidates;
	size_t candidate_count;
	// the checkpoint: the repositories' HEADs, the paths their statuses name (an untracked folder's ends in '/'), where
	// each repository's paths end, and the files the run reads, which it lists from the paths
	dd_string* repo_paths;
	dd_string* repo_oids;
	size_t repo_count;
	dd_string* named;
	size_t* named_ends;
	dd_string* dirty;
	size_t dirty_count;
	int64_t time;
} rev_job;

static rev_job review_job;
static rev_job checkpoint_job;
static bool review_again;
// The checkpoint's inputs: the current one, the one a running review may still read, and the one being installed. A slot
// is free when nothing holds it.
enum
{
	REV_CHECKPOINT_VERSIONS = 3
};
static rt_input checkpoint_versions[REV_CHECKPOINT_VERSIONS];
static bool marks_ready;
static bool notes_ready;

// ---------------------------------------------------------------------------------------------------------------------------
// Helpers

static uint64_t rev_now_ms(void)
{
	struct timespec ts;
	timespec_get(&ts, TIME_UTC);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static uint8_t rev_lower_byte(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool rev_is_sep(uint8_t c)
{
	return c == '/' || c == '\\';
}

// Compares two path keys, '/' and '\\' alike. With ci, ASCII case is ignored too, as the review's map of kept texts is.
static int32_t rev_path_cmp(const uint8_t* a, size_t alen, const uint8_t* b, size_t blen, bool ci)
{
	const size_t n = alen < blen ? alen : blen;
	for (size_t i = 0; i < n; ++i)
	{
		uint8_t x = a[i] == '\\' ? (uint8_t)'/' : a[i];
		uint8_t y = b[i] == '\\' ? (uint8_t)'/' : b[i];
		if (ci)
		{
			x = rev_lower_byte(x);
			y = rev_lower_byte(y);
		}
		if (x != y)
		{
			return x < y ? -1 : 1;
		}
	}
	return alen == blen ? 0 : (alen < blen ? -1 : 1);
}

static bool rev_ci_equal(dd_string a, dd_string b)
{
	return a.len == b.len && rev_path_cmp(a.p, a.len, b.p, b.len, true) == 0;
}

// A path in native separators: the folder, then rel with its '/' turned into the separator. Written into arena.
static dd_string rev_join_path(dd_arena* arena, dd_string folder, dd_string rel)
{
	const bool needs_sep = folder.len > 0 && !rev_is_sep(folder.p[folder.len - 1]);
	const size_t len = folder.len + (needs_sep ? 1 : 0) + rel.len;
	uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(arena, len == 0 ? 1 : len, 1);
	if (out == NULL)
	{
		return (dd_string){0};
	}
	if (folder.len > 0)
	{
		memcpy(out, folder.p, folder.len);
	}
	size_t at = folder.len;
	if (needs_sep)
	{
		out[at++] = (uint8_t)REV_SEP;
	}
	for (size_t i = 0; i < rel.len; ++i)
	{
		out[at++] = rel.p[i] == '/' ? (uint8_t)REV_SEP : rel.p[i];
	}
	return ld_string_make(out, len);
}

// A path relative to root, with '/' between its parts: the path itself where it is outside root (review's relative_to).
static dd_string rev_relative(dd_arena* arena, dd_string root, dd_string path)
{
	const bool root_sep = root.len > 0 && rev_is_sep(root.p[root.len - 1]);
	size_t start = 0;
	if (path.len > root.len && rev_path_cmp(path.p, root.len, root.p, root.len, true) == 0 &&
	    (root_sep || rev_is_sep(path.p[root.len])))
	{
		start = root.len + (root_sep ? 0 : 1);
	}
	const size_t len = path.len - start;
	uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(arena, len == 0 ? 1 : len, 1);
	if (out == NULL)
	{
		return (dd_string){0};
	}
	for (size_t i = 0; i < len; ++i)
	{
		out[i] = path.p[start + i] == '\\' ? (uint8_t)'/' : path.p[start + i];
	}
	return ld_string_make(out, len);
}

// A copy of path with '/' between its parts, owned by arena: the key a reviewed mark keeps.
static dd_string rev_own_key(dd_arena* arena, dd_string path)
{
	uint8_t* key = (uint8_t*)dd_arena_alloc_uninit(arena, path.len == 0 ? 1 : path.len, 1);
	if (key == NULL)
	{
		return (dd_string){0};
	}
	for (size_t i = 0; i < path.len; ++i)
	{
		key[i] = path.p[i] == '\\' ? (uint8_t)'/' : path.p[i];
	}
	return ld_string_make(key, path.len);
}

// The repository-relative path folder/name, with '/' between its parts. Written into arena.
static dd_string rev_join_rel(dd_arena* arena, dd_string folder, dd_string name)
{
	const size_t len = folder.len + 1 + name.len;
	uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(arena, len, 1);
	if (out == NULL)
	{
		return (dd_string){0};
	}
	memcpy(out, folder.p, folder.len);
	out[folder.len] = '/';
	if (name.len > 0)
	{
		memcpy(out + folder.len + 1, name.p, name.len);
	}
	return ld_string_make(out, len);
}

// A string list grown in an arena, for the draft and the run's lists.
typedef struct rev_list
{
	dd_string* items;
	size_t count;
	size_t cap;
} rev_list;

static bool rev_list_push(dd_arena* arena, rev_list* list, dd_string s)
{
	if (list->count == list->cap)
	{
		const size_t cap = list->cap == 0 ? 16 : list->cap * 2;
		dd_string* grown = (dd_string*)dd_arena_grow(arena, list->items, list->cap * sizeof *grown, cap * sizeof *grown,
		                                             _Alignof(dd_string));
		if (grown == NULL)
		{
			return false;
		}
		list->items = grown;
		list->cap = cap;
	}
	list->items[list->count++] = s;
	return true;
}

static bool rev_list_has(const rev_list* list, dd_string s)
{
	for (size_t i = 0; i < list->count; ++i)
	{
		if (rev_path_cmp(list->items[i].p, list->items[i].len, s.p, s.len, false) == 0 && list->items[i].len == s.len)
		{
			return true;
		}
	}
	return false;
}

static bool rev_contains_text(dd_string text, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	for (size_t i = 0; i + needle.len <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------------------------------------------------------
// The review block: an entry by its path, the groups and the marks

static const rev_entry_rec* rev_find_entry(const dd_block* block, dd_string path, size_t* index)
{
	size_t count = 0;
	const rev_entry_rec* entries = rev_entries_of(block, &count);
	size_t by_count = 0;
	const uint32_t* by_path = rev_by_path_of(block, &by_count);
	if (entries == NULL || by_path == NULL || count == 0 || by_count != count)
	{
		return NULL;
	}
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const dd_string key = dd_block_string(block, entries[by_path[mid]].key);
		if (rev_path_cmp(path.p, path.len, key.p, key.len, false) > 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo == count)
	{
		return NULL;
	}
	const dd_string key = dd_block_string(block, entries[by_path[lo]].key);
	if (rev_path_cmp(path.p, path.len, key.p, key.len, false) != 0)
	{
		return NULL;
	}
	if (index != NULL)
	{
		*index = by_path[lo];
	}
	return &entries[by_path[lo]];
}

// Whether an entry's text is marked reviewed as it is now: a mark of its key with the hash it had when marked.
static bool rev_entry_reviewed(const rt_review_state* rs, const dd_block* block, const rev_entry_rec* e)
{
	const dd_string key = dd_block_string(block, e->key);
	for (size_t m = 0; m < rs->mark_count; ++m)
	{
		const rt_review_mark* mark = &rs->marks[m];
		if (rev_path_cmp(mark->key.p, mark->key.len, key.p, key.len, false) == 0 && mark->key.len == key.len)
		{
			return mark->text_hash == e->text_hash;
		}
	}
	return false;
}

static rt_review_group rev_group_of(const rt_review_state* rs, const dd_block* block, const rev_entry_rec* e)
{
	if (rev_entry_reviewed(rs, block, e))
	{
		return RT_REVIEW_REVIEWED;
	}
	return e->warnings + e->cautions > 0 ? RT_REVIEW_NEEDS_EYES : RT_REVIEW_SKIM;
}

static void rev_fill_entry(const rt_review_state* rs, const dd_block* block, const rev_entry_rec* e,
                           rt_review_entry_view* out)
{
	out->path = dd_block_string(block, e->path);
	out->rel_path = dd_block_string(block, e->rel_path);
	out->repo_name = dd_block_string(block, e->repo_name);
	out->group = rev_group_of(rs, block, e);
	out->priority = e->priority;
	out->worst = (rt_signal_level)e->worst;
	out->warnings = e->warnings;
	out->cautions = e->cautions;
	out->finding_count = e->warnings + e->cautions;
	out->added_lines = e->added_lines;
	out->removed_lines = e->removed_lines;
	out->complexity_delta = e->complexity_delta;
	out->is_new = (e->flags & RT_REV_FLAG_NEW) != 0;
	out->is_deleted = (e->flags & RT_REV_FLAG_DELETED) != 0;
	out->is_binary = (e->flags & RT_REV_FLAG_BINARY) != 0;
}

static rt_signal rev_signal_of(const dd_block* block, const rev_signal_rec* s)
{
	rt_signal out;
	out.kind = (rt_signal_kind)s->kind;
	out.level = (rt_signal_level)s->level;
	out.line = s->line;
	out.other_line = s->other_line;
	out.symbol = dd_block_string(block, s->symbol);
	out.message = dd_block_string(block, s->message);
	out.evidence = dd_block_string(block, s->evidence);
	out.other_path = dd_block_string(block, s->other_path);
	return out;
}

// Frees the review block and forgets its entries: the review shows nothing until the next one lands.
static void rev_clear_review(rt_review_state* rs)
{
	rt_block_free(rs->block);
	rs->block = NULL;
	rs->entry_count = 0;
}

// Forgets every reviewed mark and gives back the space their keys took, so the marks' arena does not grow with each turn.
static void rev_clear_marks(rt_review_state* rs)
{
	rs->marks = NULL;
	rs->mark_count = 0;
	rs->mark_cap = 0;
	if (marks_ready)
	{
		dd_arena_free(&rs->marks_arena);
	}
}

dd_string rt_review_group_name(rt_review_group group)
{
	switch (group)
	{
	case RT_REVIEW_NEEDS_EYES: return dd_string_cstr("Needs eyes");
	case RT_REVIEW_SKIM: return dd_string_cstr("Skim");
	case RT_REVIEW_REVIEWED: return dd_string_cstr("Reviewed");
	case RT_REVIEW_GROUP_COUNT: return (dd_string){0};
	}
	return (dd_string){0};
}

rt_review_group rt_review_group_of(size_t entry)
{
	rt_review_state* rs = &rt_state()->review;
	size_t count = 0;
	const rev_entry_rec* entries = rev_entries_of(rs->block, &count);
	if (entries == NULL || entry >= count)
	{
		return RT_REVIEW_SKIM;
	}
	return rev_group_of(rs, rs->block, &entries[entry]);
}

size_t rt_review_entry_count(void)
{
	return rt_state()->review.entry_count;
}

bool rt_review_entry_at(size_t index, rt_review_entry_view* out)
{
	rt_review_state* rs = &rt_state()->review;
	size_t count = 0;
	const rev_entry_rec* entries = rev_entries_of(rs->block, &count);
	if (entries == NULL || index >= count)
	{
		return false;
	}
	rev_fill_entry(rs, rs->block, &entries[index], out);
	return true;
}

bool rt_review_entry_of(dd_string path, rt_review_entry_view* out)
{
	rt_review_state* rs = &rt_state()->review;
	const rev_entry_rec* e = rev_find_entry(rs->block, path, NULL);
	if (e == NULL)
	{
		return false;
	}
	rev_fill_entry(rs, rs->block, e, out);
	return true;
}

size_t rt_review_findings_of(dd_string path, rt_review_finding_view* out, size_t cap)
{
	rt_review_state* rs = &rt_state()->review;
	const rev_entry_rec* e = rev_find_entry(rs->block, path, NULL);
	if (e == NULL)
	{
		return 0;
	}
	size_t signal_count = 0;
	const rev_signal_rec* signals = rev_signals_of(rs->block, &signal_count);
	if (signals == NULL || (size_t)e->signal_first + e->signal_count > signal_count)
	{
		return 0;
	}
	for (size_t i = 0; i < e->signal_count && i < cap && out != NULL; ++i)
	{
		out[i].signal = rev_signal_of(rs->block, &signals[e->signal_first + i]);
	}
	return e->signal_count;
}

size_t rt_review_functions_of(dd_string path, rt_function_change* out, size_t cap)
{
	rt_review_state* rs = &rt_state()->review;
	const rev_entry_rec* e = rev_find_entry(rs->block, path, NULL);
	if (e == NULL)
	{
		return 0;
	}
	size_t fn_count = 0;
	const rev_function_rec* fns = rev_functions_of(rs->block, &fn_count);
	if (fns == NULL || (size_t)e->function_first + e->function_count > fn_count)
	{
		return 0;
	}
	for (size_t i = 0; i < e->function_count && i < cap && out != NULL; ++i)
	{
		const rev_function_rec* src = &fns[e->function_first + i];
		out[i] = (rt_function_change){
			.name = dd_block_string(rs->block, src->name),
			.scope = dd_block_string(rs->block, src->scope),
			.line = src->line,
			.end_line = src->end_line,
			.old_complexity = src->old_complexity,
			.new_complexity = src->new_complexity,
			.old_nesting = src->old_nesting,
			.new_nesting = src->new_nesting,
			.old_lines = src->old_lines,
			.new_lines = src->new_lines,
		};
	}
	return e->function_count;
}

bool rt_review_contains(dd_string path)
{
	return rev_find_entry(rt_state()->review.block, path, NULL) != NULL;
}

rt_range_view rt_review_added_ranges(dd_string path)
{
	const dd_block* block = rt_state()->review.block;
	const rev_entry_rec* entry = rev_find_entry(block, path, NULL);
	rt_range_view result = {0};
	if (entry != NULL)
	{
		result.p = dd_block_array(block, entry->added_ranges, sizeof(rt_line_range), _Alignof(rt_line_range),
		                          &result.len);
	}
	return result;
}

bool rt_review_is_reviewed(dd_string path)
{
	rt_review_state* rs = &rt_state()->review;
	const rev_entry_rec* e = rev_find_entry(rs->block, path, NULL);
	return e != NULL && rev_entry_reviewed(rs, rs->block, e);
}

dd_status rt_review_set_reviewed(dd_string path, bool reviewed)
{
	rt_review_state* rs = &rt_state()->review;
	const rev_entry_rec* e = rev_find_entry(rs->block, path, NULL);
	if (reviewed && e == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t m = 0; m < rs->mark_count; ++m)
	{
		rt_review_mark* mark = &rs->marks[m];
		if (rev_path_cmp(mark->key.p, mark->key.len, path.p, path.len, false) != 0 || mark->key.len != path.len)
		{
			continue;
		}
		if (reviewed)
		{
			mark->text_hash = e->text_hash;
		}
		else
		{
			rs->marks[m] = rs->marks[rs->mark_count - 1];
			rs->mark_count -= 1;
		}
		return DD_OK;
	}
	if (!reviewed)
	{
		return DD_OK;
	}
	// Only a new mark takes space in the marks' arena: marking again, or unmarking, keeps what is there
	if (!marks_ready)
	{
		dd_arena_init_growable(&rs->marks_arena, rt_alloc(), REV_ARENA_CHUNK);
		marks_ready = true;
	}
	if (rs->mark_count == rs->mark_cap)
	{
		const size_t cap = rs->mark_cap == 0 ? 16 : rs->mark_cap * 2;
		rt_review_mark* grown = (rt_review_mark*)dd_arena_grow(&rs->marks_arena, rs->marks,
		                                                       rs->mark_cap * sizeof *grown, cap * sizeof *grown,
		                                                       _Alignof(rt_review_mark));
		if (grown == NULL)
		{
			return DD_NO_MEMORY;
		}
		rs->marks = grown;
		rs->mark_cap = cap;
	}
	const dd_string key = rev_own_key(&rs->marks_arena, path);
	if (key.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	rs->marks[rs->mark_count].key = key;
	rs->marks[rs->mark_count].text_hash = e->text_hash;
	rs->mark_count += 1;
	return DD_OK;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Notes, the baseline's label and the prompt

static dd_string rev_note_context(const rt_docs* docs, dd_string path, int32_t line)
{
	if (line < 0)
	{
		return (dd_string){0};
	}
	rt_doc* doc = rt_docs_find(docs, path);
	if (doc == NULL)
	{
		return (dd_string){0};
	}
	const txt_buffer* buffer = rt_doc_buffer(doc);
	const size_t index = (size_t)line;
	return index < txt_buffer_line_count(buffer) ? txt_buffer_line(buffer, index) : (dd_string){0};
}

dd_status rt_review_note_add(dd_string path, int32_t line, dd_string text, uint32_t* id)
{
	rt_app* app = rt_state();
	rt_notes_state* ns = &app->notes;
	if (!notes_ready)
	{
		dd_arena_init_growable(&ns->arena, rt_alloc(), REV_ARENA_CHUNK);
		notes_ready = true;
	}
	const dd_arena_mark mark = dd_arena_save(&ns->arena);
	const rev_entry_rec* e = rev_find_entry(app->review.block, path, NULL);
	const dd_string relative = e != NULL ? dd_block_string(app->review.block, e->rel_path) : path;
	rt_note note = {.id = ns->next_id + 1, .line = line};
	note.path = dd_arena_string(&ns->arena, path);
	note.rel_path = dd_arena_string(&ns->arena, relative);
	note.text = dd_arena_string(&ns->arena, text);
	note.context = dd_arena_string(&ns->arena, rev_note_context(&app->docs, path, line));
	if (note.path.p == NULL || note.rel_path.p == NULL || note.text.p == NULL || note.context.p == NULL)
	{
		dd_arena_restore(&ns->arena, mark);
		return DD_NO_MEMORY;
	}
	if (ns->count == ns->cap)
	{
		const size_t cap = ns->cap == 0 ? 8 : ns->cap * 2;
		rt_note* grown = (rt_note*)dd_arena_grow(&ns->arena, ns->items, ns->cap * sizeof *grown, cap * sizeof *grown,
		                                         _Alignof(rt_note));
		if (grown == NULL)
		{
			dd_arena_restore(&ns->arena, mark);
			return DD_NO_MEMORY;
		}
		ns->items = grown;
		ns->cap = cap;
	}
	ns->items[ns->count++] = note;
	ns->next_id = note.id;
	if (id != NULL)
	{
		*id = note.id;
	}
	return DD_OK;
}

bool rt_review_note_remove(uint32_t id)
{
	rt_notes_state* ns = &rt_state()->notes;
	for (size_t i = 0; i < ns->count; ++i)
	{
		if (ns->items[i].id != id)
		{
			continue;
		}
		for (size_t k = i + 1; k < ns->count; ++k)
		{
			ns->items[k - 1] = ns->items[k];
		}
		ns->count -= 1;
		return true;
	}
	return false;
}

void rt_review_clear_notes(void)
{
	rt_state()->notes.count = 0;
}

bool rt_review_has_checkpoint(void)
{
	const rt_input* input = rt_state()->checkpoint.input;
	return input != NULL && input->block != NULL;
}

dd_status rt_review_baseline_label(dd_arena* arena, dd_string* label)
{
	static const char* const days[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
	char text[96];
	if (!rt_review_has_checkpoint())
	{
		*label = dd_arena_string(arena, dd_string_cstr("HEAD"));
		return DD_OK;
	}
	const rckp_header* h = (const rckp_header*)rt_state()->checkpoint.input->block;
	const int64_t epoch = (int64_t)TXT_DATE_OFFSET_1970;
	const int64_t second = (int64_t)TXT_DATE_INTERVALS_PER_SECOND;
	int64_t local_when = 0;
	int64_t local_now = 0;
	if (h->time < -epoch / second || h->time > (INT64_MAX - epoch) / second ||
	    sys_utc_to_local(epoch + h->time * second, &local_when) != DD_OK ||
	    sys_utc_to_local(sys_utc_now(), &local_now) != DD_OK || local_when <= 0 || local_now <= 0)
	{
		*label = dd_arena_string(arena, dd_string_cstr("the checkpoint"));
		return DD_OK;
	}
	const txt_date local = {(uint64_t)local_when};
	const txt_day local_day = txt_date_to_day(local);
	const bool today = txt_date_matches(local, (txt_date){(uint64_t)local_now});
	// The calendar's epoch, 1601-01-01, is a Monday.
	const uint32_t weekday = (txt_date_to_days(local) + 1u) % 7u;
	const int32_t n = today ? snprintf(text, sizeof text, "the checkpoint at %02" PRId32 ":%02" PRId32, local_day.hour,
	                                   local_day.minute)
	                        : snprintf(text, sizeof text, "the checkpoint on %s %02" PRId32 ":%02" PRId32,
	                                   days[weekday], local_day.hour, local_day.minute);
	if (n < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	*label = dd_arena_string(arena, ld_string_make((const uint8_t*)text, (size_t)n));
	return DD_OK;
}

dd_status rt_review_prompt(dd_arena* arena, dd_string* prompt)
{
	rt_app* app = rt_state();
	rt_review_state* rs = &app->review;
	size_t count = 0;
	const rev_entry_rec* entries = rev_entries_of(rs->block, &count);
	bool* reviewed = NULL;
	if (count > 0)
	{
		reviewed = (bool*)dd_arena_array(arena, count, sizeof *reviewed, _Alignof(bool));
		if (reviewed == NULL)
		{
			return DD_NO_MEMORY;
		}
		for (size_t i = 0; i < count; ++i)
		{
			reviewed[i] = rev_entry_reviewed(rs, rs->block, &entries[i]);
		}
	}
	dd_string label;
	const dd_status st = rt_review_baseline_label(arena, &label);
	if (st != DD_OK)
	{
		return st;
	}
	return rev_prompt_write(rs->block, app->notes.items, app->notes.count, label, reviewed, arena, prompt);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The checkpoint's readers

static const dd_block* rev_checkpoint_block(void)
{
	const rt_input* input = rt_state()->checkpoint.input;
	return input != NULL ? input->block : NULL;
}

bool rt_review_checkpoint_head(const dd_block* checkpoint, dd_string repo_path, dd_string* head)
{
	if (checkpoint == NULL)
	{
		return false;
	}
	const rckp_header* h = (const rckp_header*)checkpoint;
	size_t count = 0;
	const rckp_head_rec* heads = (const rckp_head_rec*)dd_block_array(checkpoint, h->heads, sizeof(rckp_head_rec),
	                                                                  _Alignof(rckp_head_rec), &count);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string repo = dd_block_string(checkpoint, heads[i].repo);
		if (repo.len == repo_path.len && (repo.len == 0 || memcmp(repo.p, repo_path.p, repo.len) == 0))
		{
			*head = dd_block_string(checkpoint, heads[i].oid);
			return true;
		}
	}
	return false;
}

size_t rt_review_kept_count(const dd_block* checkpoint)
{
	return checkpoint == NULL ? 0 : ((const rckp_header*)checkpoint)->text_count;
}

bool rt_review_kept_at(const dd_block* checkpoint, size_t index, dd_string* key)
{
	if (checkpoint == NULL)
	{
		return false;
	}
	const rckp_header* h = (const rckp_header*)checkpoint;
	size_t count = 0;
	const rckp_text_rec* texts = (const rckp_text_rec*)dd_block_array(checkpoint, h->texts, sizeof(rckp_text_rec),
	                                                                  _Alignof(rckp_text_rec), &count);
	if (index >= count)
	{
		return false;
	}
	*key = dd_block_string(checkpoint, texts[index].key);
	return true;
}

bool rt_review_kept_text(const dd_block* checkpoint, dd_string path, dd_string* text, bool* exists)
{
	if (checkpoint == NULL)
	{
		return false;
	}
	const rckp_header* h = (const rckp_header*)checkpoint;
	size_t count = 0;
	const rckp_text_rec* texts = (const rckp_text_rec*)dd_block_array(checkpoint, h->texts, sizeof(rckp_text_rec),
	                                                                  _Alignof(rckp_text_rec), &count);
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const dd_string key = dd_block_string(checkpoint, texts[mid].key);
		if (rev_path_cmp(key.p, key.len, path.p, path.len, true) < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo == count)
	{
		return false;
	}
	const dd_string key = dd_block_string(checkpoint, texts[lo].key);
	if (rev_path_cmp(key.p, key.len, path.p, path.len, true) != 0)
	{
		return false;
	}
	*text = dd_block_string(checkpoint, texts[lo].text);
	*exists = texts[lo].exists;
	return true;
}

dd_status rt_review_path_key(dd_arena* arena, dd_string path, dd_string* key)
{
	*key = rev_path_key(arena, path);
	return key->len == path.len ? DD_OK : DD_NO_MEMORY;
}

bool rt_review_checkpoint_text(dd_string path, dd_string* text)
{
	bool exists;
	// Changes represents a recorded absence as an empty side, without falling back to HEAD.
	return rt_review_kept_text(rev_checkpoint_block(), path, text, &exists);
}

bool rt_review_checkpoint_head_of(dd_string repo, dd_string* oid)
{
	return rt_review_checkpoint_head(rev_checkpoint_block(), repo, oid);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The review job's queries: over the candidates, the disk, the index and the reverse index

static bool rev_read_rel(rev_job* job, dd_string rel, dd_arena* arena, dd_string* text)
{
	for (size_t i = 0; i < job->candidate_count; ++i)
	{
		const rt_review_candidate* c = &job->candidates[i];
		if (rev_ci_equal(c->rel_path, rel))
		{
			if (!c->has_current)
			{
				return false;
			}
			*text = c->current;
			return true;
		}
	}
	const dd_string path = rev_join_path(arena, job->root, rel);
	dd_view_u8 bytes;
	bool too_large = false;
	if (rt_disk_read_file(path, (uint64_t)RT_REVIEW_TEXT_MAX, arena, &bytes, &too_large) != DD_OK || too_large)
	{
		return false;
	}
	*text = ld_string_make(bytes.p, bytes.len);
	return true;
}

// The files of the reverse index's ids as review paths (relative to the root), the first max of the ones that pass keep.
static dd_status rev_paths_of_ids(rev_job* job, const rt_u32_view ids, dd_arena* arena, size_t max, bool tests_only,
                                  dd_view_string* out)
{
	out->p = NULL;
	out->len = 0;
	const size_t cap = ids.len < max ? ids.len : max;
	dd_string* list = cap == 0 ? NULL : (dd_string*)dd_arena_array(arena, cap, sizeof *list, _Alignof(dd_string));
	if (cap != 0 && list == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < ids.len && n < cap; ++i)
	{
		const dd_string rel = rev_relative(arena, job->root, rt_index_file_in(job->index->block, ids.p[i]));
		if (!tests_only || rev_is_test_path(rel))
		{
			list[n++] = rel;
		}
	}
	out->p = list;
	out->len = n;
	return DD_OK;
}

// The review job's queries: the reverse index for the tests that name an identifier and the files that contain a text, and the
// disk and the candidates for the texts and the existence of a file.
static dd_status rev_q_tests_referencing(void* ctx, dd_string identifier, dd_arena* arena, dd_view_string* out)
{
	rev_job* job = (rev_job*)ctx;
	rt_u32_view ids;
	memset(&ids, 0, sizeof ids);
	const dd_status st = rt_rindex_files_with_in(job->rindex->block, identifier, arena, &ids);
	if (st != DD_OK)
	{
		return st;
	}
	return rev_paths_of_ids(job, ids, arena, REV_TESTS_MAX, true, out);
}

static dd_status rev_q_files_containing(void* ctx, dd_string needle, dd_arena* arena, dd_view_string* out)
{
	rev_job* job = (rev_job*)ctx;
	out->p = NULL;
	out->len = 0;
	rt_u32_view ids;
	memset(&ids, 0, sizeof ids);
	if (!rt_rindex_candidates_in(job->rindex->block, needle, arena, &ids))
	{
		return DD_OK;
	}
	const size_t checked = ids.len < REV_CONTAINING_MAX ? ids.len : REV_CONTAINING_MAX;
	dd_string* list = checked == 0 ? NULL
	                               : (dd_string*)dd_arena_array(arena, checked, sizeof *list, _Alignof(dd_string));
	if (checked != 0 && list == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < checked; ++i)
	{
		const dd_string rel = rev_relative(arena, job->root, rt_index_file_in(job->index->block, ids.p[i]));
		dd_string text;
		if (rev_read_rel(job, rel, arena, &text) && rev_contains_text(text, needle))
		{
			list[n++] = rel;
		}
	}
	out->p = list;
	out->len = n;
	return DD_OK;
}

static bool rev_q_read_file(void* ctx, dd_string rel_path, dd_arena* arena, dd_string* text)
{
	return rev_read_rel((rev_job*)ctx, rel_path, arena, text);
}

// A path in the folder open, or an include the compiler finds through a configure's include folders: the path's tail under one
// of them, as "libdesktop/ui/x.h" under a sibling's include folder.
static bool rev_q_file_exists(void* ctx, dd_string rel_path)
{
	rev_job* job = (rev_job*)ctx;
	dd_arena* arena = &job->arena;
	if (rt_cmake_path_exists(rev_join_path(arena, job->root, rel_path)))
	{
		return true;
	}
	dd_string tail = rel_path;
	while (tail.len > 0)
	{
		for (size_t i = 0; i < job->include_count; ++i)
		{
			if (rt_cmake_path_exists(rev_join_path(arena, job->include_dirs[i], tail)))
			{
				return true;
			}
		}
		size_t slash = 0;
		while (slash < tail.len && tail.p[slash] != '/')
		{
			++slash;
		}
		if (slash == tail.len)
		{
			break;
		}
		tail = ld_string_sub(tail, slash + 1, tail.len - slash - 1);
	}
	return false;
}

// The registry answers the review's dependencies had when it started: copied into the job's arena, on the UI thread, since the
// verdict cache is read there only.
static void rev_collect_verdicts(rev_job* job, const dd_block* block)
{
	job->verdicts = NULL;
	job->verdict_count = 0;
	size_t count = 0;
	const rev_dep_rec* deps = rev_deps_of(block, &count);
	if (count == 0)
	{
		return;
	}
	rt_review_verdict* list = (rt_review_verdict*)dd_arena_array(&job->arena, count, sizeof *list,
	                                                             _Alignof(rt_review_verdict));
	if (list == NULL)
	{
		return;
	}
	for (size_t i = 0; i < count; ++i)
	{
		rt_review_verdict* v = &list[i];
		memset(v, 0, sizeof *v);
		v->key = dd_arena_string(&job->arena, dd_block_string(block, deps[i].key));
		v->name = dd_arena_string(&job->arena, dd_block_string(block, deps[i].name));
		v->eco = (rt_deps_ecosystem)deps[i].ecosystem;
		v->found = rt_deps_verdict(v->eco, v->name, &v->verdict);
	}
	job->verdicts = list;
	job->verdict_count = count;
}

static void rev_job_begin_arena(rev_job* job)
{
	if (job->arena_ready)
	{
		dd_arena_free(&job->arena);
	}
	dd_arena_init_growable(&job->arena, rt_alloc(), REV_ARENA_CHUNK);
	job->arena_ready = true;
}

// Releases the references a job retained and frees its arena. Called when the job is handled, or when its run is refused.
static void rev_job_release(rev_job* job)
{
	if (job->checkpoint != NULL)
	{
		rt_input_release(job->checkpoint);
	}
	if (job->index != NULL)
	{
		rt_input_release(job->index);
	}
	if (job->rindex != NULL)
	{
		rt_input_release(job->rindex);
	}
	job->checkpoint = NULL;
	job->index = NULL;
	job->rindex = NULL;
	job->verdicts = NULL;
	job->verdict_count = 0;
	job->candidates = NULL;
	job->candidate_count = 0;
	job->include_dirs = NULL;
	job->include_count = 0;
	job->repo_paths = NULL;
	job->repo_oids = NULL;
	job->repo_count = 0;
	job->named = NULL;
	job->named_ends = NULL;
	job->dirty = NULL;
	job->dirty_count = 0;
	if (job->arena_ready)
	{
		dd_arena_free(&job->arena);
		job->arena_ready = false;
	}
	job->active = false;
}

// Worker: the review's inputs, the analysis and the packed model, from the snapshot the job holds.
static dd_status rev_run_review(rev_job* job, const dd_block** out)
{
	*out = NULL;
	dd_arena* arena = &job->arena;
	rt_review_inputs inputs;
	memset(&inputs, 0, sizeof inputs);
	dd_status st = rt_reviewinputs_collect(job->snapshot.block, job->checkpoint != NULL ? job->checkpoint->block : NULL,
	                                       arena, &inputs);
	if (st != DD_OK)
	{
		return st;
	}
	job->root = inputs.root;
	job->include_dirs = inputs.include_dirs;
	job->include_count = inputs.include_count;
	job->candidates = inputs.candidates;
	job->candidate_count = inputs.count;

	rt_signal_queries queries;
	memset(&queries, 0, sizeof queries);
	queries.ctx = job;
	queries.read_file = rev_q_read_file;
	queries.file_exists = rev_q_file_exists;
	queries.report_untested = true;
	queries.min_clone_lines = 6;
	queries.max_clone_queries = 200;
	if (job->index != NULL && job->rindex != NULL)
	{
		queries.tests_referencing = rev_q_tests_referencing;
		queries.files_containing = rev_q_files_containing;
	}
	rt_signal_limits limits = rt_signal_default_limits();
	rt_signal_work work;
	memset(&work, 0, sizeof work);
	rev_build_args args;
	memset(&args, 0, sizeof args);
	args.candidates = inputs.candidates;
	args.candidate_count = inputs.count;
	args.queries = &queries;
	args.limits = &limits;
	args.verdicts = job->verdicts;
	args.verdict_count = job->verdict_count;
	args.today = rt_code_today_day();
	args.work = &work;
	rev_model model;
	memset(&model, 0, sizeof model);
	st = rev_model_build(&args, arena, &model);
	if (st != DD_OK)
	{
		return st;
	}
	model.since_checkpoint = job->checkpoint != NULL;
	model.checkpoint_time = job->checkpoint != NULL ? ((const rckp_header*)job->checkpoint->block)->time : 0;
	return rev_model_pack(&model, arena, out);
}

static void review_work(void* ctx, rt_ticket ticket)
{
	rev_job* job = (rev_job*)ctx;
	const dd_block* result = NULL;
	if (rev_run_review(job, &result) != DD_OK)
	{
		result = NULL;
	}
	rt_job_deliver(job->jobs, ticket, result);
}

// UI thread: the dependencies whose registry has not answered yet get their checks started (WP6 dedupes and gates them).
static void rev_check_dependencies(const dd_block* block)
{
	size_t count = 0;
	const rev_dep_rec* deps = rev_deps_of(block, &count);
	if (count == 0)
	{
		return;
	}
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), REV_ARENA_CHUNK);
	rt_dependency* list = (rt_dependency*)dd_arena_array(&arena, count, sizeof *list, _Alignof(rt_dependency));
	size_t pending = 0;
	for (size_t i = 0; list != NULL && i < count; ++i)
	{
		const rt_deps_ecosystem eco = (rt_deps_ecosystem)deps[i].ecosystem;
		if (deps[i].has_verdict || !rt_deps_can_check_online(eco))
		{
			continue;
		}
		rt_dependency* d = &list[pending++];
		d->ecosystem = eco;
		d->name = dd_arena_string(&arena, dd_block_string(block, deps[i].name));
		d->version = dd_arena_string(&arena, dd_block_string(block, deps[i].version));
		d->line = deps[i].line;
	}
	if (pending > 0)
	{
		(void)rt_deps_check(list, pending);
	}
	dd_arena_free(&arena);
}

dd_status rt_review_build(void)
{
	rt_app* app = rt_state();
	rt_review_state* rs = &app->review;
	rs->due_ms = 0;
	if (app->shell.timer_review)
	{
		(void)rt_ui_timer(RT_ACT_SHELL_TIMER_REVIEW, 0);
		app->shell.timer_review = false;
	}
	if (rs->running)
	{
		review_again = true;
		return DD_OK;
	}
	rev_job* job = &review_job;
	dd_status st = rt_reviewinputs_snapshot(&job->snapshot);
	if (st != DD_OK)
	{
		return st;
	}
	job->jobs = &app->jobs;
	rev_job_begin_arena(job);
	if (app->checkpoint.input != NULL)
	{
		rt_input_retain(app->checkpoint.input);
		job->checkpoint = app->checkpoint.input;
	}
	rt_input* index_input = rt_index_input();
	if (index_input != NULL && index_input->block != NULL)
	{
		rt_input_retain(index_input);
		job->index = index_input;
	}
	rt_input* rindex_input = rt_rindex_input();
	if (rindex_input != NULL && rindex_input->block != NULL)
	{
		rt_input_retain(rindex_input);
		job->rindex = rindex_input;
	}
	rev_collect_verdicts(job, rs->block);
	job->ticket = rt_job_begin(&app->jobs, RT_JOB_REVIEW);
	rs->generation = job->ticket.generation;
	rs->running = true;
	job->active = true;
	st = rt_job_run_input(&app->jobs, job->ticket, &job->snapshot, review_work, job);
	if (st != DD_OK)
	{
		rt_input_release(&job->snapshot);
		rs->running = false;
		rev_job_release(job);
		return st;
	}
	return DD_OK;
}

void rt_review_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_review_state* rs = &rt_state()->review;
	rs->running = false;
	rev_job_release(&review_job);
	if (result != NULL && ticket.generation == rs->generation)
	{
		rt_block_free(rs->block);
		rs->block = result;
		size_t count = 0;
		(void)rev_entries_of(result, &count);
		rs->entry_count = count;
		rev_check_dependencies(result);
		if (!rt_explore_shown() && (rt_explore_model() != NULL || rt_state()->explore.running))
			(void)rt_explore_build();
		else rt_explore_refresh();
		rt_flow_invalidate(RT_INVALID_TITLE | RT_INVALID_LISTS | RT_INVALID_DOCUMENT | RT_INVALID_STATUS);
	}
	else
	{
		rt_block_free(result);
	}
	if (review_again)
	{
		review_again = false;
		(void)rt_review_build();
	}
}

void rt_review_restart(void)
{
	rt_app* app = rt_state();
	app->review.due_ms = rev_now_ms() + (uint64_t)RT_REVIEW_DEBOUNCE_MS;
	if (!app->shell.timer_review && rt_ui_window() != NULL &&
	    rt_ui_timer(RT_ACT_SHELL_TIMER_REVIEW, RT_REVIEW_TICK_MS) == DD_OK)
	{
		app->shell.timer_review = true;
	}
}

void rt_review_timer(void)
{
	rt_app* app = rt_state();
	rt_review_state* rs = &app->review;
	if (rs->due_ms != 0 && rev_now_ms() < rs->due_ms) return;
	if (app->shell.timer_review)
	{
		(void)rt_ui_timer(RT_ACT_SHELL_TIMER_REVIEW, 0);
		app->shell.timer_review = false;
	}
	if (rs->due_ms != 0)
	{
		rs->due_ms = 0;
		(void)rt_review_build();
	}
}

// ---------------------------------------------------------------------------------------------------------------------------
// The checkpoint: the HEADs and the files that differ from them, read in the background

// Appends the files an untracked folder holds, and the folders below it depth first, while the budget lasts. Runs on the
// checkpoint's job, since it lists the folders.
static dd_status rev_expand_untracked(rev_job* job, dd_string repo_path, dd_string folder, rev_list* dirty,
                                      size_t* budget)
{
	rev_list pending;
	memset(&pending, 0, sizeof pending);
	const dd_string start = folder.len > 0 && folder.p[folder.len - 1] == '/' ? ld_string_sub(folder, 0, folder.len - 1)
	                                                                          : folder;
	if (!rev_list_push(&job->arena, &pending, start))
	{
		return DD_NO_MEMORY;
	}
	while (pending.count > 0 && *budget > 0)
	{
		const dd_string rel = pending.items[--pending.count];
		const dd_string dir = rev_join_path(&job->arena, repo_path, rel);
		const dd_block* listing = NULL;
		dd_error error;
		memset(&error, 0, sizeof error);
		if (rt_listing(dir, &job->arena, &listing, &error) != DD_OK || listing == NULL)
		{
			continue;
		}
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		dd_status st = DD_OK;
		for (size_t i = 0; st == DD_OK && i < count && *budget > 0; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) != 0)
			{
				continue;
			}
			const dd_string file_rel = rev_join_rel(&job->arena, rel, sys_listing_name(listing, &entries[i]));
			const dd_string path = rev_join_path(&job->arena, repo_path, file_rel);
			if (!rev_list_has(dirty, path) && !rev_list_push(&job->arena, dirty, path))
			{
				st = DD_NO_MEMORY;
			}
			*budget -= 1;
		}
		for (size_t i = 0; st == DD_OK && i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				continue;
			}
			const dd_string name = sys_listing_name(listing, &entries[i]);
			if (!rt_workspace_is_artifact_folder(name) &&
			    !rev_list_push(&job->arena, &pending, rev_join_rel(&job->arena, rel, name)))
			{
				st = DD_NO_MEMORY;
			}
		}
		rt_block_free(listing);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

// The checkpoint's draft: each repository's HEAD from its status, and the paths the status names, copied, since a status
// batch replaces the table they lie in. The job lists the untracked folders and reads the files' texts; rt_review_checkpoint
// starts it.
dd_status rt_review_checkpoint_save(void)
{
	rt_app* app = rt_state();
	if (app->checkpoint.running)
	{
		return DD_OK;
	}
	rev_job* job = &checkpoint_job;
	rev_job_release(job);
	rev_job_begin_arena(job);
	rev_list heads;
	rev_list oids;
	rev_list named;
	memset(&heads, 0, sizeof heads);
	memset(&oids, 0, sizeof oids);
	memset(&named, 0, sizeof named);
	size_t* named_ends = app->workspace.repo_count == 0 ? NULL
	                                                    : dd_arena_array(&job->arena, app->workspace.repo_count,
	                                                                     sizeof *named_ends, _Alignof(size_t));
	dd_status st = app->workspace.repo_count != 0 && named_ends == NULL ? DD_NO_MEMORY : DD_OK;
	for (size_t i = 0; st == DD_OK && i < app->workspace.repo_count; ++i)
	{
		rt_repo repo;
		rt_repo_status status;
		if (!rt_workspace_repo_at(i, &repo) || !repo.git || !rt_workspace_repo_status(i, &status) || !status.known)
		{
			continue;
		}
		const dd_string repo_path = dd_arena_string(&job->arena, repo.path);
		if (!rev_list_push(&job->arena, &heads, repo_path) ||
		    !rev_list_push(&job->arena, &oids, dd_arena_string(&job->arena, status.head_oid)))
		{
			st = DD_NO_MEMORY;
			break;
		}
		const size_t files = rt_workspace_status_count(i);
		for (size_t j = 0; st == DD_OK && j < files; ++j)
		{
			dd_string path;
			uint32_t code = 0;
			if (!rt_workspace_status_at(i, j, &path, &code) || path.len == 0)
			{
				continue;
			}
			const dd_string copy = dd_arena_string(&job->arena, path);
			if (copy.len != path.len || !rev_list_push(&job->arena, &named, copy))
			{
				st = DD_NO_MEMORY;
			}
		}
		named_ends[heads.count - 1] = named.count;
	}
	if (st != DD_OK || heads.count == 0)
	{
		rev_job_release(job);
		return st != DD_OK ? st : DD_INVALID_ARGUMENT;
	}
	job->repo_paths = heads.items;
	job->repo_oids = oids.items;
	job->repo_count = heads.count;
	job->named = named.items;
	job->named_ends = named_ends;
	return rt_review_checkpoint();
}

// Worker: the files the draft names, each once, in its order: a named file, or the files of a named untracked folder and
// the folders below it, at most REV_UNTRACKED_BUDGET a repository.
static dd_status rev_list_checkpoint(rev_job* job)
{
	rev_list dirty;
	memset(&dirty, 0, sizeof dirty);
	size_t first = 0;
	for (size_t r = 0; r < job->repo_count; ++r)
	{
		const dd_string repo_path = job->repo_paths[r];
		size_t budget = REV_UNTRACKED_BUDGET;
		for (size_t j = first; j < job->named_ends[r]; ++j)
		{
			const dd_string path = job->named[j];
			dd_status st = DD_OK;
			if (path.p[path.len - 1] == '/')
			{
				st = rev_expand_untracked(job, repo_path, path, &dirty, &budget);
			}
			else
			{
				const dd_string abs = rev_join_path(&job->arena, repo_path, path);
				if (abs.p == NULL || (!rev_list_has(&dirty, abs) && !rev_list_push(&job->arena, &dirty, abs)))
				{
					st = DD_NO_MEMORY;
				}
			}
			if (st != DD_OK)
			{
				return st;
			}
		}
		first = job->named_ends[r];
	}
	job->dirty = dirty.items;
	job->dirty_count = dirty.count;
	return DD_OK;
}

// Worker: the texts of the draft's files, each read once, within the checkpoint's budget, packed with the HEADs.
static dd_status rev_read_checkpoint(rev_job* job, const dd_block** out)
{
	*out = NULL;
	const dd_status listed = rev_list_checkpoint(job);
	if (listed != DD_OK)
	{
		return listed;
	}
	rev_checkpoint_file* files = job->dirty_count == 0 ? NULL
	                                                   : dd_arena_array(&job->arena, job->dirty_count, sizeof *files,
	                                                                    _Alignof(rev_checkpoint_file));
	if (job->dirty_count != 0 && files == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	uint64_t total = 0;
	for (size_t i = 0; i < job->dirty_count; ++i)
	{
		dd_view_u8 bytes;
		bool too_large = false;
		const dd_status status = rt_disk_read_file(job->dirty[i], (uint64_t)RT_REVIEW_TEXT_MAX, &job->arena, &bytes,
		                                           &too_large);
		if ((status != DD_OK && status != DD_NOT_FOUND) || too_large)
		{
			continue;
		}
		if (total + bytes.len > (uint64_t)RT_CHECKPOINT_BYTES_MAX)
		{
			continue;
		}
		total += bytes.len;
		files[n].key = rev_path_key(&job->arena, job->dirty[i]);
		if (files[n].key.len != job->dirty[i].len)
		{
			return DD_NO_MEMORY;
		}
		files[n].text = ld_string_make(bytes.p, bytes.len);
		files[n].exists = status == DD_OK;
		n += 1;
	}
	return rev_checkpoint_pack(job->time, job->repo_paths, job->repo_oids, job->repo_count, files, n, &job->arena, out);
}

static void checkpoint_work(void* ctx, rt_ticket ticket)
{
	rev_job* job = (rev_job*)ctx;
	const dd_block* result = NULL;
	if (rev_read_checkpoint(job, &result) != DD_OK)
	{
		result = NULL;
	}
	rt_job_deliver(job->jobs, ticket, result);
}

dd_status rt_review_checkpoint(void)
{
	rt_app* app = rt_state();
	rev_job* job = &checkpoint_job;
	if (!job->arena_ready || app->checkpoint.running)
	{
		return DD_INVALID_ARGUMENT;
	}
	job->jobs = &app->jobs;
	job->time = (int64_t)time(NULL);
	job->ticket = rt_job_begin(&app->jobs, RT_JOB_CHECKPOINT);
	app->checkpoint.generation = job->ticket.generation;
	app->checkpoint.running = true;
	job->active = true;
	const dd_status st = rt_job_run(&app->jobs, job->ticket, checkpoint_work, job);
	if (st != DD_OK)
	{
		app->checkpoint.running = false;
		rev_job_release(job);
	}
	return st;
}

void rt_review_checkpoint_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	app->checkpoint.running = false;
	const bool current = result != NULL && ticket.generation == app->checkpoint.generation;
	rev_job_release(&checkpoint_job);
	if (!current)
	{
		rt_block_free(result);
		return;
	}
	rt_input* input = NULL;
	for (size_t i = 0; i < REV_CHECKPOINT_VERSIONS && input == NULL; ++i)
	{
		if (rt_input_is_free(&checkpoint_versions[i])) input = &checkpoint_versions[i];
	}
	if (input == NULL)
	{
		rt_block_free(result);
		return;
	}
	rt_input_init(input, result);
	rt_input* old = app->checkpoint.input;
	app->checkpoint.input = input;
	if (old != NULL)
	{
		rt_input_release(old);
	}
	// The review starts again from this checkpoint: what it shows is the changes since it, with no marks carried over
	app->review.generation = 0;
	rev_clear_review(&app->review);
	rev_clear_marks(&app->review);
	rt_review_restart();
}

static bool clear_checkpoint(rt_checkpoint_state* checkpoint)
{
	rt_input* old = checkpoint->input;
	checkpoint->generation = 0;
	if (old == NULL)
	{
		return false;
	}
	checkpoint->input = NULL;
	rt_input_release(old);
	return true;
}

dd_status rt_review_checkpoint_clear(void)
{
	rt_app* app = rt_state();
	if (!clear_checkpoint(&app->checkpoint))
	{
		return DD_OK;
	}
	app->review.generation = 0;
	rev_clear_review(&app->review);
	rt_review_restart();
	return DD_OK;
}

void rt_review_reset_workspace(void)
{
	rt_app* app = rt_state();
	(void)clear_checkpoint(&app->checkpoint);
	app->review.generation = 0;
	rev_clear_review(&app->review);
	rev_clear_marks(&app->review);
	review_again = false;
	rt_review_clear_notes();
	app->review.due_ms = 0;
	if (app->shell.timer_review)
	{
		(void)rt_ui_timer(RT_ACT_SHELL_TIMER_REVIEW, 0);
		app->shell.timer_review = false;
	}
	rt_flow_invalidate(RT_INVALID_REVIEW | RT_INVALID_LISTS | RT_INVALID_STATUS);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The findings and the shutdown

bool rt_review_has_findings(void)
{
	rt_review_state* rs = &rt_state()->review;
	size_t count = 0;
	const rev_entry_rec* entries = rev_entries_of(rs->block, &count);
	for (size_t i = 0; i < count; ++i)
	{
		if (entries[i].warnings + entries[i].cautions > 0 && !rev_entry_reviewed(rs, rs->block, &entries[i]))
		{
			return true;
		}
	}
	return false;
}

void rt_review_stop(void)
{
	rt_app* app = rt_state();
	app->review.due_ms = 0;
	if (app->shell.timer_review)
	{
		if (rt_ui_window() != NULL) (void)rt_ui_timer(RT_ACT_SHELL_TIMER_REVIEW, 0);
		app->shell.timer_review = false;
	}
	rev_job_release(&review_job);
	rev_job_release(&checkpoint_job);
	app->review.running = false;
	app->checkpoint.running = false;
	review_again = false;
	rev_clear_review(&app->review);
	rev_clear_marks(&app->review);
	marks_ready = false;
	app->notes.items = NULL;
	app->notes.count = 0;
	app->notes.cap = 0;
	if (notes_ready)
	{
		dd_arena_free(&app->notes.arena);
		notes_ready = false;
	}
	if (app->checkpoint.input != NULL)
	{
		rt_input* old = app->checkpoint.input;
		app->checkpoint.input = NULL;
		rt_input_release(old);
	}
}
