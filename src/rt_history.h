// This file is part of Rethinkify.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

#ifndef RT_HISTORY_H
#define RT_HISTORY_H

#include "rt_job.h"
#include "libdesktop/ui.h"

typedef struct rt_history_list
{
	ui_view view;
	ui_box_state panel;
	ui_box_state header;
	ui_label_state heading;
	char title[96];
	ui_label_state count_label;
	char count_text[24];
	ui_separator_state rule;
	ui_list_state list;
	ui_button_state more;
	const dd_block* data;
	dd_arena rows;
	void* records; // the rows bound, in rows
	size_t selected;
} rt_history_list;

typedef struct rt_history_patch
{
	ui_view view;
	ui_box_state header;
	ui_label_state subject;
	char comment[2048];
	ui_label_state hash_label;
	char hash_text[16];
	ui_label_state heading;
	char title[1024];
	ui_label_state added_label;
	char added_text[32];
	ui_label_state removed_label;
	char removed_text[32];
	ui_separator_state rule;
	ui_code_state code;
	char find[256];
	txt_buffer* text;
	dd_arena ranges;
	uint32_t version;
} rt_history_patch;

typedef enum rt_history_step
{
	RT_HISTORY_IDLE,
	RT_HISTORY_LOG,
	RT_HISTORY_FILES,
	RT_HISTORY_PATCH,
} rt_history_step;

// Where a step under way lands once what it goes to has been read.
typedef enum rt_history_landing
{
	RT_HISTORY_LAND_NONE = 0,
	RT_HISTORY_LAND_FIRST = 1,     // the patch's first change
	RT_HISTORY_LAND_LAST = 2,      // its last change
	RT_HISTORY_LAND_LAST_FILE = 4, // with either: the commit's last file, rather than its first
} rt_history_landing;

typedef struct rt_history_work
{
	rt_jobs* jobs;
	rt_input input;
	uint32_t cancel;
	dd_status status;
} rt_history_work;

typedef struct rt_history_state
{
	rt_history_list commits;
	rt_history_list files;
	rt_history_patch patch;
	rt_history_work work;
	rt_history_step pending;
	rt_history_step running;
	uint32_t workspace;
	uint32_t limit;
	size_t older_from; // the first commit past those listed when older ones were asked for, or 0
	uint64_t restore_file;
	uint32_t landing; // what a step does with the files and the patch being read (rt_history_landing)
	bool shown;
	char message[512];
} rt_history_state;

dd_status rt_history_init(ui_window* window);
void rt_history_show(bool show);
void rt_history_refresh(void);
void rt_history_reset_workspace(void);
// Shows the panes of History or of Code; true when History was left, so the keyboard needs a place in Code.
bool rt_history_sync(ui_window* window);
// Goes to the next (forward) or previous change: in the patch, past its last or first one in the next or previous file, and
// past those in the next (older) or previous commit. The change is scrolled to and has the keyboard. False at the end.
bool rt_history_step_change(bool forward);
// Goes to the first change of the next or previous file, in the next or previous commit past the last or first file.
bool rt_history_step_file(bool forward);
// True when there is a commit to step through.
bool rt_history_can_step(void);
// Where the file shown is among its commit's files: *at from 1, or 0 while they are being read, and *count how many.
void rt_history_position(size_t* at, size_t* count);
// The commits read so far, which the address box searches; NULL when there are none.
const dd_block* rt_history_commits(void);
// Shows the commit at index of those.
void rt_history_select_commit(size_t index);
// Gives the keyboard to the commits.
void rt_history_focus(void);
void rt_history_job_done(rt_ticket ticket, const dd_block* result);
void rt_history_free(void);

#endif
