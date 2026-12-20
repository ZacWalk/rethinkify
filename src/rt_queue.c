// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP4. The Review queue (view_list_changes.h): the files the review sorts into three groups - what needs eyes, what
// to skim, and what is reviewed - as a tree over rt_review's entries, under the review's summary line. The queue keeps
// which groups are folded (the reviewed one starts folded), the cursor, and the records of its last bind. Its findings
// rows and notes are not drawn; the counts are the records' badges, without their colours.
#include "rt_queue.h"

#include "rt_app.h"
#include "rt_changes.h"
#include "rt_chrome.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_menu.h"
#include "rt_path.h"
#include "rt_review.h"
#include "rt_sidebar.h"
#include "rt_workspace.h"

#include "libdesktop/platform/clipboard.h"
#include "libdesktop/sys/launch.h"

#include <string.h>

// The queue's folded groups, cursor and scratch for building its rows.
typedef struct queue_state
{
	bool folded[RT_REVIEW_GROUP_COUNT];
	uint64_t cursor;
	dd_arena arena;
	dd_arena_mark mark;
	bool ready;
} queue_state;

static queue_state queue = {.folded = {false, false, true}};

// A group's header key: a key no path takes, since a path's key is a hash of it.
static uint64_t group_key(size_t group)
{
	return (UINT64_C(1) << 62) + (uint64_t)group;
}

// The group of a header's key, or RT_REVIEW_GROUP_COUNT when key is a file's.
static size_t group_of(uint64_t key)
{
	for (size_t g = 0; g < RT_REVIEW_GROUP_COUNT; ++g)
		if (group_key(g) == key) return g;
	return RT_REVIEW_GROUP_COUNT;
}

static uint64_t key_of_rel(dd_string rel)
{
	const uint64_t key = rt_path_key(rel);
	return key != 0 ? key : 1;
}

static dd_arena* reset_arena(void)
{
	if (!queue.ready)
	{
		dd_arena_init_growable(&queue.arena, rt_alloc(), 16 * 1024);
		queue.mark = dd_arena_save(&queue.arena);
		queue.ready = true;
	}
	dd_arena_restore(&queue.arena, queue.mark);
	return &queue.arena;
}

static bool git_status_failed(void)
{
	const size_t count = rt_state()->workspace.repo_count;
	for (size_t i = 0; i < count; ++i)
	{
		rt_repo_status status;
		if (rt_workspace_repo_status(i, &status) && status.error.len != 0) return true;
	}
	return false;
}

static void write_summary(char* out, size_t capacity, size_t total, size_t left)
{
	ld_string_buf b = ld_string_buf_make(dd_slice_u8_make((uint8_t*)out, capacity - 1));
	ld_string_buf_add(&b, dd_string_cstr("Review"));
	if (git_status_failed()) ld_string_buf_add(&b, dd_string_cstr(" \xC2\xB7 Git status unavailable"));
	if (total != 0 && left == 0)
	{
		ld_string_buf_add(&b, dd_string_cstr(" \xC2\xB7 all "));
		ld_string_buf_add_u64(&b, total);
		ld_string_buf_add(&b, dd_string_cstr(" reviewed"));
	}
	else if (total != 0)
	{
		ld_string_buf_add(&b, dd_string_cstr(" \xC2\xB7 "));
		ld_string_buf_add_u64(&b, left);
		ld_string_buf_add(&b, dd_string_cstr(" of "));
		ld_string_buf_add_u64(&b, total);
		ld_string_buf_add(&b, dd_string_cstr(" left"));
	}
	out[ld_string_buf_text(&b).len] = 0;
}

