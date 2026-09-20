// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 5). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: CMake projects (cmake_project.cpp): the presets of a folder, the File API replies of the build folder, the include
// folders of compile_commands.json, the include directives the resolver follows, and the Visual Studio and tool lookups. The
// reads run inside RT_JOB_PROJECTS (rt_projects.c), never on a job of their own. A repository's reads are packed into the
// projects block, and the accessors below read them there.

#ifndef RT_CMAKE_H
#define RT_CMAKE_H

#include "rt_base.h"

#include "libdesktop/text/json.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A configure preset as CMakePresets.json gives it (cmake_project.h's configure_preset). Its strings lie in the scratch arena
// of the read that made it.
typedef struct rt_cmake_configure
{
	dd_string name;
	dd_string display_name;
	dd_string description;
	dd_string generator;
	dd_string binary_dir;   // resolved against the project; the build folder of the preset
	dd_string architecture; // x64, x86, arm64, or empty for the host's default
	dd_string build_type;   // Debug, Release, RelWithDebInfo, MinSizeRel, or empty
	dd_string c_compiler;
	dd_string cxx_compiler;
	bool hidden;
	bool multi_config; // the generator has a configuration of its own: Visual Studio, Multi-Config or Xcode
	bool synthetic;    // synthesized from a bare CMakeLists.txt, which has no presets file
} rt_cmake_configure;

// A build preset (cmake_project.h's build_preset) and a test preset (test_preset): the configure preset they build, and the
// configuration.
typedef struct rt_cmake_build
{
	dd_string name;
	dd_string display_name;
	dd_string configure_preset;
	dd_string configuration;
	bool hidden;
	bool synthetic;
} rt_cmake_build;

typedef struct rt_cmake_test
{
	dd_string name;
	dd_string display_name;
	dd_string configure_preset;
	dd_string configuration;
	bool hidden;
	bool synthetic;
} rt_cmake_test;

// One target a configure wrote, from the File API (cmake_project.h's target_info).
typedef struct rt_cmake_target
{
	dd_string name;
	dd_string type;          // EXECUTABLE, STATIC_LIBRARY, SHARED_LIBRARY, MODULE_LIBRARY, ...
	dd_string artifact_path; // the primary artifact, resolved; empty when it has none
	dd_string config;        // the configuration it was read in
	bool from_dependency;
} rt_cmake_target;

// A CMake project as its folder holds it (cmake_project.h's project): the draft of one read. Its strings and arrays lie in the
// scratch arena the read was given, which the caller keeps while it uses them.
typedef struct rt_cmake_project
{
	bool valid;
	bool has_presets;
	bool has_cmakelists;
	dd_string name;
	dd_string root;
	const rt_cmake_configure* configure;
	size_t configure_count;
	const rt_cmake_build* build;
	size_t build_count;
	const rt_cmake_test* test;
	size_t test_count;
} rt_cmake_project;

// The state (rt_app.cmake): the Visual Studio installation that vswhere found, once per session, and the paths it holds.
typedef struct rt_cmake_state
{
	dd_arena cache;       // the paths below, growable
	bool vs_searched;     // vswhere has been asked in this session, with or without an answer
	dd_string vs_install; // in cache; empty when none was found
} rt_cmake_state;

// Reads the CMake project of folder into out: CMakePresets.json and CMakeUserPresets.json with their includes, or the synthetic
// Debug and Release of a bare CMakeLists.txt. Nothing is run and nothing is written. Off the UI thread, inside RT_JOB_PROJECTS.
// The project is not valid when folder holds no CMake files. Its strings and arrays are made in scratch.
dd_status rt_cmake_read(dd_string folder, dd_arena* scratch, rt_cmake_project* out);

// The same reading from presets text, for the tests: presets_json and user_presets_json are the files' texts, either may be empty.
dd_status rt_cmake_parse_presets(dd_string root, dd_string presets_json, dd_string user_presets_json, dd_string host,
                                 dd_arena* scratch, rt_cmake_project* out);

// The configure preset a project's commands use (default_configure_preset): a single-config Debug on the host's architecture,
// else a Debug, else the first. Null when the project has none.
const rt_cmake_configure* rt_cmake_default_configure(const rt_cmake_project* project);

// The build preset of configure_name (find_build_for): the one named like it, else the first that builds it. Null for none.
const rt_cmake_build* rt_cmake_build_for(const rt_cmake_project* project, dd_string configure_name);

// The first test preset of configure_name (test_presets_for), or null.
const rt_cmake_test* rt_cmake_test_for(const rt_cmake_project* project, dd_string configure_name);

// The target a project runs by default (default_run_target): a runnable one that is not a dependency's, named like the project when
// it is not a test, else the first non-test one, else the first runnable one. Null when none is runnable.
const rt_cmake_target* rt_cmake_default_run_target(const rt_cmake_target* targets, size_t count,
                                                   dd_string project_name);

// Whether a folder holds a CMake project: a CMakePresets.json, a CMakeUserPresets.json or a CMakeLists.txt beside it.
bool rt_cmake_is_project(dd_string folder);

