// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 2.3 and 3.1). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the symbol index (cpp_index.h, cpp_index.cpp: the store, the build, the overlay and the queries). The index is one
// packed block (magic RIDX) holding the file table, the symbols, the name index, the name table and the includes; a query
// returns views into it. The build runs in RT_JOB_INDEX; the overlay of unsaved documents is rt_app.symbols (rt_cparse.h), which the
// queries consult first.

#ifndef RT_INDEX_H
#define RT_INDEX_H

#include "rt_base.h"

#include "rt_code.h"
#include "rt_job.h"

#include "libdesktop/sys/pool.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The kinds of symbol, in the order of cpp_index.h's symbol_kind.
typedef enum rt_symbol_kind
{
	RT_SYM_UNKNOWN = 0,
	RT_SYM_NAMESPACE,
	RT_SYM_CLASS,
	RT_SYM_STRUCT,
	RT_SYM_UNION,
	RT_SYM_ENUM,
	RT_SYM_ENUMERATOR,
	RT_SYM_FUNCTION,
	RT_SYM_VARIABLE,
	RT_SYM_TYPE_ALIAS,
	RT_SYM_CONCEPT,
	RT_SYM_MACRO,
	RT_SYM_TRAIT,
	RT_SYM_INTERFACE,
	RT_SYM_MODULE,
	RT_SYM_PROPERTY,
	RT_SYM_DELEGATE,
	RT_SYM_COUNT,
} rt_symbol_kind;

// The flags of a symbol (cpp_index.h's symbol_flag).
enum
{
	RT_SYMBOL_DEFINITION = 1 << 0,         // has a body, rather than only a declaration
	RT_SYMBOL_ALTERNATIVE_BRANCH = 1 << 1, // inside an #else or #elif
};

// One declaration: 32 bytes in the index block (rethinkify-design.md section 2.3).
typedef struct rt_symbol
{
	uint32_t name; // the name's id: an index into the name table (rt_index_name)
	uint32_t
		scope; // the names-table id of the qualified scope text ("outer::inner"; "a.b" in C#, TypeScript, Python); zero for none
	uint32_t file;       // the file's id in the file table (rt_index_file_path)
	uint32_t offset;     // byte offset of the declared name in the file
	uint32_t line;       // 0-based
	uint32_t end_line;   // 0-based, inclusive
	uint16_t column;     // byte column of the name
	uint16_t complexity; // Cognitive Complexity of a function body; zero otherwise
	uint8_t kind;        // rt_symbol_kind
	uint8_t flags;       // RT_SYMBOL_*
	uint8_t max_nesting; // the deepest nesting of a function body
	uint8_t pad;
} rt_symbol;
_Static_assert(sizeof(rt_symbol) == 32, "rt_symbol is 32 bytes (rethinkify-design.md section 2.3)");

// One #include directive: 12 bytes in the index block.
typedef struct rt_include
{
	uint32_t name;  // the included path's id in the name table
	uint32_t line;  // 0-based
	uint8_t angled; // 1 for <...>, 0 for "..."
	uint8_t pad[3];
} rt_include;
_Static_assert(sizeof(rt_include) == 12, "rt_include is 12 bytes (rethinkify-design.md section 2.3)");

// Read-only views into a block or an arena. Each lasts until the block is freed or the arena is restored.
typedef struct rt_symbol_view
{
	const rt_symbol* p;
	size_t len;
} rt_symbol_view;

typedef struct rt_include_view
{
	const rt_include* p;
	size_t len;
} rt_include_view;

typedef struct rt_u32_view
{
	const uint32_t* p;
	size_t len;
} rt_u32_view;

// The versions of the index block the state can hold at once: the newest, and older ones a reader still retains. Parse workers
// per build: one per participant of the pool, so a dispatch's worker number indexes them directly.
enum
{
	RT_INDEX_VERSIONS = 64,
	RT_INDEX_WORKERS = SYS_POOL_MAX_PARTICIPANTS,
	RT_INDEX_BATCH = 8,         // files a parse task takes at once
	RT_INDEX_PARALLEL_MIN = 32, // fewer files are parsed on the caller alone, as the C++ build does
};

