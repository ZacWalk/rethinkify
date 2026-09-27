// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a document - one open file. It is two allocations that live and die together: the buffer, libdesktop's
// txt_buffer (one growable block holding the line index and the bytes, and an undo arena), and the record that wraps it,
// in an arena of its own holding the path, the file's encoding, line endings and flags. Nothing is allocated per line,
// per keystroke or per undo step. Closing frees both. Reads and writes go through the system here and nowhere else in
// the document model.

#ifndef RT_DOC_H
#define RT_DOC_H

#include "rt_base.h"

#include "libdesktop/text/buffer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The bytes a save writes at a time, through a buffer of the scratch arena.
#define RT_DOC_WRITE_CHUNK (64 * 1024)

// What a file is, by its encoding and its name: binary files are read as hex, .csv as a table, .md and .markdown as
// Markdown, and anything else as text.
typedef enum rt_doc_type
{
	RT_DOC_TEXT = 0,
	RT_DOC_HEX,
	RT_DOC_CSV,
	RT_DOC_MARKDOWN,
} rt_doc_type;

// The encodings a file is read in. ASCII is never produced: a file of ASCII bytes is UTF-8.
typedef enum rt_encoding
{
	RT_ENC_UTF8 = 0,
	RT_ENC_UTF16LE,
	RT_ENC_UTF16BE,
	RT_ENC_UTF32LE,
	RT_ENC_UTF32BE,
	RT_ENC_BINARY,
} rt_encoding;

// How lines end in the file. A new document has AUTOMATIC until it is read or saved; a save then writes the platform's
// default (rt_default_line_ending), as the C++ program does.
typedef enum rt_line_ending
{
	RT_EOL_AUTOMATIC = -1,
	RT_EOL_DOS = 0,
	RT_EOL_UNIX,
	RT_EOL_MAC,
	RT_EOL_BINARY,
} rt_line_ending;

// The disk time a document was read with, in sys's UTC time unit (time.h), as an unsigned number. 0 is a read that failed
// or a file that is gone; 1 is a placeholder made before its read. A file whose time is 0 or 1 is kept as 2.
enum
{
	RT_DISK_TIME_FAILED = 0,
	RT_DISK_TIME_PLACEHOLDER = 1,
};

typedef struct rt_doc rt_doc;

// ---- Making and freeing ---------------------------------------------------------------------------------------------

// An empty document bound to path, which is copied. Its buffer holds one empty line.
dd_status rt_doc_new(dd_string path, rt_doc** out);

// Frees the buffer, its undo history and the record: one call, nothing freed piece by piece. Null is ignored.
void rt_doc_free(rt_doc* doc);

// ---- Reading and writing --------------------------------------------------------------------------------------------

// Reads path and decodes it into a packed block: the text as UTF-8 with every line break as LF, the encoding, the line
// ending, the byte order mark, the truncation and the disk time the read began at. A binary file's block holds its bytes.
// It runs on a worker (RT_JOB_LOAD): at most RT_DOCUMENT_LOAD_MAX bytes are read, the rest is dropped and the block says
// so. The file is read into scratch, which the caller restores afterwards. The block is freed with rt_block_free, by the
// UI thread, once rt_doc_fill has taken its text. Failures: DD_INVALID_ARGUMENT for an unusable path, DD_NOT_FOUND,
// DD_IS_DIRECTORY, DD_ACCESS_DENIED, DD_IO; DD_NO_MEMORY when scratch or the system cannot hold it.
dd_status rt_doc_read(dd_string path, dd_arena* scratch, const dd_block** out, dd_error* error);

// UI thread. Gives doc the text and flags of a block rt_doc_read made. The buffer takes binary data in rows of 16 bytes,
// otherwise it splits the text at newlines. The undo history is cleared, the caret is reset and the document is
// unmodified. A binary or truncated document is read only. The caller still owns the block.
dd_status rt_doc_fill(rt_doc* doc, const dd_block* read);

// The text of a block rt_doc_read made: UTF-8 with every line break as LF, valid while the block is. A binary file's
// bytes. The block stays the caller's: it is freed by the caller, as rt_doc_fill leaves it.
dd_string rt_doc_read_text(const dd_block* read);

// After the saved text matches, accept a timestamp-only change without resetting the buffer or its undo history.
bool rt_doc_confirm_unchanged(rt_doc* doc, const dd_block* read);

