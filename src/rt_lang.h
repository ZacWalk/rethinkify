// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the declarations of a source file in any language rethinkify reads, as the records of rt_cparse. Rust, C#,
// TypeScript, JavaScript and Python are read here, over libdesktop's lexer.

#ifndef RT_LANG_H
#define RT_LANG_H

#include "rt_base.h"

#include "rt_cparse.h"
#include "rt_index.h"

#include "libdesktop/text/lex.h"

#include <stdbool.h>
#include <stdint.h>

// Parses text, the source of file (its position in the file table), into out: its names are interned in names, temporary
// storage comes from scratch, and the symbols and includes are copied into store. C, and any language not named above,
// which is read as C++, go to rt_cparse_file.
dd_status rt_lang_parse(txt_language language, dd_string text, uint32_t file, rt_names* names, dd_arena* scratch,
                        dd_arena* store, rt_parsed_file* out);

// The names a text uses, keywords among them, but nothing from a comment or a string: what a reference to a name can be.
typedef struct rt_lang_names
{
	txt_lexer lex;
	txt_token tag; // what is left to read of a tag: `<Menu.Item` uses two names
} rt_lang_names;

void rt_lang_names_begin(rt_lang_names* names, txt_language language, dd_string text);

// The next name, without a mark such as the @ of C#'s @class; false after the last.
bool rt_lang_names_next(rt_lang_names* names, txt_token* out);

#endif