// The names of a table: each distinct text interned to an id, with id 0 the empty text. The table lives in the arena it was made
// in and grows there. A view of a name lasts until the next insertion into its table, which may move the blob.
typedef struct rt_names
{
	dd_arena* arena;
	uint8_t* blob; // the names' bytes in id order
	size_t blob_len;
	size_t blob_cap;
	uint32_t* offsets; // id i spans blob[offsets[i], offsets[i + 1]): count + 1 entries
	size_t count;      // the ids are 0 .. count - 1
	size_t offsets_cap;
	uint32_t* slots; // open addressing on the FNV-1a hash: 0 is empty, else an id; a power of two in size
	size_t slot_count;
	bool failed; // an allocation was refused
} rt_names;

// A source file: its path and its size as the catalog gives it. A file's id is its position in the list.
typedef struct rt_source
{
	dd_string path;
	uint64_t size;
} rt_source;

typedef struct rt_source_view
{
	const rt_source* p;
	size_t len;
} rt_source_view;

// One file's parse, in its worker's store: its symbols and includes, named by the worker's table.
typedef struct rt_index_record
{
	uint32_t file;
	rt_language language;
	bool present; // false when the file could not be read: it has no symbols
	const rt_symbol* symbols;
	size_t symbol_count;
	const rt_include* includes;
	size_t include_count;
} rt_index_record;

// The records and the names of one worker of a build.
typedef struct rt_index_part
{
	const rt_names* names;
	const rt_index_record* records;
	size_t count;
} rt_index_part;

// One parse worker: a scratch arena restored after each file, and a store the build's results live in until it is packed. The
// names and the records are in the store, so a build restores it to store_mark at its end. The reader's buffer (grown to the
// largest file read) is the worker's own, kept across builds and freed by rt_index_builder_free.
typedef struct rt_index_worker
{
	dd_arena scratch;
	dd_arena store;
	dd_arena_mark store_mark;
	rt_names names;           // the worker's name table, in store
	rt_index_record* records; // one per file the worker took, in store
	size_t record_count;
	size_t record_cap;
	uint8_t* raw;
	size_t raw_cap;
	bool ready;  // the arenas are initialised
	bool failed; // a parse or an allocation was refused in this build
} rt_index_worker;

// The index build's workers, kept across builds. One build runs at a time: the index strand runs its jobs in order.
typedef struct rt_index_builder
{
	rt_index_worker workers[RT_INDEX_WORKERS];
} rt_index_builder;

// One RT_JOB_INDEX job: the input it reads (the sources, the job's reference) and the handles its worker needs. The take releases
// the input after the delivery; the worker reads only through this struct.
typedef struct rt_index_job
{
	rt_input input;
	rt_jobs* jobs;
	sys_pool* pool;
	rt_index_builder* builder;
} rt_index_job;

// The index state (rt_app.index): the newest build, held in an rt_input. The state holds one reference to it; a job that reads
// the block retains the input (rt_index_input) before its run, and the take releases the job's reference. A replaced block is
// freed when its last reference goes. The overlay of unsaved documents is rt_app.symbols (rt_cparse.h). UI thread only.
typedef struct rt_index_state
{
	rt_input* input; // the input of the newest build; null until rt_index_input makes the first one
	rt_input versions[RT_INDEX_VERSIONS]; // fixed; a version is free when its references are zero
	rt_index_job
		jobs[RT_JOB_QUEUE_MAX]; // one per job started and not yet taken; a slot is free when its references are zero
	rt_index_builder builder;
	uint32_t generation; // the newest build requested; a result with another generation is dropped
	uint32_t published;
	bool building; // a RT_JOB_INDEX job is out
} rt_index_state;

// The overlay's bit: a file, name, scope or include-name id that an overlay block holds carries it; an id without it is the frozen
// index's. The overlay's block is read through the same readers with the bit removed (RT_INDEX_ID_MASK).
#define RT_INDEX_OVERLAY_BIT 0x80000000u
#define RT_INDEX_ID_MASK 0x7FFFFFFFu

