// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8. The contract drafted by the design owner (rethinkify-design.md, sections 2.1 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: where a C or C++ name leads (cpp_resolve.cpp, F12): a local of the enclosing function, a member through the type of
// its object, a name the includes reach, or a guess. The resolver's block is built from the index; a name is asked per use.

#ifndef RT_RESOLVE_H
#define RT_RESOLVE_H

#include "rt_base.h"

#include "rt_index.h"
#include "libdesktop/text/buffer.h"

#include <stdbool.h>
#include <stdint.h>

// How a name was resolved (cpp_resolve.h's basis), the weakest last.
typedef enum rt_resolve_basis
{
	RT_RESOLVE_NONE = 0,
	RT_RESOLVE_LOCAL,
	RT_RESOLVE_MEMBER,
	RT_RESOLVE_VISIBLE,
	RT_RESOLVE_GUESSED,
} rt_resolve_basis;

// Where a name leads: the declaration's file, line and column, its kind and how it was found.
typedef struct rt_resolved
{
	uint32_t file;
	uint32_t line;
	uint32_t column;
	rt_symbol_kind kind;
	rt_resolve_basis basis;
} rt_resolved;

// The file of a name the tables do not resolve: an include with no target, or a file the tables do not hold.
#define RT_RESOLVE_NO_FILE UINT32_MAX

// What a name means (cpp_resolve.h's resolution): the basis; whether a guess is one of several; whether the name is where it is
// declared; where a local is declared; and what the name may mean, likeliest first. The candidates lie in the query's scratch.
typedef struct rt_resolution
{
	rt_resolve_basis found;
	bool ambiguous;
	bool at_declaration;
	uint32_t local_line;
	uint32_t local_column;
	rt_symbol_view candidates;
} rt_resolution;

// The index a name is read from: the frozen block and the overlay of unsaved documents, through the index's own readers (the app's
// queries, or the block readers in tests). Every view lasts until the scratch arena is restored.
typedef struct rt_resolve_index
{
	const void* ctx;
	// The symbols called name, in index order: the frozen index's, then the overlay's (rt_index_find's order).
	dd_status (*find)(const void* ctx, dd_string name, dd_arena* scratch, rt_symbol_view* out);
	// The symbols of file in line order, and its #include directives in order.
	rt_symbol_view (*in_file)(const void* ctx, uint32_t file);
	rt_include_view (*includes)(const void* ctx, uint32_t file);
	// The text of a name by its id (a symbol's name or scope, or an include's name), and the path of a file.
	dd_string (*name)(const void* ctx, uint32_t id);
	dd_string (*file_path)(const void* ctx, uint32_t file);
	// The language a file is read as.
	rt_language (*language)(const void* ctx, uint32_t file);
	// The id of a path: the frozen index's, then the overlay's; false when neither holds it.
	bool (*find_file)(const void* ctx, dd_string path, uint32_t* file);
	// The number of frozen files: a frozen file's id is below it.
	size_t (*frozen_count)(const void* ctx);
	// The overlay's file ids in order, then the external headers' (RT_RESOLVE_EXTERNAL_BIT ids); the view lies in scratch.
	rt_u32_view (*overlay_files)(const void* ctx, dd_arena* scratch);
} rt_resolve_index;

// The text of a file as the editor holds it where it is open, else as it is on disk: empty when neither. The view lasts until the
// scratch arena is restored, since a file read from disk is copied into it.
typedef struct rt_resolve_text
{
	const void* ctx;
	dd_string (*text)(const void* ctx, uint32_t file, dd_arena* scratch);
} rt_resolve_text;

// What one query reads. tables is the RRSV block of the frozen index (rt_resolve_check), or null when there are none. home is the
// folder a guess must lie in (the file's repository, or the folder open), and empty lets a guess be anywhere.
typedef struct rt_resolve_env
{
	rt_resolve_index index;
	rt_resolve_text text;
	const dd_block* tables;
	dd_string home;
	dd_arena* scratch;
} rt_resolve_env;

