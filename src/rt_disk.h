// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef RT_DISK_H
#define RT_DISK_H

#include "rt_base.h"

#include "rt_job.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The saved content and outstanding checks for one open document.
typedef struct rt_disk_mark
{
	uint64_t key;      // rt_path_key of the document's path; zero for a free mark
	bool missing;      // its file was found gone, and the document kept
	uint64_t conflict; // the file time of the edits it was last told were kept over a change; zero for none
	bool content_conflict;
	bool verify; // a manual refresh still needs a read on the load strand
} rt_disk_mark;

typedef struct rt_disk_state
{
	uint32_t generation; // the newest listing requested
	uint32_t
		table_generation; // the workspace table generation the newest listing read: a listing of another is dropped
	rt_input inputs[RT_JOB_QUEUE_MAX]; // the listing requests started and not yet taken, in a ring by count
	uint32_t started;                  // listings accepted so far
	bool list_again;                   // coalesce refreshes while a listing is in flight
	dd_arena expanded_text;            // the expanded folders' paths, relative to the root, growable
	dd_string* expanded;               // the folders the tree has expanded, in expanded_text
	size_t expanded_count;
	size_t expanded_cap;
	rt_disk_mark marks[RT_RESIDENT_DOCUMENTS];
} rt_disk_state;

// Makes folder the workspace: scans its repositories, lists it and reads the repositories' status. An empty
// folder forgets the workspace.
dd_status rt_disk_set_root(dd_string folder);

// RT_JOB_DISK: a listing has arrived. Replaces the workspace's listing when it is current; otherwise the block is freed.
void rt_disk_job_done(rt_ticket ticket, const dd_block* result);

// Expands a lazy folder of the tree: relative is its path from the root, with '/' between its parts. Its entries are listed
// one level at a time, and the listing is read again.
dd_status rt_disk_expand(dd_string relative);

// Lists the workspace again now (the Refresh command).
dd_status rt_disk_list(void);

// Rediscover repositories and refresh the listing, indexes and current search.
void rt_disk_refresh(void);

// Reads a file whole into arena, up to max_bytes: too_large is set, and bytes left empty, for a longer file. Its status is
// the system's, so a file that is not there answers DD_NOT_FOUND. A file that keeps changing length as it is read answers
// DD_CHANGED: a short or long read is never given as the file.
dd_status rt_disk_read_file(dd_string path, uint64_t max_bytes, dd_arena* arena, dd_view_u8* bytes, bool* too_large);

#endif