// Writes the empty codemodel-v2 query under binary_dir, making binary_dir's folders as they are missing, so the configure that
// follows writes its File API replies (ensure_file_api_query). It is written only where it is missing. False when a folder
// cannot be made.
bool rt_cmake_ensure_file_api_query(dd_string binary_dir);

// Reads the targets of the File API replies under binary_dir, filtered to the configuration config (the first configuration
// when empty), into scratch, sorted by name (read_file_api_targets). Internal targets are left out.
dd_status rt_cmake_read_targets(dd_string binary_dir, dd_string config, dd_arena* scratch, const rt_cmake_target** out,
                                size_t* count);

// The include folders of binary_dir's compile_commands.json, each once, in the order the file gives them (read_compile_commands_
// includes). Scratch holds them.
dd_status rt_cmake_read_includes(dd_string binary_dir, dd_arena* scratch, const dd_string** out, size_t* count);

// The same from a file's text (parse_compile_commands_includes): each entry's directory is the base of its relative flags.
dd_status rt_cmake_parse_includes(dd_string compile_commands_json, dd_arena* scratch, const dd_string** out,
                                  size_t* count);

// Whether a file or a folder is at path (sys_path_state_get reports it). Never throws, and false on any failure.
bool rt_cmake_path_exists(dd_string path);

// Whether path is a folder.
bool rt_cmake_path_is_dir(dd_string path);

// The text of the file at path, whole, when it holds at least one byte and at most max_bytes; empty for any other file or a
// missing one (read_whole_file and read_small_text). The text is made in arena.
dd_string rt_cmake_read_text(dd_string path, uint64_t max_bytes, dd_arena* arena);

// Whether a target's name marks it a test, a smoke test or a benchmark (target_info::looks_like_test).
bool rt_cmake_looks_like_test(dd_string name);

// The #include directive a line holds (parse_include_directive): its name and whether it is angled. False for any other line.
bool rt_cmake_include_directive(dd_string line, dd_string* name, bool* angled);

// The file an include names (resolve_include_path): next to the including file for "..." includes, then in each folder of
// include_dirs, then next to the file for <...> includes. Writes the path into arena, empty when none is found.
dd_status rt_cmake_resolve_include(dd_string from_file, dd_string name, bool angled, const dd_string* include_dirs,
                                   size_t include_count, dd_arena* arena, dd_string* path);

// Locates vswhere.exe: the Installer's copy under ProgramFiles(x86). Writes its path into arena, empty when none is there or
// on a system without Visual Studio's installer.
dd_status rt_cmake_vswhere(dd_arena* arena, dd_string* path);

// Asks vswhere for the newest Visual Studio installation with the C++ x64 (or ARM64 host) tools, as the C++ program does: one
// call with the requirement, then without it when that prints nothing. Writes the installation into arena, empty for none. The
// process runs through the run_process seam, on the calling thread (a worker).
dd_status rt_cmake_find_vs(dd_arena* arena, dd_string* install);

// Finds an executable on PATH, in the usual folders of its system and in Visual Studio (find_tool). Writes its path into arena;
// empty when none is found.
dd_status rt_cmake_find_tool(dd_string name, dd_arena* arena, dd_string* path);

// The shared JSON reads of this package, over txt_json: a member's value (the last member of that name, as the C++ reader keeps
// it), TXT_JSON_NONE for none; a string's text or empty; a boolean or the fallback; and the count and kinds the readers test.
txt_json_node rt_json_member(const txt_json* doc, txt_json_node object, dd_string key);
dd_string rt_json_text(const txt_json* doc, txt_json_node node);
bool rt_json_bool(const txt_json* doc, txt_json_node node, bool fallback);
int64_t rt_json_integer(const txt_json* doc, txt_json_node node, int64_t fallback);
bool rt_json_is(const txt_json* doc, txt_json_node node, txt_json_kind kind);
// The members of an object, one per key: the position of a key's first member and its value the last one's.
size_t rt_json_member_count(const txt_json* doc, txt_json_node object);
txt_json_node rt_json_member_at(const txt_json* doc, txt_json_node object, size_t index, dd_string* key);

// The packed CMake reads of the repositories, kept in the projects block (rt_projects_newest_block): one record per repository whose
// folder holds a CMake project. Its refs are resolved against the block.
typedef struct rt_cmake_target_record
{
	dd_ref name;
	dd_ref type;
	dd_ref artifact_path;
	dd_ref config;
	uint32_t from_dependency;
	uint32_t reserved;
} rt_cmake_target_record;

typedef struct rt_cmake_record
{
	dd_ref folder;
	dd_ref build_folder; // the default configure preset's binary folder; empty for none
	dd_span targets;     // rt_cmake_target_record[target_count]
	dd_span includes;    // dd_ref[include_count], each a folder
	uint32_t target_count;
	uint32_t include_count;
} rt_cmake_record;

// The repository records of a projects block, and their targets and includes. The pointers lie in the block.
size_t rt_cmake_record_count(const dd_block* projects);
const rt_cmake_record* rt_cmake_record_at(const dd_block* projects, size_t index);
const rt_cmake_target_record* rt_cmake_record_targets(const dd_block* projects, const rt_cmake_record* record,
                                                      size_t* count);
dd_ref rt_cmake_record_include(const dd_block* projects, const rt_cmake_record* record, size_t index);

#endif
