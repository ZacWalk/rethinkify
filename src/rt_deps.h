// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP6. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.8 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: dependency manifests and their registries (deps.cpp): which files are read, the dependencies each lists, the ones a
// change added, the registry lookups through the fetch seam (crates, npm, PyPI, NuGet, and the verdict of the others), the
// verdict cache, and the online gate. Registry checks are off unless Review/CheckDependenciesOnline is on, and make no request
// while off.

#ifndef RT_DEPS_H
#define RT_DEPS_H

#include "rt_base.h"

#include "rt_job.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The ecosystems a dependency belongs to, in the order of deps.h's ecosystem. Dd is the project's own dd-dependencies.json.
typedef enum rt_deps_ecosystem
{
	RT_DEPS_CRATES = 0,
	RT_DEPS_NPM,
	RT_DEPS_PYPI,
	RT_DEPS_NUGET,
	RT_DEPS_VCPKG,
	RT_DEPS_CMAKE,
	RT_DEPS_DD,
} rt_deps_ecosystem;

// A dependency as a manifest lists it. Its name and version are copies in the arena the read was built in, so they outlive the
// text read.
typedef struct rt_dependency
{
	rt_deps_ecosystem ecosystem;
	dd_string name;
	dd_string version; // as written; empty for none
	int32_t line;      // 0-based line in the text read; -1 for none
} rt_dependency;

// A registry's answer for one dependency (deps.h's verdict).
typedef struct rt_dep_verdict
{
	bool checked; // a registry answered
	bool exists;
	uint32_t created_day; // days since 1601-01-01; zero when unknown
	int64_t downloads;    // -1 when unknown
	dd_string error;      // why it could not be checked; empty for none
} rt_dep_verdict;

// One cached verdict, in the verdict arena: its ecosystem, its name and its answer. Its links are the cache's and the checks in
// flight.
typedef struct rt_dep_record rt_dep_record;

// The deps state (rt_app.deps): the verdict cache, the checks in flight and the jobs' inputs.
typedef struct rt_deps_state
{
	dd_arena verdicts;      // the verdict records and their strings, growable; kept for the session
	rt_dep_record* cached;  // every verdict, newest first
	rt_dep_record* pending; // the dependencies whose registry check is in flight, until its result is taken
	rt_dep_record* spare;   // records a check gave up, for reuse
	size_t verdict_count;
	uint32_t generation;               // the newest check started
	uint32_t started;                  // checks accepted, which number their input slots
	rt_input inputs[RT_JOB_QUEUE_MAX]; // a check's input is in slot started % RT_JOB_QUEUE_MAX until it is taken
} rt_deps_state;

// Whether a file's name is a manifest whose dependencies are read (Cargo.toml, package.json, *.csproj, vcpkg.json, ...).
bool rt_deps_is_manifest(dd_string file_name);

// The dependencies that text lists, built in arena and written to out, in the order of the file.
dd_status rt_deps_read(dd_string file_name, dd_string text, dd_arena* arena, const rt_dependency** out, size_t* count);

// The dependencies in current that baseline does not list (same ecosystem and name; case-insensitive for NuGet, PyPI and CMake),
// with their lines in current, built in arena.
dd_status rt_deps_added(dd_string file_name, dd_string baseline, dd_string current, dd_arena* arena,
                        const rt_dependency** out, size_t* count);

// Whether a registry is asked for the ecosystem (crates, npm, PyPI and NuGet).
bool rt_deps_can_check_online(rt_deps_ecosystem ecosystem);

// The URL of a dependency's registry page, written into arena; empty when the ecosystem has none or the name is not one it holds.
dd_status rt_deps_registry_url(rt_deps_ecosystem ecosystem, dd_string name, dd_arena* arena, dd_string* url);

// The verdict of a registry's answer: its HTTP status and body (deps.h's parse_registry_response). Errors are written into arena.
dd_status rt_deps_parse_registry(rt_deps_ecosystem ecosystem, int32_t status, dd_string body, dd_arena* arena,
                                 rt_dep_verdict* out);

// The day of an ISO 8601 date, YYYY-MM-DD and whatever follows, in days since 1601-01-01; zero for no date.
uint32_t rt_deps_iso_day(dd_string text);

// Whether online registry checks are on (Review/CheckDependenciesOnline). When off, no request is made.
bool rt_deps_online_enabled(void);

// Turns the online checks on or off: the flag is set, and it is written to the store when the program has one open, through
// rt_settings_save_check_dependencies_online. The Review menu and the agent's command call it.
void rt_deps_set_online(bool on);

// Starts RT_JOB_DEPENDENCIES over the dependencies given that the registries hold and no verdict is cached or in flight yet. Makes
// no request, and starts nothing, while the online gate is off. DD_OK with nothing to check starts no job.
dd_status rt_deps_check(const rt_dependency* dependencies, size_t count);

// The TOML reader of this package, shared with rt_projects (Cargo and pyproject). One entry per table header or key-value pair.
typedef struct rt_toml_entry
{
	dd_string table;  // the header as written, e.g. package, target.'cfg(unix)'.dependencies
	dd_string key;    // dotted and quoted as written, e.g. serde, serde.workspace; empty for a table header
	dd_string value;  // as written, e.g. "1.0", { version = "1" }, [ "a", "b" ]
	int32_t line;     // 0-based line of the header or key
	bool array_table; // the table is a [[header]]
} rt_toml_entry;

typedef void (*rt_toml_each_fn)(void* ctx, const rt_toml_entry* entry);
void rt_deps_read_toml(dd_string text, rt_toml_each_fn each, void* ctx);

// A dotted name's parts, trimmed and unquoted, into parts (room for capacity). Returns the number of parts, which may exceed it.
size_t rt_deps_toml_parts(dd_string dotted, dd_string* parts, size_t capacity);

// A string value's text without its quotes; empty for a value that is not a string.
dd_string rt_deps_toml_string(dd_string value);

// The value of a key in an inline table, as written; empty where it has none.
dd_string rt_deps_toml_inline_value(dd_string table, dd_string key);

// Each string in an array value, unquoted, with the offset of its opening quote in the array's text.
typedef void (*rt_toml_string_fn)(void* ctx, dd_string text, size_t offset);
void rt_deps_toml_strings(dd_string array, rt_toml_string_fn each, void* ctx);

// RT_JOB_DEPENDENCIES: the answers have arrived. Every verdict is cached, whatever its ticket: the checks are never stale. A
// null result ends the checks in flight.
void rt_deps_job_done(rt_ticket ticket, const dd_block* result);

// The cached verdict for a dependency; false when none is cached.
bool rt_deps_verdict(rt_deps_ecosystem ecosystem, dd_string name, rt_dep_verdict* out);

// Whether a verdict's package was first published within the last 30 days, as of today (days since 1601-01-01). An unknown
// day is not new.
bool rt_deps_very_new(const rt_dep_verdict* verdict, uint32_t today);

// Whether a verdict's package has fewer than 1000 downloads. Unknown downloads are not little used.
bool rt_deps_little_used(const rt_dep_verdict* verdict);

// The name of an ecosystem as the review shows it (for example "crates.io", "PyPI"). Static text.
dd_string rt_deps_ecosystem_name(rt_deps_ecosystem ecosystem);

#endif