// A file's badge: its git counts and its finding chips, as the view's trailing cells.
static dd_string badge_text(dd_arena* arena, const rt_review_entry_view* view)
{
	ld_string_buf b = ld_string_buf_make(dd_arena_bytes(arena, 64));
	if (view->added_lines > 0)
	{
		ld_string_buf_add(&b, dd_string_cstr("+"));
		ld_string_buf_add_u64(&b, (uint64_t)view->added_lines);
	}
	if (view->removed_lines > 0)
	{
		if (ld_string_buf_text(&b).len > 0) ld_string_buf_add(&b, dd_string_cstr(" "));
		ld_string_buf_add(&b, dd_string_cstr("\xE2\x88\x92"));
		ld_string_buf_add_u64(&b, (uint64_t)view->removed_lines);
	}
	if (view->warnings > 0)
	{
		ld_string_buf_add(&b, dd_string_cstr(" W"));
		ld_string_buf_add_u64(&b, (uint64_t)view->warnings);
	}
	if (view->cautions > 0)
	{
		ld_string_buf_add(&b, dd_string_cstr(" C"));
		ld_string_buf_add_u64(&b, (uint64_t)view->cautions);
	}
	return ld_string_buf_text(&b);
}

void rt_queue_bind(void)
{
	rt_sidebar_view* v = &rt_state()->sidebar.view;
	dd_arena* arena = reset_arena();
	const size_t total = rt_review_entry_count();
	size_t counts[RT_REVIEW_GROUP_COUNT] = {0};
	size_t left = 0;
	for (size_t i = 0; i < total; ++i)
	{
		rt_review_entry_view view;
		if (!rt_review_entry_at(i, &view)) continue;
		++counts[view.group];
		if (view.group != RT_REVIEW_REVIEWED) ++left;
	}
	write_summary(v->review_summary_text, sizeof v->review_summary_text, total, left);

	rt_side_record* records = dd_arena_array(arena, total + RT_REVIEW_GROUP_COUNT, sizeof *records,
	                                         _Alignof(rt_side_record));
	if (records == NULL) return;
	uint32_t n = 0;
	for (size_t g = 0; g < RT_REVIEW_GROUP_COUNT; ++g)
	{
		rt_side_record* header = &records[n++];
		memset(header, 0, sizeof *header);
		header->key = group_key(g);
		ld_string_buf b = ld_string_buf_make(dd_arena_bytes(arena, 96));
		ld_string_buf_add(&b, rt_review_group_name((rt_review_group)g));
		ld_string_buf_add(&b, dd_string_cstr("  "));
		ld_string_buf_add_u64(&b, counts[g]);
		header->title = ld_string_buf_text(&b);
		header->has_children = counts[g] > 0;
		header->state = rt_sidebar_item_state(queue.cursor == header->key, queue.cursor == header->key,
		                                      !queue.folded[g]);
		for (size_t i = 0; i < total; ++i)
		{
			rt_review_entry_view view;
			if (!rt_review_entry_at(i, &view) || (size_t)view.group != g) continue;
			rt_side_record* r = &records[n++];
			memset(r, 0, sizeof *r);
			r->key = key_of_rel(view.rel_path);
			size_t cut = view.rel_path.len;
			while (cut > 0 && view.rel_path.p[cut - 1] != '/') --cut;
			r->title = dd_string_make(view.rel_path.p + cut, view.rel_path.len - cut);
			r->badge = badge_text(arena, &view);
			r->depth = 1;
			r->state = rt_sidebar_item_state(queue.cursor == r->key, queue.cursor == r->key, false);
		}
	}
	(void)rt_sidebar_bind(RT_SIDE_REVIEW, records, n, RT_SIDE_FIELDS_TREE, NULL);
}

// The review's entry whose file has key: true with it in out.
static bool find_entry(uint64_t key, rt_review_entry_view* out)
{
	const size_t total = rt_review_entry_count();
	for (size_t i = 0; i < total; ++i)
		if (rt_review_entry_at(i, out) && key_of_rel(out->rel_path) == key) return true;
	return false;
}

// Deleted files have no document to open, so their row opens Changes instead.
static void open_key(uint64_t key, bool entered)
{
	rt_review_entry_view view;
	if (!find_entry(key, &view)) return;
	const dd_status status = view.is_deleted ? rt_changes_show(view.path, false) : rt_flow_open_path(view.path, 0, 0);
	if (status == DD_OK && !entered) rt_flow_set_focus(RT_FOCUS_LIST);
}

