// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP2. The program's entry and its callbacks (rethinkify-design.md, sections 2.1, 3.1 and 3.3).

// Purpose: main (in main.c) runs the platform's loop (pf_run) with rt_start and rt_stop: start reads the command line and opens the
// window (rt_ui.h), and stop saves what the window holds. What the user does reaches the views' callbacks; the timers and
// the job deliveries reach their modules through rt_on_timer and rt_on_job_done, which the documents view calls. The
// shell's question is a modal dialog of its own view. main.c is the one file with main.

#ifndef RT_MAIN_H
#define RT_MAIN_H

#include "rt_base.h"

#include "rt_job.h"
#include "rt_ui.h"

#include "libdesktop/platform.h"
#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stdint.h>

enum
{
	// The most of a question's text the dialog shows; a longer one is cut.
	RT_MAIN_QUESTION_TEXT = 2048,
	RT_MAIN_BUTTON_TEXT = 32,
};

// The question dialog's controls.
typedef enum rt_question_id
{
	RT_QUESTION_COLUMN = 1,
	RT_QUESTION_TEXT,
	RT_QUESTION_BUTTONS,
	RT_QUESTION_FIRST,
	RT_QUESTION_SECOND,
	RT_QUESTION_THIRD,
} rt_question_id;

// The question dialog's block: its message and up to three buttons, which the style names and shows.
typedef struct rt_question_view
{
	ui_view view;
	ui_box_state column;
	ui_label_state text;
	char text_buffer[RT_MAIN_QUESTION_TEXT];
	ui_box_state buttons;
	ui_button_state first;
	char first_text[RT_MAIN_BUTTON_TEXT];
	ui_button_state second;
	char second_text[RT_MAIN_BUTTON_TEXT];
	ui_button_state third;
	char third_text[RT_MAIN_BUTTON_TEXT];
} rt_question_view;

// The shell's state (rt_app.shell): which timers are armed, the console mode's exit code, the question that is open and the
// newest status run of git, which an activation asks again after five seconds.
typedef struct rt_shell_state
{
	bool timer_search;
	bool timer_disk;
	bool timer_review;
	bool console_mode;
	bool self_test;
	int32_t console_exit_code;
	// The open question (rt_main_ask). question_answer receives the button's answer, and a close from outside answers what
	// the style's cancel is.
	bool question_open;
	bool question_answered; // a button answered, with question_given: the close that follows gives it
	rt_answer question_given;
	rt_ask question_style;
	rt_answer_fn question_answer;
	void* question_ctx;
	rt_question_view question;
	uint64_t git_refreshed_ms; // the monotonic time of the newest git status run an activation started
	// The window's (rt_ui_window.c): a modal question is open; a sync is posted and not yet run; the window may close
	// without asking, once the save question has been answered; the documents view's generation, which a worker's post
	// carries, read from any thread.
	bool modal;
	bool sync_posted;
	bool closing;
	uintptr_t docs_generation;
} rt_shell_state;

// The module's job-done function for a kind, which rt_on_job_done gives each delivery to. Null for RT_JOB_COUNT.
typedef void (*rt_job_done_fn)(rt_ticket ticket, const dd_block* result);

// pf_app.start: reads the command line (rt_cli.h), restores the session and opens the main window.
dd_status rt_start(void* ctx, const pf_start* start);

// pf_app.stop: saves the window's place and the settings and the session, stops the disk watch and the jobs, and frees what the
// process holds. The settings store is the platform's, and it is not closed here.
void rt_stop(void* ctx);

// A timer fired: timer is RT_ACT_SHELL_TIMER_SEARCH, _DISK or _REVIEW. Each calls its module's timer function.
void rt_on_timer(uint32_t timer);

// A worker delivered a result for kind (RT_POST_JOB_DONE): takes it and gives it to the module that owns the kind.
void rt_on_job_done(rt_job_kind kind);

rt_job_done_fn rt_main_job_done_of(rt_job_kind kind);

// The window gained the keyboard: git's status is read again when its last run is older than five seconds (C++ activate).
void rt_main_activated(void);

// The About document's text: the name, the version and the keyboard shortcuts, as C++'s make_about_text writes them. The text
// is a copy in arena.
dd_status rt_main_about_text(dd_arena* arena, dd_string* out);

// The About command: shows the program's about document (C++ on_about).
void rt_main_show_about(void);

// Asks the user a question, as C++'s ask does: the text is copied into the dialog, which shows until a button is pressed or
// it is closed, and then answer is called. One question is open at a time: false, with nothing asked, when another is open
// or the window is not; the caller then goes on as C++ does when no answer comes.
bool rt_main_ask(dd_string text, rt_ask style, rt_answer_fn answer, void* ctx);

// True while a question of rt_main_ask is open.
bool rt_main_question_open(void);

// Answers the open question as its button would, and closes it (what a test or the agent's close does).
void rt_main_answer(rt_answer answer);

#endif
