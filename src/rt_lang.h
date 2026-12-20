// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8. The contract drafted by the design owner (rethinkify-design.md, sections 2.1 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the declarations of Rust, C#, TypeScript and JavaScript, and Python (lang_parsers.cpp), parsed into the same records
// as rt_cparse. JavaScript is read with TypeScript's rules, as the C++ program reads it.

#ifndef RT_LANG_H
#define RT_LANG_H

#include "rt_base.h"

#include "rt_code.h"
#include "rt_cparse.h"
#include "rt_index.h"
#include "rt_lex.h"

#include <stdint.h>

// Parses text, the source of file (its position in the file table) in language lang, into out, with the contract of
// rt_cparse_file: names are interned in names, on_ident (when not null) is called with each identifier that is no keyword,
// temporary storage comes from scratch, and the symbols and includes are copied into store. Rust, C#, TypeScript and
// JavaScript, and Python are read here; any other language is DD_INVALID_ARGUMENT (C and C++ go to rt_cparse_file).
dd_status rt_lang_parse(rt_language lang, dd_string text, uint32_t file, rt_names* names, rt_ident_fn on_ident,
                        void* ident_ctx, dd_arena* scratch, dd_arena* store, rt_parsed_file* out);

// Called by rt_lang_scan_identifiers with each identifier of a text: its bytes, its byte offset, its 0-based line and its byte
// column.
typedef void (*rt_lang_ident_fn)(void* ctx, dd_string text, uint32_t offset, uint32_t line, uint32_t column);

// Calls on_ident for every identifier of text in lang, skipping comments and string literals, for lexical references (rt_refs).
// C and C++ are read by rt_lex; the other languages, and RT_LANG_NONE, by their own scanners. Allocates nothing.
void rt_lang_scan_identifiers(rt_language lang, dd_string text, rt_lang_ident_fn on_ident, void* ctx);

#endif