static void fold(size_t group, bool folded)
{
	if (group >= RT_REVIEW_GROUP_COUNT) return;
	queue.folded[group] = folded;
	rt_flow_invalidate(RT_INVALID_REVIEW);
}

uint32_t rt_queue_event(ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_SELECT:
	{
		const uint64_t key = e->in.selection.focus;
		if (key == 0 || key == queue.cursor) return UI_DONE;
		queue.cursor = key;
		// A file selected alone opens, as a click or a step of the keyboard does; a range extended does not
		if (group_of(key) == RT_REVIEW_GROUP_COUNT && e->in.selection.count <= 1) open_key(key, false);
		return UI_DONE;
	}
	case UI_EV_OPEN:
	{
		const size_t group = group_of(e->item);
		if (group < RT_REVIEW_GROUP_COUNT) fold(group, !queue.folded[group]);
		else open_key(e->item, true);
		return UI_DONE;
	}
	case UI_EV_EXPAND: fold(group_of(e->item), false); return UI_DONE;
	case UI_EV_COLLAPSE: fold(group_of(e->item), true); return UI_DONE;
	case UI_EV_CONTEXT: rt_menu_open_side(view, RT_SIDE_REVIEW, e->item, e->in.point); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

dd_string rt_queue_path_of(uint64_t key)
{
	rt_review_entry_view view;
	if (group_of(key) < RT_REVIEW_GROUP_COUNT || !find_entry(key, &view)) return (dd_string){0};
	return view.path;
}

void rt_queue_menu_run(uint32_t op, uint64_t key)
{
	const dd_string path = rt_queue_path_of(key);
	if (path.len == 0) return;
	dd_error error = {0};
	switch ((rt_side_op)op)
	{
	case RT_SIDE_OP_OPEN: open_key(key, true); break;
	case RT_SIDE_OP_SHOW_CHANGES: (void)rt_changes_show(path, false); break;
	case RT_SIDE_OP_TOGGLE_REVIEWED:
		(void)rt_review_set_reviewed(path, !rt_review_is_reviewed(path));
		rt_flow_invalidate(RT_INVALID_REVIEW | RT_INVALID_STATUS);
		break;
	case RT_SIDE_OP_REVEAL: (void)sys_reveal_path(path, &error); break;
	case RT_SIDE_OP_COPY:
	{
		const pf_clip_data data = {.text = path};
		(void)pf_clipboard_set(&data);
		break;
	}
	case RT_SIDE_OP_COLLAPSE_FOLDERS:
	case RT_SIDE_OP_TOGGLE:
	case RT_SIDE_OP_EXPAND_ALL:
	case RT_SIDE_OP_COLLAPSE_ALL:
	case RT_SIDE_OP_REFRESH_SEARCH: break;
	}
}

// ---- Stepping through the review ------------------------------------------------------------------------------------

// One stop of the steps through the findings: a line of a file still to review with a finding above info, and the first
// such finding's message, in report order.
typedef struct finding_stop
{
	size_t entry;      // the entry's index in the model
	int32_t line;      // 0-based; -1 for the file
	dd_string message; // a view into the review's block
} finding_stop;

// Whether the queue is the sidebar page shown: search mode shows the Search page over it.
static bool queue_on_screen(void)
{
	return rt_queue_shown() && !rt_state()->flow.mode.search;
}

// The file Changes or the editor shows; empty when neither shows one.
static dd_string shown_path(void)
{
	if (rt_changes_shown()) return rt_changes_path();
	const rt_doc* active = rt_docs_active(&rt_state()->docs);
	return active != NULL ? rt_doc_path(active) : (dd_string){0};
}

// The entry the review's commands act on: the file Changes shows against HEAD or the checkpoint, else the queue's
// cursor while the queue shows, else the document. False when none of them is an entry.
static bool target_entry(rt_review_entry_view* out)
{
	const rt_app* app = rt_state();
	if (rt_changes_shown() && !app->changes.against_disk && rt_review_entry_of(rt_changes_path(), out)) return true;
	if (queue_on_screen())
	{
		const dd_string path = rt_queue_path_of(queue.cursor);
		if (path.len > 0 && rt_review_entry_of(path, out)) return true;
	}
	const rt_doc* active = rt_docs_active(&app->docs);
	return active != NULL && rt_review_entry_of(rt_doc_path(active), out);
}

// The file's row becomes the queue's cursor, its group unfolded, and is scrolled to while the queue shows. The rows are
// bound again at the next sync (RT_INVALID_REVIEW), not here: the tree's own event may be running.
static void select_row(uint64_t key, size_t group)
{
	queue.cursor = key;
	if (group < RT_REVIEW_GROUP_COUNT) queue.folded[group] = false;
	rt_sidebar_view* v = &rt_state()->sidebar.view;
	v->review.items.focus = key;
	v->review.items.anchor = key;
	if (queue_on_screen() && ui_view_shown(&v->view)) ui_reveal(&v->view, RT_SIDE_REVIEW, key);
	rt_flow_invalidate(RT_INVALID_REVIEW);
}

// Shows the entry's file and selects its row: its changes when changes is set or Changes shows against HEAD or the
// checkpoint, else the editor. A file whose changes cannot be shown opens in the editor.
static void go_to_file(const rt_review_entry_view* view, bool changes)
{
	const uint64_t key = key_of_rel(view->rel_path);
	const size_t group = (size_t)view->group;
	// The entry's strings lie in the review's block; the path is the step's own copy
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 1024);
	const dd_string path = dd_arena_string(&scratch, view->path);
	if (path.p != NULL)
	{
		if (view->is_deleted || changes || (rt_changes_shown() && !rt_state()->changes.against_disk))
		{
			rt_flow_record();
			if (rt_changes_show(path, false) != DD_OK && !view->is_deleted) (void)rt_flow_open_path(path, 0, 0);
		}
		else (void)rt_flow_open_path(path, 0, 0);
		select_row(key, group);
	}
	dd_arena_free(&scratch);
}

