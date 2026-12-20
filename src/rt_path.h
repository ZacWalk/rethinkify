// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the path rules Rethinkify applies to every path it holds - the rules of core::file_path and folder_path as the C++
// program has them. Both separators are accepted on input on every system (core::is_path_sep), and normalisation rewrites
// them to the host's (a folder's trailing separator is dropped, a root keeps it, and "C:" becomes "C:\"). Identity is
// case-insensitive on Windows and macOS. Each function reads views and returns views into its argument or writes into an
// arena; nothing here touches the file system. They move to sys when sys has them (gap S1 in ld-cpp-usage's table B).

#ifndef RT_PATH_H
#define RT_PATH_H

#include "rt_base.h"

#include <stdbool.h>
#include <stdint.h>

// The separator the host prefers: '\' on Windows, '/' elsewhere. Normalised paths use it.
uint8_t rt_path_separator(void);

// True for either separator, on every system: '\' and '/' (core::is_path_sep).
bool rt_path_is_separator(uint8_t c);

// The path with its foreign separators rewritten to the host's, its trailing separators dropped (a root keeps its own),
// and "C:" given its separator, in arena. Two spellings of one path normalise to the same text.
dd_status rt_path_normalize(dd_string path, dd_arena* arena, dd_string* out);

// True for a path that names a place from the top: a drive root or a UNC path on Windows, a path that starts with '/' on
// other systems. Relative paths are not absolute.
bool rt_path_is_absolute(dd_string path);

// True for the root of a drive (C:\ or C:) on Windows, and for "/" elsewhere.
bool rt_path_is_root(dd_string path);

// The leaf: the last name of path, after its last separator. A root's leaf is the root itself, as core's folder name is, and
// a path with no separator is its own leaf. A path that ends in a separator has an empty leaf.
dd_string rt_path_leaf(dd_string path);

// What comes before the last separator. A root's parent is the root itself, and a name with no separator has the empty
// parent. Its result is a view of path, which ends before the separator.
dd_string rt_path_parent(dd_string path);

// The extension of the leaf, from its last dot and including the dot, as core's file_path has it: a leaf that starts with
// a dot has that dot as its extension. Empty when the leaf has no dot.
dd_string rt_path_extension(dd_string path);

// folder and name joined by one separator, in arena. A folder that already ends in a separator is not given another.
dd_status rt_path_join(dd_arena* arena, dd_string folder, dd_string name, dd_string* out);

// True when path lies inside folder, or is folder itself, on a separator boundary: "C:\photo" does not contain
// "C:\photos". Comparison follows rt_path_compare's rules.
bool rt_path_contains(dd_string folder, dd_string path);

// Orders two paths as the program's sorted lists and path keys do: case-insensitive on Windows and macOS, by bytes
// elsewhere. Separators are compared as their host's. Returns negative, zero or positive.
int32_t rt_path_compare(dd_string a, dd_string b);

// A 64-bit key for paths that are equal under rt_path_compare; for hash tables only. FNV-1a over the spelling, folded
// where identity is case-insensitive.
uint64_t rt_path_key(dd_string path);

// True when text is a path the program can use: not empty, not longer than RT_PATH_MAX, and free of NUL.
bool rt_path_is_usable(dd_string text);

#endif
