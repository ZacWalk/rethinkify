// This file is part of Rethinkify, a fast, simple code browser.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.5, 2.8 and 3.1). The owner
// refines this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: git's read-only runs: the argument lists the program uses, the git executable, and the History view's worker reads
// (a page of commits, a commit's files, and one file's diff). Git is only read: no argument list here writes anything.

#ifndef RT_GIT_H
#define RT_GIT_H

#include "rt_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The git state (rt_app.git): the git executable.
typedef struct rt_git_state
{
	bool located;   // the executable has been looked for
	dd_arena text;  // the executable's path, growable
	dd_string path; // in text; empty when none was found
} rt_git_state;

// ---- The History view's worker reads -------------------------------------------------------------------------------------

typedef struct rt_git_source
{
	dd_string name;
	dd_string path;
} rt_git_source;

typedef struct rt_git_reader
{
	dd_string git;
	bool (*cancelled)(void* ctx); // optional; checked between processes and while reading their output
	void* ctx;
} rt_git_reader;

typedef struct rt_git_entry
{
	dd_ref name;
	dd_ref repo; // repository folder
	dd_ref hash; // full object id
	dd_ref author;
	dd_ref subject;
	int64_t timestamp;
} rt_git_entry;

typedef struct rt_git_file
{
	dd_ref path;
	dd_ref old_path; // source of a rename, otherwise empty
	char status;
} rt_git_file;

// One result per call, released with rt_block_free. Increase limit for a longer newest-first prefix.
dd_status rt_git_timeline(const rt_git_reader* reader, const rt_git_source* repos, size_t count, uint32_t limit,
                          const dd_block** out);
const rt_git_entry* rt_git_entries(const dd_block* result, size_t* count);
bool rt_git_more(const dd_block* result);

// Compare with the first parent, or the empty tree for a root. Pass both paths of the selected file to rt_git_patch.
dd_status rt_git_changed_files(const rt_git_reader* reader, dd_string repo, dd_string hash, const dd_block** out);
const rt_git_file* rt_git_files(const dd_block* result, size_t* count);
dd_status rt_git_patch(const rt_git_reader* reader, dd_string repo, dd_string hash, dd_string path, dd_string old_path,
                       const dd_block** out);
dd_string rt_git_patch_text(const dd_block* result);

// ---- Files at a revision ---------------------------------------------------------------------------------------------

typedef struct rt_git_blob
{
	dd_string path; // the caller's: below the repository, with '/'
	dd_string text; // its text at the revision, each line ended by a line feed alone
	bool found;     // the revision has a file at the path
} rt_git_blob;

// Reads every blob's text at rev with one git process, as starting git costs more than reading a file: text lies in
// arena, and scratch is restored. An error is the whole run's, and leaves every blob not found. A path that holds a line
// break cannot be asked for this way and is an invalid argument.
dd_status rt_git_read_blobs(dd_string git, dd_string repo, dd_string rev, rt_git_blob* blobs, size_t count,
                            dd_arena* arena, dd_arena* scratch);

// ---- Argument lists (strictly read-only) -----------------------------------------------------------------------------

// The argument lists, built in arena. Each string of a list lies in the arena.
dd_status rt_git_status_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
dd_status rt_git_numstat_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
dd_status rt_git_show_arguments(dd_string repo, dd_string path, dd_string rev, dd_arena* arena, dd_slice_string* args);
// The objects named on standard input, one a line, each answered by a header line and its bytes.
dd_status rt_git_batch_arguments(dd_string repo, dd_arena* arena, dd_slice_string* args);
// The files whose text at HEAD differs from their text at rev, a full object id: what the commits since rev changed.
dd_status rt_git_committed_arguments(dd_string repo, dd_string rev, dd_arena* arena, dd_slice_string* args);

// Whether a folder is on a Windows drive as WSL mounts one, /mnt/c or /mnt/c/...: a checkout Git for Windows made, whose
// working files have the line endings its own default, core.autocrlf=true, gave them.
bool rt_git_on_windows_drive(dd_string folder);

// The git executable: found once on the PATH and kept, or set by a test. Empty when none is found.
dd_status rt_git_locate(void);
dd_string rt_git_executable(void);
dd_status rt_git_set_executable(dd_string path);

#endif
