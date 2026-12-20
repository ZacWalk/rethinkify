// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the folder watch and what follows a change (app_disk.cpp, and the tree's listing in app.cpp). A loop thread reads
// the workspace's change notifications and posts RT_POST_DISK_CHANGED; the UI thread settles a burst for
// RT_DISK_SETTLE_MS, then compares each open document with its file (reloading an unedited one, closing an unedited one whose
// file went, and saying so of an edited one), asks git again, and lists the workspace again (RT_JOB_DISK), off the UI thread.
// The loop thread never reads rt_state(), and it closes its own watch when it ends.

#ifndef RT_DISK_H
#define RT_DISK_H

#include "rt_base.h"

#include "rt_job.h"

#include "libdesktop/sys/loop.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What the settle decided for one open document, remembered between settles for as long as it stays open (keyed by its path).
typedef struct rt_disk_mark
{
	uint64_t key;      // rt_path_key of the document's path; zero for a free mark
	bool missing;      // its file was found gone, and the document kept
	uint64_t conflict; // the file time of the edits it was last told were kept over a change; zero for none
} rt_disk_mark;

// What the file system and the document said at a settle.
typedef struct rt_disk_facts
{
	bool gone;          // the file is confirmed missing
	bool found;         // the file is there
	uint64_t file_time; // the file's modified time, in sys's unit
	uint64_t doc_time;  // the disk time the document was read with
	bool modified;      // the document has edits not saved
	bool active;        // the document is the one shown
} rt_disk_facts;

typedef enum rt_disk_decision
{
	RT_DISK_NONE,     // nothing to do
	RT_DISK_RELOAD,   // read the unedited document again (rt_flow_reload)
	RT_DISK_CLOSE,    // close the unedited, inactive document whose file went (rt_flow_close)
	RT_DISK_MISSING,  // the file of an edited document went: said of the active one
	RT_DISK_CONFLICT, // the file of an edited document changed: said of the active one
} rt_disk_decision;

// The disk state (rt_app.disk): the watch's thread, the settle, the listing's inputs and the expanded folders.
typedef struct rt_disk_state
{
	sys_loop loop;       // the watch's thread; zeroed until rt_disk_start, and it does not move while it runs
	bool watching;       // a watch is open and its loop runs
	uint64_t changed_ms; // the monotonic time of the newest change not yet settled; zero when none waits
	uint32_t generation; // the newest listing requested
	uint32_t
		table_generation; // the workspace table generation the newest listing read: a listing of another is dropped
	rt_input inputs[RT_JOB_QUEUE_MAX]; // the listing requests started and not yet taken, in a ring by count
	uint32_t started;                  // listings accepted so far
	dd_arena expanded_text;            // the expanded folders' paths, relative to the root, growable
	dd_string* expanded;               // the folders the tree has expanded, in expanded_text
	size_t expanded_count;
	size_t expanded_cap;
	rt_disk_mark marks[RT_RESIDENT_DOCUMENTS];
} rt_disk_state;

// Makes folder the workspace: scans its repositories, watches it, lists it and reads the repositories' status. An empty
// folder forgets the workspace.
dd_status rt_disk_set_root(dd_string folder);

// Opens the watch on root and starts its loop. An earlier watch is stopped first. A root that is not a folder watches nothing.
dd_status rt_disk_start(dd_string root);

// Stops the loop, which closes the watch, and waits for it to end.
void rt_disk_stop(void);

// UI thread: the loop posted a change (RT_POST_DISK_CHANGED). Starts the settle delay, or restarts it.
void rt_disk_changed(void);

// UI thread: the settle timer fired (RT_ACT_SHELL_TIMER_DISK). When the burst has settled, checks the open documents, reads
// the repositories' status again and lists the workspace again; until then it waits.
void rt_disk_settled(void);

// RT_JOB_DISK: a listing has arrived. Replaces the workspace's listing when it is current; otherwise the block is freed.
void rt_disk_job_done(rt_ticket ticket, const dd_block* result);

// Expands a lazy folder of the tree: relative is its path from the root, with '/' between its parts. Its entries are listed
// one level at a time, and the listing is read again.
dd_status rt_disk_expand(dd_string relative);

// Lists the workspace again now (the Refresh command).
dd_status rt_disk_list(void);

// Reads a file whole into arena, up to max_bytes: too_large is set, and bytes left empty, for a longer file. Its status is
// the system's, so a file that is not there answers DD_NOT_FOUND.
dd_status rt_disk_read_file(dd_string path, uint64_t max_bytes, dd_arena* arena, dd_view_u8* bytes, bool* too_large);

// Whether a settle is due: the burst that began at changed_ms has been quiet for RT_DISK_SETTLE_MS at now_ms.
bool rt_disk_settle_due(uint64_t changed_ms, uint64_t now_ms);

// What a settle does for one open document, given what the file system and the document say. It changes the mark the document
// keeps: a missing file is kept as missing, and the edits of a changed file are said once per change.
rt_disk_decision rt_disk_decide(const rt_disk_facts* facts, rt_disk_mark* mark);

#endif
