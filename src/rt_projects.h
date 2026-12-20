// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: project detection from the manifests (projects.cpp, RT_JOB_PROJECTS): each project's name (matched
// case-insensitively), folder, kind and its console, run, build and test command lines, the MSVC prefix, and the run overrides
// kept in settings. The CMake reads of rt_cmake run inside the same job, and their repositories' records are kept in the same
// block.

#ifndef RT_PROJECTS_H
#define RT_PROJECTS_H

#include "rt_base.h"

#include "rt_cmake.h"
#include "rt_job.h"
#include "rt_settings.h"

#include <stddef.h>
#include <stdint.h>

// The kinds of project, in the order of projects.h's kind.
typedef enum rt_project_kind
{
	RT_PROJECT_DD = 0,
	RT_PROJECT_JUST,
	RT_PROJECT_MAKE,
	RT_PROJECT_CMAKE,
	RT_PROJECT_CARGO,
	RT_PROJECT_DOTNET,
	RT_PROJECT_NODE,
	RT_PROJECT_PYTHON,
} rt_project_kind;

// The commands a project runs, as the project menu and the projects view name them. The console runs no command.
typedef enum rt_project_action
{
	RT_PROJECT_CONSOLE = 0,
	RT_PROJECT_RUN,
	RT_PROJECT_BUILD,
	RT_PROJECT_TEST,
	RT_PROJECT_ACTION_COUNT,
} rt_project_action;

// One detected project. Its strings lie in the projects block of the detection that found it, or in the session's run
// overrides, and are valid until the next detection or the next change of an override. The run command is the override the
// user set for its folder when there is one; the MSVC prefix is not in any command here (rt_projects_command adds it).
typedef struct rt_project
{
	rt_project_kind kind;
	dd_string name;       // as its manifest names it, else the folder's name
	dd_string folder;     // where its commands run
	dd_string repository; // the repository it is in, empty outside any
	dd_string detail;     // one short line: "dd", "just · run, build", "Cargo · binary", ".NET · Exe"
	dd_string commands[RT_PROJECT_ACTION_COUNT]; // the command line of each action; empty for none
	dd_string msvc_arch;                         // x64, arm64 or x86 when needs_msvc
	int32_t depth;                               // folders below its repository's root
	bool needs_msvc;                             // its CMake commands need Visual Studio's environment (Windows)
} rt_project;

// The projects state (rt_app.projects): the newest detection's block, and the inputs of the detections not yet taken.
typedef struct rt_projects_state
{
	const dd_block* block;             // the projects block (RPRJ) of the newest detection; null until one has arrived
	size_t count;                      // the projects in block
	uint32_t generation;               // the newest detection started; a result with another ticket is freed
	uint32_t started;                  // detections accepted, which number their input slots
	rt_input inputs[RT_JOB_QUEUE_MAX]; // a detection's input is in slot started % RT_JOB_QUEUE_MAX until it is taken
} rt_projects_state;

// The projects block (RPRJ): the newest detection's result, one packed block. Its records are packed in it, and its refs resolve
// against it. The CMake records of the repositories are kept in it too (rt_cmake_record_*).
#define RT_PROJECTS_MAGIC 0x4A525052u

typedef struct rt_project_record
{
	dd_ref name;
	dd_ref folder;
	dd_ref repository;
	dd_ref detail;
	dd_ref msvc_arch;
	dd_ref commands[RT_PROJECT_ACTION_COUNT];
	uint32_t kind;
	int32_t depth;
	uint32_t needs_msvc;
	uint32_t reserved;
} rt_project_record;

typedef struct rt_projects_block
{
	dd_block block;
	uint32_t project_count;
	uint32_t cmake_count;
	dd_span projects;     // rt_project_record[project_count]
	dd_span cmakes;       // rt_cmake_record[cmake_count]
	dd_ref vs_install;    // the Visual Studio installation the search found; empty for none
	uint32_t vs_searched; // the search ran in this job or an earlier one
	uint32_t reserved;
} rt_projects_block;

// Starts RT_JOB_PROJECTS: detects the projects of the workspace from its repositories and listing, and reads their CMake
// projects. DD_LIMIT when the job queue is full. With no root, the projects are cleared and nothing starts.
dd_status rt_projects_detect(void);

// RT_JOB_PROJECTS: the detection has arrived. A result with a stale ticket is freed; the block of the newest replaces the
// previous one, which is freed.
void rt_projects_job_done(rt_ticket ticket, const dd_block* result);

// The number of projects in the newest detection.
size_t rt_projects_count(void);

// The project at index, with its run override applied; false when index is out of range.
bool rt_projects_at(size_t index, rt_project* out);

// One root a detection reads: a repository's folder and name, or the workspace's own folder (is_repo false).
typedef struct rt_projects_root
{
	dd_string path;
	dd_string name;
	bool is_repo;
} rt_projects_root;

// The project of index in block, the packed result of a detection; false when the index is out of range. Its strings lie in
// block, so block outlives them. Run overrides are not applied: they belong to the session (rt_projects_at).
bool rt_projects_block_at(const dd_block* block, size_t index, rt_project* out);

// The detection without the job and the workspace: the projects the roots and manifest paths hold, packed as the job delivers
// them, or null when memory is refused. Tests use it; the app detects through rt_projects_detect.
const dd_block* rt_projects_detect_block(const rt_projects_root* roots, size_t root_count, const dd_string* manifests,
                                         size_t manifest_count, bool powershell, dd_string host, dd_string vs_install,
                                         bool vs_searched);

// The command line of an action of project index, built in arena: the run override, or the command the detection worked out,
// with the MSVC prefix when the command needs Visual Studio's environment. An empty command for the console.
dd_status rt_projects_command(size_t index, rt_project_action action, dd_arena* arena, dd_string* command);

// Sets the run command of project index, and saves it in the session's run overrides. An empty command removes the override.
dd_status rt_projects_set_run_override(size_t index, dd_string command);

// The index of the project whose folder is the deepest one holding path (the innermost, the later one of equal depth), or -1
// when no project holds it.
int32_t rt_projects_of_path(dd_string path);

// The name of a kind as the menus and the projects view show it: "dd", "just", "make", "CMake", "Cargo", ".NET", "Node" or
// "Python" (projects::kind_name). Static text.
dd_string rt_projects_kind_name(rt_project_kind kind);

// The projects block of the newest detection, which holds the CMake records (rt_cmake_record_*). Null until one has arrived.
// UI thread only; the block lives until the next detection replaces it.
const dd_block* rt_projects_newest_block(void);

// The /projects console report of folder, built in arena: the same detection, run synchronously on the calling thread over the
// folder's own listing, with the lines the C++ program prints. Nothing runs and nothing is written.
dd_status rt_projects_console(dd_string folder, dd_arena* arena, dd_string* text);

#endif