// The text of path, read as rt_doc_read reads it, with the same limits and LF line breaks, in scratch, which the caller
// restores. No block is made. DD_UNSUPPORTED for a binary file.
dd_status rt_doc_read_text_scratch(dd_string path, dd_arena* scratch, dd_string* text, dd_error* error);

// Writes the buffer to path through a temporary file beside it and then replaces the file, so a failed save leaves the
// old file whole. The lines are written with the document's line ending (the system's where it has none) and a byte
// order mark is written if the file had one. A read-only document - binary, truncated or made read-only - is refused
// with DD_ACCESS_DENIED. On success the modified flag is cleared and the disk time is set. UI thread.
// Zero expected means create only. Otherwise the target's raw fingerprint must still match before replacement.
dd_status rt_doc_save(rt_doc* doc, dd_string path, uint64_t expected, dd_arena* scratch, dd_error* error);
// The raw fingerprint of the file at path, read with writers kept out on Windows. A file whose length changes as it is
// read answers DD_CHANGED.
dd_status rt_doc_disk_fingerprint(dd_string path, uint64_t* value, dd_error* error);
uint64_t rt_doc_saved_fingerprint(const rt_doc* doc);

// ---- Accessors ------------------------------------------------------------------------------------------------------

txt_buffer* rt_doc_buffer(rt_doc* doc);
// The text of the document as its buffer holds it, its lines joined with LF, copied into arena. An empty document's text is a
// valid empty string, not null, so the caller tells it from a refusal: DD_TOO_LARGE past max_bytes, DD_NO_MEMORY when arena
// refuses the copy.
dd_status rt_doc_text_copy(const rt_doc* doc, uint64_t max_bytes, dd_arena* arena, dd_string* out);
/* Replaces the ranges from the last successful disk reload. The input is copied, not kept. */
dd_status rt_doc_set_reloaded_ranges(rt_doc* doc, rt_range_view ranges);
rt_range_view rt_doc_reloaded_ranges(const rt_doc* doc);
dd_string rt_doc_path(const rt_doc* doc);
rt_doc_type rt_doc_kind(const rt_doc* doc);
rt_encoding rt_doc_encoding(const rt_doc* doc);
rt_line_ending rt_doc_line_ending(const rt_doc* doc);
bool rt_doc_is_truncated(const rt_doc* doc);
uint64_t rt_doc_disk_time(const rt_doc* doc);
void rt_doc_set_disk_time(rt_doc* doc, uint64_t disk_time);

// ---- Pure rules (no system call; tested without a file) -------------------------------------------------------------

// The encoding a file's first bytes announce. A UTF-32 mark is checked first, then UTF-8's and UTF-16's (LE, then BE), as
// the C++ program checks them; then BOM-less UTF-16 by a NUL pattern in the first four bytes; else UTF-8. bom_bytes
// receives the length of the mark the encoding consumed, 0 when there is none.
rt_encoding rt_doc_detect_encoding(dd_view_u8 bytes, size_t* bom_bytes);

// A whole file's text as UTF-8, its line breaks as they are: UTF-16 and UTF-32 are decoded into scratch without their mark,
// and any other bytes are answered as they came. DD_MALFORMED when the units do not decode.
dd_status rt_doc_text_utf8(dd_view_u8 bytes, dd_arena* scratch, dd_view_u8* text);

// The first CR or LF decides: CRLF is DOS, a CR alone is Mac, an LF alone is Unix. A text with no line break has the
// system's default (rt_default_line_ending), as the C++ program takes it.
rt_line_ending rt_doc_detect_line_endings(dd_view_u8 bytes);

// Whether a file is binary, as the C++ program decides it: its extension is one of the fixed binary extensions, or its
// bytes are not text - not a text byte order mark or a UTF-16 pattern, and holding a NUL or one of the bytes 1 to 6.
// bytes is what the read holds, which is at most RT_DOCUMENT_LOAD_MAX bytes of the file.
bool rt_doc_is_binary(dd_view_u8 bytes, dd_string path);

rt_doc_type rt_doc_type_of(dd_string path, rt_encoding encoding);

// Spell checking is on for .md and .txt files only.
bool rt_doc_spell_checks(dd_string path);

#endif