// The entries' indexes in the queue's order: what needs eyes, then what to skim, then what is reviewed, each group in
// the model's order. Null when there are none, or when arena refuses.
static size_t* queue_order(dd_arena* arena, size_t* count)
{
	const size_t total = rt_review_entry_count();
	*count = 0;
	if (total == 0) return NULL;
	uint8_t* groups = dd_arena_array(arena, total, sizeof *groups, _Alignof(uint8_t));
	size_t* order = dd_arena_array(arena, total, sizeof *order, _Alignof(size_t));
	if (groups == NULL || order == NULL) return NULL;
	for (size_t i = 0; i < total; ++i) groups[i] = (uint8_t)rt_review_group_of(i);
	size_t n = 0;
	for (size_t g = 0; g < RT_REVIEW_GROUP_COUNT; ++g)
		for (size_t i = 0; i < total; ++i)
			if (groups[i] == g) order[n++] = i;
	*count = n;
	return order;
}

// The first file the queue holds that is not reviewed: what needs eyes first, then what to skim. Once a file is marked
// it sits in the last group, so this is the file Mark Reviewed and Next goes to after it.
static bool first_to_review(rt_review_entry_view* out)
{
	const size_t total = rt_review_entry_count();
	for (size_t g = RT_REVIEW_NEEDS_EYES; g < RT_REVIEW_REVIEWED; ++g)
		for (size_t i = 0; i < total; ++i)
			if (rt_review_entry_at(i, out) && (size_t)out->group == g) return true;
	return false;
}

bool rt_queue_has_target(void)
{
	rt_review_entry_view view;
	return target_entry(&view);
}

