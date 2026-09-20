// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the few facts about the host Rethinkify follows: which system it runs on, which line ending a new file takes,
// and the name the host system is called in a UI or a log. Text helpers are libdesktop's text layer (txt_*), not here.

#ifndef RT_UTIL_H
#define RT_UTIL_H

#include "rt_base.h"

#include "rt_doc.h"

#include <stdbool.h>

// True on Windows. Rethinkify asks this where a convention is the system's: line endings, path spelling and the names
// of the host's own tools.
bool rt_host_is_windows(void);

// True where file names are case-insensitive by default, Windows and macOS: path identity follows it (rt_path_compare).
bool rt_host_names_fold_case(void);

// The name of the host system: "Windows", "Linux" or "macOS".
dd_string rt_host_system_name(void);

// The line ending a file with no line break yet is written with: CRLF on Windows, LF elsewhere.
rt_line_ending rt_default_line_ending(void);

#endif