// The inputs of rt_resolve_build, from the index worker's merge before its pack, or from a query's index. A file's id is its position
// in files, and name reads the names the include names are read from (the worker passes its name table).
typedef struct rt_resolve_draft
{
	rt_source_view files;
	dd_string (*name)(const void* ctx, uint32_t id);
	const void* name_ctx;
	rt_u32_view
		symbol_offsets; // files.len + 1 entries: file i owns the symbols [symbol_offsets[i], symbol_offsets[i + 1])
	rt_include_view includes; // every include, file by file
	rt_u32_view
		include_offsets; // files.len + 1 entries: file i owns the includes [include_offsets[i], include_offsets[i + 1])
} rt_resolve_draft;

// The F12 cycle of the last go-to: the name it looked for, the place it went, and the candidates it found, likeliest first. The
// strings and candidates live in the state's arena, which a new go-to restores.
typedef struct rt_resolve_jump
{
	dd_string word;
	dd_string path;
	uint32_t line;
	uint32_t column;
	rt_symbol* found;
	size_t count;
	size_t next;
	rt_resolve_basis basis;
} rt_resolve_jump;

// The headers the index does not hold: an #include of the folder's build reaches them, and cpp's update_file parses them into the
// overlay. A file's id and its names' ids carry RT_RESOLVE_EXTERNAL_BIT, which the adapter reads from here.
#define RT_RESOLVE_EXTERNAL_BIT 0x40000000u

typedef struct rt_resolve_external_file
{
	dd_string path;
	rt_symbol_view symbols;   // the declarations, with their name, scope and file ids tagged
	rt_include_view includes; // the #include directives, with their name ids tagged
} rt_resolve_external_file;

typedef struct rt_resolve_external
{
	dd_arena arena;
	rt_names names; // the names the external records use, read with the tag removed
	rt_resolve_external_file* files;
	size_t file_count;
	size_t file_cap;
	dd_string* seen; // every header path asked for, parsed or not (cpp's _indexed_external_headers)
	size_t seen_count;
	size_t seen_cap;
	dd_string root; // the folder the store was made for; another folder empties it
	bool ready;
} rt_resolve_external;

typedef struct rt_resolve_link_cache
{
	const txt_buffer* buffer;
	uint64_t path_key;
	uint64_t document_clock;
	uint64_t revision;
	const dd_block* index;
	const dd_block* overlay;
	uint32_t index_generation;
	uint32_t symbols_generation;
	txt_selection range;
	bool found;
	bool passive;
	uint8_t description[512];
	size_t description_len;
} rt_resolve_link_cache;

// The resolver state (rt_app.resolve): the RRSV tables of the newest index, a view into the index block they came from (the index
// state keeps that block alive); the F12 cycle; and the external headers. UI thread only.
typedef struct rt_resolve_state
{
	const dd_block* index;   // the index block the tables belong to; null until the first go-to
	const dd_block* block;   // the RRSV tables of index; null when the index holds none
	dd_arena scratch;        // a go-to's working storage, restored after each go-to
	dd_arena jump_arena;     // the F12 cycle's text and candidates, restored when a new cycle starts
	dd_arena_mark jump_base; // the jump arena's mark before any cycle's text
	bool ready;              // scratch and jump_arena are initialised
	rt_resolve_jump jump;
	rt_resolve_external external;
	rt_resolve_link_cache link;
} rt_resolve_state;

// Builds the RRSV block from the draft into out: each include's target file (RT_RESOLVE_NO_FILE when none), and the basenames of the
// files that declare or include something, for the lookup of an include's basename. scratch holds what it works in and is restored
// by the caller. The block is the caller's to free with rt_block_free, or to copy into the RIDX.
dd_status rt_resolve_build(const rt_resolve_draft* draft, dd_arena* scratch, const dd_block** out);

// The RRSV block held in bytes (a nested section of the RIDX), or null when bytes are not one.
const dd_block* rt_resolve_check(dd_view_u8 bytes);

// The file the k-th include of file names, as the tables resolved it; RT_RESOLVE_NO_FILE when none, or when file is not frozen.
uint32_t rt_resolve_target(const dd_block* tables, uint32_t file, size_t k);

// The file an #include names from file: beside it, with the path's .. and . taken out, else the file of the index whose path ends
// with the name, the one sharing most of its path with file's (cpp_resolve.cpp's resolve_include). RT_RESOLVE_NO_FILE when none.
uint32_t rt_resolve_include(const rt_resolve_env* env, uint32_t from, dd_string name);