// The largest source read into an index, in bytes (app_state::max_indexed_source_size).
#define RT_INDEX_MAX_FILE_BYTES ((uint64_t)4 << 20)

#define RT_INDEX_FOURCC(a, b, c, d)                                                                                    \
	((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define RT_INDEX_MAGIC RT_INDEX_FOURCC('R', 'I', 'D', 'X')   // the frozen index
#define RT_OVERLAY_MAGIC RT_INDEX_FOURCC('R', 'I', 'D', 'O') // the overlay of unsaved documents
#define RT_SOURCES_MAGIC RT_INDEX_FOURCC('R', 'I', 'S', 'R') // a build's source list, the job's input
#define RT_INDEX_VERSION 1u

// The language and the presence of one file: one entry per file position.
typedef struct rt_index_file_entry
{
	uint8_t language; // rt_language
	uint8_t present;  // 1 when the file was read and parsed
	uint8_t pad[2];
} rt_index_file_entry;

// The first struct of a packed index (RIDX, or RIDO for an overlay); every array is a ref into the block. The names are sorted by
// their bytes, so a name's id is its position in name_bytes and a name is found by binary search.
typedef struct rt_index_head
{
	dd_block block;
	uint32_t file_count;
	uint32_t symbol_count;
	uint32_t include_count;
	uint32_t name_count;
	uint32_t overlay;
	uint32_t pad;
	dd_ref path_bytes;       // the paths, back to back
	dd_span path_offsets;    // file_count + 1 offsets into path_bytes
	dd_span path_order;      // file_count positions, the files in rt_path_compare order
	dd_span file_ids;        // file_count ids: the position, or the overlay-tagged position in an overlay
	dd_span files;           // file_count rt_index_file_entry
	dd_span symbol_offsets;  // file_count + 1: file i owns the symbols [symbol_offsets[i], symbol_offsets[i + 1])
	dd_span include_offsets; // file_count + 1: file i owns the includes [include_offsets[i], include_offsets[i + 1])
	dd_span symbols;         // symbol_count rt_symbol, in file order
	dd_span includes;        // include_count rt_include, in file order
	dd_ref name_bytes;       // the names, back to back
	dd_span name_offsets;    // name_count + 1 offsets into name_bytes
	dd_span
		name_pos_offsets; // name_count + 1: the name's symbols are name_pos[name_pos_offsets[id] .. name_pos_offsets[id + 1])
	dd_span name_pos; // symbol_count symbol positions, ascending within each name
	dd_ref resolve;   // the RRSV resolver block, 8-byte aligned; empty for an overlay and when there is none
} rt_index_head;

// A build's source list (RISR): the job's input, read by the build's workers.
typedef struct rt_sources_head
{
	dd_block block;
	uint32_t count;
	uint32_t pad;
	dd_ref path_bytes;
	dd_span path_offsets; // count + 1 offsets into path_bytes
	dd_span sizes;        // count uint64 sizes, 8-byte aligned
} rt_sources_head;

// The names of a table, interned and read back. rt_names_init makes an empty table in arena (id 0 is the empty text).
dd_status rt_names_init(rt_names* names, dd_arena* arena);
// The id of text, interned on first sight; 0 for the empty text, and 0 with names->failed set when memory is refused.
uint32_t rt_names_id(rt_names* names, dd_string text);
// The id of text when it is interned, else 0.
uint32_t rt_names_find(const rt_names* names, dd_string text);
// The text of id; empty for 0 and for an id out of range.
dd_string rt_names_text(const rt_names* names, uint32_t id);

// Starts RT_JOB_INDEX over the sources, in order: a source's id is its position. DD_LIMIT when RT_JOB_QUEUE_MAX jobs wait, and
// then the snapshot is freed. UI thread.
dd_status rt_index_build(rt_source_view sources);

// Builds the index of sources at once, on pool (null for one participant): the console's /index and the tests. The block is the
// caller's to free with rt_block_free.
dd_status rt_index_scan(rt_source_view sources, sys_pool* pool, const dd_block** out);

// Frees the parse workers' arenas and releases the state's reference to the newest build. Called at shutdown, after the
// jobs have stopped and the other readers have released theirs, so that every version is free.
void rt_index_stop(void);

// The packed list of sources a job reads (magic RISR), and its readers. The block is the job's input.
const dd_block* rt_index_sources_pack(rt_source_view sources);
size_t rt_index_sources_count(const dd_block* sources);
dd_string rt_index_sources_path(const dd_block* sources, size_t i);
uint64_t rt_index_sources_size(const dd_block* sources, size_t i);

// Packs parsed files into one block: the names sorted, the symbols and includes in file order. overlay gives the block the
// overlay's magic and tags its file and name ids with the overlay bit (rt_cparse.c's RT_JOB_SYMBOLS). files lists the paths in
// order: a file's position is its id. Internal to WP7.
dd_status rt_index_pack(rt_source_view files, const rt_index_part* parts, size_t part_count, bool overlay,
                        const dd_block** out);

// Parses one file's text into worker's store: the record is written to *out. The text must stay alive until the call returns.
// Internal to WP7 (the overlay and the build use it).
dd_status rt_index_worker_parse(rt_index_worker* worker, uint32_t file, dd_string path, dd_string text,
                                rt_index_record* out);

// The state's rt_input for the newest index block, for a job that reads the block: retain it before the run. Its block is null
// until the first build lands. UI thread.
rt_input* rt_index_input(void);

// RT_JOB_INDEX: a build has arrived. A result with a stale generation is dropped; the block is freed either way.
void rt_index_job_done(rt_ticket ticket, const dd_block* result);

// The files the index answers for, as C++ index::file_count counts them: the overlay's files, and the frozen index's files that hold
// symbols and are not overlaid.
size_t rt_index_file_count(void);

// The path of file id; empty when out of range.
dd_string rt_index_file_path(uint32_t file);

// The name with id name; empty when out of range.
dd_string rt_index_name(uint32_t name);

// Pure accessors over a RIDX block the caller retains (a worker reads its own retained block and never rt_state()). Each
// view lives as long as the block does. An id out of range is an empty view; a null block has no symbols.
dd_string rt_index_file_in(const dd_block* index, uint32_t file);
dd_string rt_index_name_in(const dd_block* index, uint32_t name);
// Every symbol of the block, in file order; *count receives their number.
const rt_symbol* rt_index_symbols_in(const dd_block* index, size_t* count);
// Current declarations in file order, with open buffers replacing their disk versions even when empty.
dd_status rt_index_workspace_symbols(dd_arena* scratch, rt_symbol_view** groups, size_t* count, size_t* total);
// The word a kind is shown by (cpp::to_string): "function", "class", "alias" and so on; "unknown" for any other value.
dd_string rt_index_kind_name(uint8_t kind);

// Every symbol called name, into scratch (the view lasts until scratch is restored), in index order as C++ index::find gives them:
// the frozen index's, except those of a file the overlay holds (the overlay replaces that file), then the overlay's.
dd_status rt_index_find(dd_string name, dd_arena* scratch, rt_symbol_view* out);
// The frozen id of a path, or its overlay id; false when neither holds it.
bool rt_index_find_file(dd_string path, uint32_t* file);
// The symbols of file, in line order: the overlay's when the overlay holds the file (by its id or its path).
rt_symbol_view rt_index_in_file(uint32_t file);
// The block-level readers: the same answers for one block, without the overlay. A null block is empty.
size_t rt_index_file_count_in(const dd_block* index);
dd_status rt_index_find_in(const dd_block* index, dd_string name, dd_arena* scratch, rt_symbol_view* out);
rt_symbol_view rt_index_in_file_in(const dd_block* index, uint32_t file);
rt_include_view rt_index_includes_in(const dd_block* index, uint32_t file);
// The id of path in one block; false when the block does not hold it. The language a file is read as, in one block.
bool rt_index_find_file_in(const dd_block* index, dd_string path, uint32_t* file);
rt_language rt_index_language_in(const dd_block* index, uint32_t file);
// Reads a source file's text (UTF-16 with a byte order mark is transcoded to UTF-8) into the worker's buffers: its text lives until
// the worker's scratch is restored past it. DD_INVALID_ARGUMENT when the file is empty or larger than max_bytes, and DD_NOT_FOUND
// or an I/O status when it cannot be read. DD_CHANGED when its length keeps changing as it is read: a short or long read is never
// given as the file.
dd_status rt_index_read_source(dd_string path, uint64_t max_bytes, rt_index_worker* worker, dd_string* text);

// The symbols of file, in line order.
rt_symbol_view rt_index_in_file(uint32_t file);

// The #include directives of file, in line order.
rt_include_view rt_index_includes(uint32_t file);

// The innermost symbol of file that contains line; false when none does.
bool rt_index_enclosing(uint32_t file, uint32_t line, rt_symbol* out);

// The text of an id as a callback of a table's context: rt_names_text with the table as names. For rt_resolve_draft.
dd_string rt_names_text_of(const void* names, uint32_t id);

// The overlay-aware readers of the app: the language of a file (the overlay's, when it holds the file); the overlay's tagged file
// ids, in order (empty when none); and the number of frozen files, a frozen id being below it.
rt_language rt_index_language(uint32_t file);
rt_u32_view rt_index_overlay_file_ids(void);
size_t rt_index_frozen_count(void);

// The resolver's tables, nested in the index as the section RRSV: its bytes, 8-byte aligned in the block, for rt_resolve_check.
// Empty for a block without one.
dd_view_u8 rt_index_resolve_bytes(const dd_block* index);

// The symbols of a file's list in line order, and the chain of scopes around a line (outermost first, as C++ enclosing_symbols) and the
// symbols a set of changed lines touch (as C++ changed_symbols), over any list of symbols. Each writes into scratch.
dd_status rt_index_enclosing_chain(rt_symbol_view symbols, uint32_t line, dd_arena* scratch, rt_symbol_view* out);
dd_status rt_index_changed_symbols(rt_symbol_view symbols, const int32_t* lines, size_t count, dd_arena* scratch,
                                   rt_symbol_view* out);
// The app-level readers of the same answers for one file, overlay-aware as rt_index_in_file. The chain's innermost symbol is its last.
dd_status rt_index_enclosing_all(uint32_t file, uint32_t line, dd_arena* scratch, rt_symbol_view* out);
dd_status rt_index_changed(uint32_t file, const int32_t* lines, size_t count, dd_arena* scratch, rt_symbol_view* out);

// Internal to WP7. Builds the index of sources on pool (null, or fewer than RT_INDEX_PARALLEL_MIN files: the caller alone) with
// builder's workers, which stay for the next build. The block is the caller's to free with rt_block_free.
dd_status rt_index_build_block(rt_source_view sources, sys_pool* pool, rt_index_builder* builder, const dd_block** out);
// Internal to WP7. Frees a builder's arenas and read buffers; its workers start afresh on the next build.
void rt_index_builder_free(rt_index_builder* builder);
// Internal to WP7. Frees one worker's arenas and read buffer; it starts afresh on its next use.
void rt_index_worker_free(rt_index_worker* worker);
// Internal to WP7. The overlay block of documents: texts[i] is the text of sources[i], whose path is the document's. The texts are parsed
// by worker in order and packed with the overlay's magic and tagged ids (rt_cparse.c's RT_JOB_SYMBOLS). The block is the caller's to free.
dd_status rt_index_overlay_block(rt_source_view sources, const dd_string* texts, rt_index_worker* worker,
                                 const dd_block** out);
// Internal to WP7. The sources block's writer: count, paths and sizes, for rt_index_build's job input.
const dd_block* rt_index_sources_pack(rt_source_view sources);

#endif
