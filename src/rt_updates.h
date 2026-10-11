// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8, 3.1 and 3.6). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the release check and the update offer (app_updates.cpp), and the crash-report policy and its post (web_crash_*,
// platform/crash_send.h). The check runs once at startup on RT_JOB_UPDATES, and the post on RT_JOB_CRASH; the question that
// offers a download, or says a manual check's outcome, is asked through rt_main_ask by rt_updates_show.

#ifndef RT_UPDATES_H
#define RT_UPDATES_H

#include "rt_base.h"

#include "rt_job.h"

#include "libdesktop/web/crash.h"

#include <stdbool.h>
#include <stdint.h>

// The updates state (rt_app.updates): the version offered, and the message a question shows.
typedef struct rt_updates_state
{
	dd_arena text;        // the version offered, a copy, growable
	dd_string available;  // the version offered in text; empty when none is
	bool offering;        // the message offers the download (the question then asks Download or Later)
	bool checking;        // a RT_JOB_UPDATES job is out
	bool manual;          // the job out was asked for by the user: its outcome is a message, not only a log line
	dd_arena messages;    // the message of the question, a copy, growable
	dd_string message;    // in messages; empty for none
	bool asked;           // the question that shows the message is open
	rt_input crash_input; // the folder and policy RT_JOB_CRASH reads; held from its start until its delivery is taken
} rt_updates_state;

// The outcome of a release check (rt_updates_latest_version).
typedef enum rt_release_kind
{
	RT_RELEASE_NONE, // no newer stable release: none published, a draft or a prerelease, or the same version or older
	RT_RELEASE_AVAILABLE, // a newer stable release, whose version is in version
	RT_RELEASE_FAILED,    // the check failed, and error says why
} rt_release_kind;

typedef struct rt_release_check
{
	rt_release_kind kind;
	dd_string version; // in the arena the check was given
	dd_string error;   // in the arena the check was given
} rt_release_check;

// Reads the outcome of a release check from its HTTP status and body, against the current version, as app_updates.cpp's
// latest_version does: 404 is no release yet, 0 is a failure to reach GitHub, 403 and 429 are its limit on requests, any
// other status but 200 is a failure, and the
// body must be a JSON object. A draft or a prerelease is no release; a leading 'v' is dropped from the tag; and each version
// is three unsigned numbers with dots between. The strings are copies in arena.
dd_status rt_updates_latest_version(int32_t status, dd_string body, dd_string current, dd_arena* arena,
                                    rt_release_check* out);

// Fetches the release of url (GitHub's latest release, or a data: URL in a test) and reads its outcome as
// rt_updates_latest_version does. A transfer that gives no answer is status 0.
dd_status rt_updates_read_release(dd_string url, dd_string current, dd_arena* arena, rt_release_check* out);

// Starts the release check (RT_JOB_UPDATES). A manual check (Help > Check for Updates) leaves its outcome as a message
// (rt_updates_message); an automatic one only leaves the offer. A manual request joins any check already in flight.
dd_status rt_updates_check_now(bool manual);

// Checks at desktop startup, but never for an agent or self-test run, nor again on a day whose check had an answer: a newer
// version that check found is then offered again without asking GitHub.
dd_status rt_updates_startup(bool agent);

// Opens the release page in the browser (Help > Download). A failure leaves its message for the window, and answers the
// status the system gave.
dd_status rt_updates_open_downloads(void);

// The message a manual check or an open left for the question, or empty for none. rt_updates_show asks it, and the answer
// clears it; rt_updates_message_done clears it without an answer.
dd_string rt_updates_message(void);
void rt_updates_message_done(void);

// RT_JOB_UPDATES: the release check has arrived. A result of a job that is no longer current is freed.
void rt_updates_job_done(rt_ticket ticket, const dd_block* result);

// The version offered, or empty when none is.
dd_string rt_updates_available_version(void);

// Asks the question that shows rt_updates_message, when there is one and no other question is open: Download and Later
// for an offer, OK otherwise. rt_ui_sync calls it.
void rt_updates_show(void);

// Sends the crash reports earlier desktop runs left in the data folder, subject to the user's crash-report setting, as
// rt_crash_send_in does.
dd_status rt_crash_start(void);

// Starts RT_JOB_CRASH, which sends the reports in folder under policy as rt_crash_send_pending does, over the network.
// The job reads a packed copy of folder and policy. DD_LIMIT while an earlier send is not yet taken; on any failure
// nothing is sent, and the reports wait for the next start. UI thread.
dd_status rt_crash_send_in(dd_string folder, web_crash_policy policy);

// RT_JOB_CRASH: a send has ended. It delivers no result.
void rt_crash_job_done(rt_ticket ticket, const dd_block* result);

// Sends the crash reports the earlier runs left in folder under stem, as C++'s send_crash_reports_left does: each one the policy
// lets through goes to diffractor.com, through transport where one stands in (the tests) and else the network. A folder with no
// report sends nothing; *sent, where given, is how many were sent.
dd_status rt_crash_send_pending(dd_string folder, dd_string stem, web_crash_policy policy,
                                const web_crash_transport* transport, size_t* sent, dd_error* error);

#endif