// Where the name at line and column of file leads: its declaration's file, line and column, its kind and its basis. False when
// nothing does, and then the basis says why.
bool rt_resolve_name(const rt_resolve_env* env, uint32_t file, uint32_t line, uint32_t column, rt_resolved* out);

// Every answer the name at line and column of file gives. DD_NO_MEMORY when the scratch arena refuses.
dd_status rt_resolve_at(const rt_resolve_env* env, uint32_t file, uint32_t line, uint32_t column, rt_resolution* out);

// For languages without the C++ resolver, link a name only to a unique same-language function or type definition.
// Returns false at the definition itself or without a unique target. The candidate lives in env's scratch.
bool rt_resolve_indexed_link(const rt_resolve_env* env, dd_string path, uint32_t line, uint32_t column, dd_string word,
                             rt_resolution* out);

// Opens the declaration of the name under the caret (C++'s go_to_definition) and selects it; a repeat goes to the next of what it
// found. DD_NOT_FOUND where none.
dd_status rt_resolve_definition_at_caret(void);
/* Whether the active document has a link or searchable identifier at this byte. passive is true for an unresolved
   identifier (no hover underline, single-click searches workspace files). Does not move the caret or start index work. */
bool rt_resolve_link_at(const txt_buffer* buffer, txt_location at, txt_selection* range, bool* passive);
// Follows the resolved link that UI_CODE put the caret on, without F12's candidate cycling or workspace fallback.
dd_status rt_resolve_follow_link(void);
/* The description of the last resolved link, if the active buffer and its indexes still match. */
dd_string rt_resolve_link_description(const txt_buffer* buffer);

// Forgets the external headers and the F12 cycle, and frees the arenas. Called at shutdown, after the jobs have stopped.
void rt_resolve_stop(void);

// The qualified name of a symbol (cpp's qualified_name): its scope and name, joined with . for C#, TypeScript and Python and with
// :: otherwise. The text lives in env's scratch, which the caller restores.
dd_string rt_resolve_qualified(const rt_resolve_env* env, const rt_symbol* s);

// Whether a scope names a class, struct or union the index holds (cpp's is_class_scope).
bool rt_resolve_class_scope(const rt_resolve_env* env, dd_string scope);

// The source the include resolution reads: the files' paths, the exact lookup of a path, and the files whose basename is key, in
// order (the lookup of cpp_resolve.cpp's by_name). Each view lasts until scratch is restored.
typedef struct rt_resolve_src
{
	const void* ctx;
	bool (*find_exact)(const void* ctx, dd_string path, uint32_t* file);
	dd_string (*path)(const void* ctx, uint32_t file);
	rt_u32_view (*named)(const void* ctx, dd_string key, dd_arena* scratch);
} rt_resolve_src;

// The file an #include names from file, resolved from src (cpp_resolve.cpp's resolve_include). RT_RESOLVE_NO_FILE when none.
uint32_t rt_resolve_include_from(const rt_resolve_src* src, dd_arena* scratch, uint32_t from, dd_string name);

// The RRSV block's files whose basename is key, in lookup order (a view into the block); empty when none.
rt_u32_view rt_resolve_named(const dd_block* tables, dd_string key);

// Builds the RRSV block into scratch instead of the heap, for a query that has no tables of the index. The block lasts until
// scratch is restored.
dd_status rt_resolve_build_scratch(const rt_resolve_draft* draft, dd_arena* scratch, const dd_block** out);

// A path in the form the lookups compare: lower case, with / for \. The copy lives in arena.
dd_status rt_resolve_normal(dd_string path, dd_arena* arena, dd_string* out);

// The qualifier written before the name at start of line (cpp_index.cpp's qualifier_before): member says whether the name is one
// reached through . or ->. The text lives in arena.
dd_status rt_qualifier_before(dd_string line, size_t start, bool* member, dd_arena* arena, dd_string* out);

// Whether a symbol's scope is the qualifier, or ends with it (cpp_index.cpp's scope_matches); a leading :: names the global scope.
bool rt_scope_matches(dd_string scope, dd_string qualifier);

#endif