bool rt_queue_mark_reviewed_next(void)
{
	rt_review_entry_view target;
	if (!target_entry(&target)) return false;
	if (target.group != RT_REVIEW_REVIEWED && rt_review_set_reviewed(target.path, true) != DD_OK)
	{
		rt_flow_message(dd_string_cstr("The file could not be marked reviewed."));
		return false;
	}
	rt_flow_invalidate(RT_INVALID_REVIEW | RT_INVALID_STATUS);
	rt_review_entry_view next;
	if (first_to_review(&next))
	{
		go_to_file(&next, false);
		return true;
	}
	if (rt_changes_shown()) rt_changes_close();
	char text[RT_CHROME_TEXT];
	ld_string_buf b = ld_string_buf_make(dd_slice_u8_make((uint8_t*)text, sizeof text));
	ld_string_buf_add(&b, rt_path_leaf(target.path));
	ld_string_buf_add(&b, dd_string_cstr(
							  " reviewed: that is everything. Set a checkpoint to start the next turn from here."));
	rt_flow_message(ld_string_buf_text(&b));
	return true;
}

bool rt_queue_step_changed_file(bool forward)
{
	if (rt_review_entry_count() == 0)
	{
		rt_flow_message(dd_string_cstr(git_status_failed()          ? "Git status is unavailable."
		                               : rt_review_has_checkpoint() ? "Nothing changed since the checkpoint."
		                                                            : "Nothing has changed."));
		return false;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 4096);
	size_t count = 0;
	const size_t* order = queue_order(&scratch, &count);
	bool moved = false;
	if (order != NULL && count > 0)
	{
		// From the file shown: the next in the queue's order, wrapping; the first or the last when it is not an entry
		const dd_string shown = shown_path();
		size_t at = count;
		rt_review_entry_view view;
		for (size_t i = 0; i < count && at == count && shown.len > 0; ++i)
			if (rt_review_entry_at(order[i], &view) && rt_path_compare(view.path, shown) == 0) at = i;
		const size_t next = at == count ? (forward ? 0 : count - 1)
		                                : (forward ? (at + 1) % count : (at + count - 1) % count);
		if (rt_review_entry_at(order[next], &view))
		{
			go_to_file(&view, true);
			moved = true;
		}
	}
	else rt_flow_message(dd_string_cstr("The changed files could not be listed."));
	dd_arena_free(&scratch);
	return moved;
}

// Every stop of the files still to review, in the queue's order and each file's report order, one per line: the first
// finding above info on a line is its stop. False when arena refuses; *stops is null when there are none.
static bool finding_stops(dd_arena* arena, finding_stop** stops, size_t* count)
{
	*stops = NULL;
	*count = 0;
	size_t order_count = 0;
	const size_t* order = queue_order(arena, &order_count);
	if (order == NULL) return rt_review_entry_count() == 0;
	size_t total = 0;
	size_t most = 0;
	rt_review_entry_view view;
	for (size_t i = 0; i < order_count; ++i)
	{
		if (!rt_review_entry_at(order[i], &view) || view.group == RT_REVIEW_REVIEWED) continue;
		const size_t n = rt_review_findings_of(view.path, NULL, 0);
		if (!dd_add_size(total, n, &total)) return false;
		if (n > most) most = n;
	}
	if (total == 0) return true;
	finding_stop* out = dd_arena_array(arena, total, sizeof *out, _Alignof(finding_stop));
	rt_review_finding_view* findings = dd_arena_array(arena, most, sizeof *findings, _Alignof(rt_review_finding_view));
	if (out == NULL || findings == NULL) return false;
	size_t n = 0;
	for (size_t i = 0; i < order_count; ++i)
	{
		if (!rt_review_entry_at(order[i], &view) || view.group == RT_REVIEW_REVIEWED) continue;
		size_t got = rt_review_findings_of(view.path, findings, most);
		if (got > most) got = most;
		const size_t first = n;
		for (size_t f = 0; f < got && n < total; ++f)
		{
			const rt_signal* signal = &findings[f].signal;
			if (signal->level == RT_SIGNAL_INFO) continue;
			bool seen = false;
			for (size_t k = first; k < n && !seen; ++k) seen = out[k].line == signal->line;
			if (!seen) out[n++] = (finding_stop){.entry = order[i], .line = signal->line, .message = signal->message};
		}
	}
	*stops = out;
	*count = n;
	return true;
}

