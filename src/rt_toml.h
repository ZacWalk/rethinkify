// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the TOML reader rt_projects uses for Cargo and pyproject manifests. It reports slices of the caller's text and
// allocates nothing.

#ifndef RT_TOML_H
#define RT_TOML_H

#include "rt_base.h"

#include <stddef.h>
#include <stdint.h>

// One entry per table header or key-value pair.
typedef struct rt_toml_entry
{
	dd_string table;  // the header as written, e.g. package, target.'cfg(unix)'.dependencies
	dd_string key;    // dotted and quoted as written, e.g. serde, serde.workspace; empty for a table header
	dd_string value;  // as written, e.g. "1.0", { version = "1" }, [ "a", "b" ]
	int32_t line;     // 0-based line of the header or key
	bool array_table; // the table is a [[header]]
} rt_toml_entry;

typedef void (*rt_toml_each_fn)(void* ctx, const rt_toml_entry* entry);
void rt_toml_read(dd_string text, rt_toml_each_fn each, void* ctx);

// A string value's text without its quotes; empty for a value that is not a string.
dd_string rt_toml_string(dd_string value);

// Each string in an array value, unquoted, with the offset of its opening quote in the array's text.
typedef void (*rt_toml_string_fn)(void* ctx, dd_string text, size_t offset);
void rt_toml_strings(dd_string array, rt_toml_string_fn each, void* ctx);

#endif // RT_TOML_H
