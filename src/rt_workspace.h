// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the workspace - the folder the user opened, the repositories in it (a .git folder, or a CMake or Cargo project,
// marks one), the read-only status runs of each repository (RT_JOB_GIT, with git's exact argument lists from rt_git.h), and
// the workspace's listing, which the Files tree, quick open and the index read. The repository table and the listing are each
// one packed block, replaced as a whole.

#ifndef RT_WORKSPACE_H
#define RT_WORKSPACE_H

#include "rt_base.h"

#include "rt_job.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A repository of the workspace. Its strings lie in the table's block.
typedef struct rt_repo
{
	dd_string path;   // the folder that holds the repository's marker, from the root down
	dd_string name;   // the folder's name as the tree shows it: its own name, or "group/name" in a group
	bool git;         // a .git entry is beside it: status and history are read
	uint32_t files;   // files the status run reported; zero until a status arrives
	uint32_t changed; // files with changes in the status run
} rt_repo;

// The status of one repository, as the status bar and the tree show it. Its strings lie in the table's block.
typedef struct rt_repo_status
{
	bool known;         // a status run answered; false when none did
	dd_string branch;   // the branch checked out; "(detached)" when HEAD names a commit
	dd_string head_oid; // the commit HEAD names, empty before the first commit
	dd_string upstream;
	dd_string error; // why status is unavailable; empty before the first attempt and after success
	int32_t ahead;
	int32_t behind;
	uint32_t changed; // files changed, renamed or copied, and those with unresolved conflicts
	uint32_t untracked;
} rt_repo_status;

// One path git reports in a repository's working tree against HEAD. Its path is from the repository's top, with '/'.
typedef struct rt_file_status
{
	dd_ref path;
	uint32_t code; // M modified, A added, D deleted, R renamed, C copied, T type changed, U untracked, ! unmerged
	int32_t added; // lines added and removed, -1 where git counted none
	int32_t removed;
} rt_file_status;

// What changed in a folder, summed over everything below it. The repository's own is the folder with an empty path.
typedef struct rt_folder_status
{
	dd_ref path;
	uint32_t files;
	uint32_t added;
	uint32_t removed;
} rt_folder_status;

// One status run in flight, from its start until its take. Its work reads the run through its context.
typedef struct rt_workspace_run
{
	rt_input input; // the repositories the run reads: a table block, one record per repository, released by the take
	dd_string git;  // the executable: a view of rt_git's text, which holds still while a run is in flight
	uint32_t generation; // the table generation the run answers
} rt_workspace_run;

// The workspace state (rt_app.workspace): the root, the repository table, the listing and the status runs.
typedef struct rt_workspace_state
{
	dd_arena text;  // the root's copy, growable
	dd_string root; // the workspace folder, a copy in text; empty for none
	const dd_block*
		repos; // the repository table (RWSP): repo records and their strings, rebuilt by each scan and status
	size_t repo_count;
	const dd_block* files;  // the listing rt_workspace_files returns, replaced by each listing; null until one exists
	uint32_t files_version; // bumped each time files is replaced or forgotten (rt_workspace_files_version)
	uint32_t
		generation; // bumped by each scan; a status run answers the table it read, and another generation is dropped
	rt_workspace_run
		runs[RT_JOB_QUEUE_MAX]; // the status runs started and not yet taken: run n is in slot n % RT_JOB_QUEUE_MAX
	uint32_t started;           // status runs accepted so far
} rt_workspace_state;

// Flags of a listing entry (rt_workspace_file.flags).
enum
{
	RT_WORKSPACE_ENTRY_FOLDER = 1u << 0, // a folder; a file has neither flag
	RT_WORKSPACE_ENTRY_LAZY = 1u << 1, // a folder the listing does not read until it is opened: it holds no entries yet
};

// The repository an entry of the listing is in when none is.
#define RT_WORKSPACE_NO_REPO UINT32_MAX