bool rt_queue_step_finding(bool forward)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), 16 * 1024);
	finding_stop* stops = NULL;
	size_t count = 0;
	if (!finding_stops(&scratch, &stops, &count))
	{
		dd_arena_free(&scratch);
		rt_flow_message(dd_string_cstr("The review's findings could not be listed."));
		return false;
	}
	if (count == 0)
	{
		dd_arena_free(&scratch);
		rt_flow_message(dd_string_cstr(git_status_failed() ? "Git status is unavailable; the review may be incomplete."
		                                                   : "The review found nothing left to look at."));
		return false;
	}

	// From the finding chosen in the file shown; from the first or the last when none is chosen there
	rt_app* app = rt_state();
	const dd_string shown = shown_path();
	const uint64_t shown_key = shown.len > 0 ? rt_path_key(shown) : 0;
	rt_review_entry_view view;
	size_t at = count;
	if (shown_key != 0 && app->docview.finding_key == shown_key)
		for (size_t i = 0; i < count && at == count; ++i)
			if (stops[i].line == app->docview.finding_line && rt_review_entry_at(stops[i].entry, &view) &&
			    rt_path_compare(view.path, shown) == 0)
				at = i;
	const size_t next = at == count ? (forward ? 0 : count - 1)
	                                : (forward ? (at + 1) % count : (at + count - 1) % count);
	const finding_stop stop = stops[next];

	char said[RT_CHROME_TEXT];
	ld_string_buf b = ld_string_buf_make(dd_slice_u8_make((uint8_t*)said, sizeof said));
	ld_string_buf_add_u64(&b, (uint64_t)next + 1);
	ld_string_buf_add(&b, dd_string_cstr(" of "));
	ld_string_buf_add_u64(&b, (uint64_t)count);
	ld_string_buf_add(&b, dd_string_cstr(": "));
	ld_string_buf_add(&b, stop.message);
	const dd_string message = ld_string_buf_text(&b);

	const dd_string path = rt_review_entry_at(stop.entry, &view) ? dd_arena_string(&scratch, view.path)
	                                                             : (dd_string){0};
	if (path.p == NULL)
	{
		dd_arena_free(&scratch);
		return false;
	}
	const uint64_t row_key = key_of_rel(view.rel_path);
	const size_t row_group = (size_t)view.group;
	// The stop is the chosen finding: the editor shows its message over its line, and the next step goes on from it
	app->docview.finding_key = rt_path_key(path);
	app->docview.finding_line = stop.line;
	if (view.is_deleted || (rt_changes_shown() && !app->changes.against_disk))
	{
		// The changes stay the changes, revealed at the line once they are the file's
		rt_flow_record();
		if (rt_path_compare(rt_changes_path(), path) == 0) rt_changes_reveal(stop.line);
		else if (rt_changes_show(path, false) == DD_OK) rt_changes_reveal(stop.line);
		else if (!view.is_deleted) (void)rt_flow_open_path(path, stop.line < 0 ? 0 : stop.line, 0);
	}
	else (void)rt_flow_open_path(path, stop.line < 0 ? 0 : stop.line, 0);
	select_row(row_key, row_group);
	rt_flow_message(message);
	rt_flow_invalidate(RT_INVALID_DOCUMENT);
	dd_arena_free(&scratch);
	return true;
}

void rt_queue_toggle(void)
{
	const bool show_review = !rt_queue_shown() || rt_state()->flow.mode.search;
	rt_flow_set_search(false);
	rt_sidebar_select(show_review ? RT_TAB_REVIEW : RT_TAB_FILES);
}

bool rt_queue_shown(void)
{
	return rt_state()->sidebar.tab == RT_TAB_REVIEW;
}

void rt_queue_free(void)
{
	if (!queue.ready) return;
	dd_arena_free(&queue.arena);
	queue.mark = (dd_arena_mark){0};
	queue.ready = false;
}
