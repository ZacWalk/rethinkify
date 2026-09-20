// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The contract of the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.2). The owner refines
// this header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: lexical references (cpp_refs.cpp): every use of a name in the workspace's files, as the lexer sees them;
// Go to Test, which finds a source file's test file; and the header and source counterpart.

#ifndef RT_REFS_H
#define RT_REFS_H

#include "rt_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The file of an input that the index does not hold: an open document with no index entry.
#define RT_REFS_NO_FILE UINT32_MAX

// One use of a name: where it is, the qualified name of the symbol it is in, and the line it is on. The strings lie in
// the answer arena of the find that made the hit; a file's path is one copy, shared by its hits.
typedef struct rt_ref_hit
{
	uint32_t file;           // the file's id in the index, or RT_REFS_NO_FILE
	uint32_t line;           // 0-based
	uint32_t column;         // byte column
	uint32_t length;         // bytes: the name's
	uint32_t line_match_pos; // the name's byte column within line_text
	dd_string path;          // the file's path
	dd_string enclosing;     // the qualified name of the innermost symbol whose body holds the line; empty for none
	dd_string line_text;     // the line, trimmed of leading blanks, at most 200 bytes around the name
} rt_ref_hit;

// A list of uses. The list lies in the state's answer arena.
typedef struct rt_ref_list
{
	const rt_ref_hit* p;
	size_t len;
} rt_ref_list;

// The references state (rt_app.refs): the last answer, in its own arena.
typedef struct rt_refs_state
{
	dd_arena answer;  // the hits of the last find; freed when the next find begins
	rt_ref_list hits; // in answer
	uint32_t generation;
	bool limit_reached; // the last find reached its cap of hits
} rt_refs_state;

// A file to scan: the open documents and the reverse index's candidates.
typedef struct rt_refs_input
{
	uint32_t file; // the file's id in the index; RT_REFS_NO_FILE when the index does not hold it
	dd_string path;
	// The document's text when it is open, which is read in place of the file, even when it is empty; not read when has_text
	// is false, which reads the file from disk instead.
	bool has_text;
	dd_string open_text;
	uint32_t rank; // 0 the active file, 1 the same language in the same repository, 2 either, 3 the rest
	// The block holding the file's symbols when that is not the index (the overlay); null for the index.
	const dd_block* symbols;
	uint32_t symbols_file; // the file's id in symbols
} rt_refs_input;

typedef struct rt_refs_input_view
{
	const rt_refs_input* p;
	size_t len;
} rt_refs_input_view;

// A find's answer: the hits in rank order, then input order, in the answer arena.
typedef struct rt_refs_result
{
	const rt_ref_hit* p;
	size_t len;
	bool
		limit_reached; // the cap of hits, or the bound on the files read from disk, was reached, so more uses may exist
} rt_refs_result;

// Finds every use of name in inputs, into answer. The enclosing symbols come from the input's symbols block, else from
// index (may be null). rindex, when not null and name is two bytes or more, prunes the inputs to the posting hits and
// the open texts, as find_references_fast does; an input the reverse index does not hold is always kept. Inputs are
// scanned in rank order. C and C++ files are scanned; the other languages are not yet. The find runs on the caller's
// thread, so its reads from disk are bounded (1000 files, 32 MB); the inputs past the bound are skipped, and
// limit_reached says so.
dd_status rt_refs_find_in(dd_string name, const dd_block* index, const dd_block* rindex, rt_refs_input_view inputs,
                          dd_arena* answer, rt_refs_result* out);

// Finds every use of name in the open documents and the reverse index's candidates, into the state's answer arena,
// which the answer replaces.
dd_status rt_refs_find(dd_string name);

// The hits of the last find.
rt_ref_list rt_refs_hits(void);

// The test file of source path among all_files: the best-scoring file of the other kind with the same base name
// (cpp_refs.cpp's find_test_counterpart). False when none; *test is written only when true.
bool rt_refs_test_of(dd_string path, dd_view_string all_files, dd_string* test);

// The header and source names that are counterparts of name, in arena: the sources for a header, the headers for a
// source. Empty for a name that is not a C++ file.
dd_status rt_refs_counterpart_names(dd_string name, dd_arena* arena, dd_view_string* names);

// The references of the name at the caret of the active document, as rt_refs_find gives them (C++'s find_references_at_caret).
// DD_NOT_FOUND when no name is at the caret.
dd_status rt_refs_find_at_caret(void);

#endif
