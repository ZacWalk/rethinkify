// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP5. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.2). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: a file's language by its name, and the day arithmetic of the History view. Days are counted from 1601-01-01.

#ifndef RT_CODE_H
#define RT_CODE_H

#include "rt_base.h"

#include "libdesktop/text/lex.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The languages a file can be read as (code_model.h's source_lang). JavaScript is read with TypeScript's rules.
typedef enum rt_language
{
	RT_LANG_NONE = 0,
	RT_LANG_CPP,
	RT_LANG_RUST,
	RT_LANG_CSHARP,
	RT_LANG_TYPESCRIPT,
	RT_LANG_PYTHON,
	RT_LANG_COUNT,
} rt_language;

// Whether a file is a C or C++ header, by its extension.
bool rt_code_is_header(dd_string path);

// The language of a file, by its path; RT_LANG_NONE when none is read.
rt_language rt_code_language_of(dd_string path);

// The language a file's text is written in, for the lexer: of every file the editor colours, not only of those that are indexed.
// A C++ extension the lexer does not know, and a header, which either language may include, are C++.
txt_language rt_code_syntax_of(dd_string path);

// Whole days since 1601-01-01 of a time in Unix seconds, as git's %ct gives it. Zero and earlier are day zero.
int32_t rt_code_unix_to_day(int64_t unix_seconds);

// A day as the History view shows it ("5 Dec 2026"), written into arena. Day zero is empty text.
dd_status rt_code_format_day(int32_t day, dd_arena* arena, dd_string* text);

#endif