// One entry of the workspace's listing (rt_workspace_files), in tree order: a folder is followed by the entries below it,
// and below counts them. Its refs are resolved against the listing's block.
typedef struct rt_workspace_file
{
	dd_ref path; // relative to the root, with '/' separators, as git writes them
	dd_ref name; // the last part of path
	uint64_t size;
	int64_t modified; // sys's time unit; zero where the file system keeps none, and for a folder
	uint32_t repo;    // the index of the repository in the table, RT_WORKSPACE_NO_REPO for none
	uint32_t flags;   // RT_WORKSPACE_ENTRY_*
	uint32_t below;   // the entries below a folder, which follow it in the listing; zero for a file
	uint32_t reserved;
} rt_workspace_file;

// ---- Repositories and their markers (pure, read the folders named) -----------------------------------------------------

// Whether a folder is a repository of its own: a .git entry, a CMake project or a Cargo project is beside it.
bool rt_workspace_is_repository(dd_string folder);

// Whether a folder is a group of repositories: not one itself, with a repository folder directly below it.
bool rt_workspace_is_repository_group(dd_string folder);

// Folders the workspace never shows or walks: caches, build output and version control's own, by name, in any case.
bool rt_workspace_is_artifact_folder(dd_string name);

// Scans root on the UI thread and replaces the table in name order. A Git root stands alone; a project root can also
// contain Git checkouts directly or in groups. The listing is left as it is: rt_disk replaces it.
dd_status rt_workspace_scan(dd_string root);

// Forgets the workspace: the table, the status and the listing.
void rt_workspace_reset(void);

// The number of repositories and their record, valid until the table is replaced. False for an index out of range.
bool rt_workspace_repo_at(size_t index, rt_repo* out);

// The status of repository index, as its last status run answered. known is false until one has.
bool rt_workspace_repo_status(size_t index, rt_repo_status* out);

// The status of a path in repository index: its own entry, or the entry of the untracked folder that holds it. False when none.
bool rt_workspace_file_status(size_t index, dd_string path, rt_file_status* out);

// The status entries of repository index, from its last status run: their number, and the entry at file (zero-based): its path,
// from the repository's top with '/', and git's letter. False when there is no such entry.
size_t rt_workspace_status_count(size_t index);
bool rt_workspace_status_at(size_t index, size_t file, dd_string* path, uint32_t* code);

// The totals of a folder of repository index, by its path from the repository's top ("" for the repository).
bool rt_workspace_folder_status(size_t index, dd_string path, rt_folder_status* out);

// The text of a repository's status line: branch and change count in arena, a failure from the table, or empty.
dd_status rt_workspace_describe_status(size_t index, dd_arena* arena, dd_string* text);

// The repository that holds path, the innermost where they nest. False when none does.
bool rt_workspace_repo_of(dd_string path, rt_repo* out);

// The index of the repository that holds path, or RT_WORKSPACE_NO_REPO for none.
uint32_t rt_workspace_repo_index_of(dd_string path);

// ---- Status runs (RT_JOB_GIT) ---------------------------------------------------------------------------------------------

// Starts the read-only status run of every repository in the table (RT_JOB_GIT). DD_LIMIT when the job queue is full.
dd_status rt_workspace_status(void);

// Starts the read-only status run of the repository at repo, as a refresh after a change inside it does. While another run
// is in flight it reads every repository instead: a newer run supersedes the older one, so it must cover what the older
// one was to read. Nothing is done for a repository the table does not hold.
dd_status rt_workspace_status_repo(dd_string repo);

// RT_JOB_GIT: a status batch has arrived. It is merged into the table when its ticket is current and its generation is the
// table's; the block is freed either way.
void rt_workspace_job_done(rt_ticket ticket, const dd_block* result);

// The status of one repository as git reports it: a draft whose strings lie in the arena that read it, valid until that
// arena is restored.
typedef struct rt_status_file
{
	dd_string path; // from the repository's top, with '/' separators, unquoted
	uint32_t code;  // M modified, A added, D deleted, R renamed, C copied, T type changed, U untracked, ! unmerged
	int32_t added;  // lines added and removed, -1 where git counted none
	int32_t removed;
} rt_status_file;

// What changed in a folder of a draft: its path, as the repository's top relative path with no trailing '/'.
typedef struct rt_status_folder
{
	dd_string path;
	uint32_t files;
	uint32_t added;
	uint32_t removed;
} rt_status_folder;

typedef struct rt_status_draft
{
	dd_string branch;
	dd_string head_oid;
	dd_string upstream;
	dd_string error; // a failed status read's diagnostic; empty on success
	int32_t ahead;
	int32_t behind;
	uint32_t changed;
	uint32_t untracked;
	rt_status_file* files; // sorted by path once finished
	size_t file_count;
	size_t file_cap;
	rt_status_file* counts; // numstat's lines, as files with their counts
	size_t count_count;
	size_t count_cap;
	rt_status_folder* folders; // their totals, sorted by path once finished
	size_t folder_count;
} rt_status_draft;

// Reads one line of `git status --porcelain=v2 --branch` into draft. A trailing CR is dropped. The arena holds the draft's text.
dd_status rt_status_parse_line(rt_status_draft* draft, dd_string line, dd_arena* arena);

// Reads one line of `git diff HEAD --numstat` into draft's counts.
dd_status rt_status_count_line(rt_status_draft* draft, dd_string line, dd_arena* arena);

// Sorts the files by path, applies the counts to them, and totals each folder that holds a change.
dd_status rt_status_finish(rt_status_draft* draft, dd_arena* arena);

// Reads status and numstat into draft. An unavailable status sets known false and fills draft.error instead of file data.
// The arena holds the draft and the argument lists; scratch holds the process's buffers and is restored by each run.
dd_status rt_workspace_read_status(dd_string git, dd_string repo, dd_arena* arena, dd_arena* scratch,
                                   rt_status_draft* draft, bool* known);

// A path as git writes one it quotes (C escapes in double quotes) or as it is when it is not quoted.
dd_status rt_status_unquote(dd_string text, dd_arena* arena, dd_string* out);

// ---- The listing ------------------------------------------------------------------------------------------------------------

// One entry of a listing as the disk walk builds it. Its strings are copies that live until the pack.
typedef struct rt_workspace_entry
{
	dd_string path; // relative to the root, '/' between parts
	dd_string name; // the last part of path
	uint64_t size;
	int64_t modified;
	uint32_t repo;  // the repository index, RT_WORKSPACE_NO_REPO for none
	uint32_t flags; // RT_WORKSPACE_ENTRY_*
	uint32_t below; // the entries below a folder, which follow it
} rt_workspace_entry;

// Packs entries, in tree order, into a listing block the caller frees with rt_block_free or hands to rt_workspace_set_files.
dd_status rt_workspace_pack_listing(const rt_workspace_entry* entries, size_t count, const dd_block** out);

// Replaces the listing with files (null for none), freeing the one it replaces. UI thread.
void rt_workspace_set_files(const dd_block* files);

// The workspace's listing, as the Files tree lists it: every folder and file below the root, without the entries the ignore
// rules and .git leave out, in tree order. Null until a listing exists. The block lives until the next listing replaces it,
// and is read on the UI thread.
const dd_block* rt_workspace_files(void);

// The listing's version, which changes each time the listing is replaced or forgotten. What is made from a listing is kept
// with its version, not its address: a new listing may be given the address of the one it replaced.
uint32_t rt_workspace_files_version(void);

// The records of a listing from rt_workspace_files, and their number in *count. A ref in a record is resolved with
// dd_block_string(files, ref).
const rt_workspace_file* rt_workspace_files_in(const dd_block* files, size_t* count);

#endif
