// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. Internal to rt_signals: shared by rt_signals.c, rt_sig_scan.c, rt_sig_checks.c and rt_sig_clone.c. No other
// module includes it.

#ifndef RT_SIG_INTERNAL_H
#define RT_SIG_INTERNAL_H

#include "rt_base.h"

#include "rt_code.h"
#include "rt_signals.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline bool rt_sig_is_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static inline bool rt_sig_is_upper(uint8_t c)
{
	return c >= 'A' && c <= 'Z';
}

static inline bool rt_sig_is_lower(uint8_t c)
{
	return c >= 'a' && c <= 'z';
}

static inline bool rt_sig_is_alpha(uint8_t c)
{
	return rt_sig_is_upper(c) || rt_sig_is_lower(c);
}

static inline bool rt_sig_is_alnum(uint8_t c)
{
	return rt_sig_is_alpha(c) || rt_sig_is_digit(c);
}

// Bytes of a UTF-8 sequence belong to an identifier, as everywhere else in the editor.
static inline bool rt_sig_is_ident(uint8_t c)
{
	return rt_sig_is_alnum(c) || c == '_' || c >= 0x80;
}

static inline bool rt_sig_is_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

static inline uint8_t rt_sig_lower_of(uint8_t c)
{
	return rt_sig_is_upper(c) ? (uint8_t)(c - 'A' + 'a') : c;
}

typedef enum rt_sig_dialect
{
	RT_SIG_DIA_PLAIN = 0,
	RT_SIG_DIA_C_LIKE, // Go, Java, Kotlin, Swift, CSS and the rest with C's comments
	RT_SIG_DIA_CPP,
	RT_SIG_DIA_CSHARP,
	RT_SIG_DIA_RUST,
	RT_SIG_DIA_JS,
	RT_SIG_DIA_PYTHON,
	RT_SIG_DIA_HASH, // shell, PowerShell, YAML, TOML, CMake: # comments
} rt_sig_dialect;

typedef struct rt_sig_kind
{
	rt_language lang;
	rt_sig_dialect dia;
	bool code; // a program rather than data or prose
} rt_sig_kind;

enum
{
	RT_SIG_LINE_CODE = 1, // something besides white space and comments
	RT_SIG_LINE_COMMENT = 2,
	RT_SIG_LINE_DOC = 4, // a documentation comment: ///, //!, /** */
};

// A line's bytes in the text, without its line ending.
typedef struct rt_sig_line
{
	uint32_t begin;
	uint32_t length;
} rt_sig_line;

// The bytes of a comment or a string literal's inside, and the line they start on.
typedef struct rt_sig_piece
{
	uint32_t line;
	uint32_t begin;
	uint32_t length;
} rt_sig_piece;

typedef struct rt_sig_line_view
{
	const rt_sig_line* p;
	size_t len;
} rt_sig_line_view;

typedef struct rt_sig_piece_view
{
	const rt_sig_piece* p;
	size_t len;
} rt_sig_piece_view;

// A text cut into lines, with its comments and string literals found once. code is the text with comments and the insides
// of string literals blanked, byte for byte.
typedef struct rt_sig_scanned
{
	dd_string text;
	rt_sig_line_view lines;
	dd_string code;
	dd_view_u8 flags; // RT_SIG_LINE_* per line
	rt_sig_piece_view comments;
	rt_sig_piece_view strings;
} rt_sig_scanned;

// A growable array in an arena: its items are elem bytes each, aligned to align. A push that the arena refuses leaves the
// array as it was and returns false.
typedef struct rt_sig_array
{
	void* items;
	size_t len;
	size_t cap;
	size_t elem;
	size_t align;
} rt_sig_array;

// The text of a message, built in an arena: its bytes are a rt_sig_array of bytes.
typedef struct rt_sig_text
{
	dd_arena* arena;
	rt_sig_array bytes;
	bool failed; // an append the arena refused
} rt_sig_text;

// The lines two texts change, as the line diff gives them: per current line and per baseline line whether it is added or
// removed, per baseline line the current line in its place, and the runs of changed lines.
typedef struct rt_sig_hunk
{
	int32_t base_first;
	int32_t base_last;
	int32_t cur_first;
	int32_t cur_last;
} rt_sig_hunk;

typedef struct rt_sig_changes
{
	dd_slice_u8 added;
	dd_slice_u8 removed;
	dd_slice_i32 to_current;
	rt_sig_array hunks; // rt_sig_hunk
	int32_t added_count;
	int32_t removed_count;
} rt_sig_changes;

// A significant line of a text: the line, its hash ignoring white space, its trimmed text and, for a removed baseline line,
// its place among the baseline's significant lines.
typedef struct rt_sig_sigline
{
	int32_t line;
	uint64_t hash;
	dd_string text;
	int32_t rank;
} rt_sig_sigline;

// A function a text declares: its name, scope and lines, its Cognitive Complexity and nesting, and whether it has a body.
typedef struct rt_sig_function
{
	dd_string name;
	dd_string scope;
	int32_t line;
	int32_t end_line;
	int32_t complexity;
	int32_t nesting;
	bool body;
} rt_sig_function;

// A test case a text defines: its name, its lines with attributes and decorators, and whether it is skipped.
typedef struct rt_sig_test_unit
{
	dd_string name;
	int32_t line;
	int32_t end_line;
	bool skipped;
} rt_sig_test_unit;

// One file of a change while its analysis runs: its input, its kind and its two scanned texts, the lines the change
// changed, its report's lists, and what the change-wide checks need of it.
typedef struct rt_sig_file
{
	const rt_signal_input* in;
	const rt_signal_limits* lim;
	dd_arena* arena;
	rt_signal_work* work;
	rt_sig_kind kind;
	bool is_test;
	bool identical;
	bool failed; // an emit the arena refused: the analysis reports no memory
	rt_sig_scanned base;
	rt_sig_scanned cur;
	rt_sig_changes changes;
	dd_slice_u8 added;    // per current line: inside an added or changed run (the report's added_ranges as a mask)
	dd_slice_u8 removed;  // per baseline line: inside a removed or changed run (the report's removed_ranges as a mask)
	rt_sig_array signals; // rt_signal
	rt_sig_array functions;    // rt_function_change
	rt_sig_array added_runs;   // rt_line_range
	rt_sig_array removed_runs; // rt_line_range
	int32_t added_lines;
	int32_t removed_lines;
	int32_t complexity_delta;
	rt_sig_array base_fns; // rt_sig_function, every function of the baseline
	rt_sig_array cur_fns;  // rt_sig_function, every function of the current text
	// The change-wide checks' view of the file (rt_sig_clone.c).
	dd_slice_i32 base_gaps;
	dd_slice_i32 cur_gaps;
	rt_sig_array removed_sig; // rt_sig_sigline: the significant baseline lines the change removed
	dd_slice_u8 consumed;     // per removed_sig entry: already moved
} rt_sig_file;

// A pairing of a baseline entry with a current one; -1 for none.
typedef struct rt_sig_pair
{
	int32_t base;
	int32_t cur;
} rt_sig_pair;

// The growable arrays, text and records of rt_sig_scan.c.
void rt_sig_array_init(rt_sig_array* a, size_t elem, size_t align);
bool rt_sig_array_push(dd_arena* arena, rt_sig_array* a, const void* item);
bool rt_sig_array_append(dd_arena* arena, rt_sig_array* a, const void* items, size_t count);
bool rt_sig_array_reserve(dd_arena* arena, rt_sig_array* a, size_t count);
dd_view_u8 rt_sig_array_view(const rt_sig_array* a);

void rt_sig_text_begin(rt_sig_text* t, dd_arena* arena);
void rt_sig_text_add(rt_sig_text* t, dd_string s);
void rt_sig_text_int(rt_sig_text* t, int64_t value);
void rt_sig_text_counted(rt_sig_text* t, size_t n, dd_string noun);
dd_string rt_sig_text_end(const rt_sig_text* t);

// The strings of review_signals.cpp: trimming, searching (case-insensitive where C++ searches so), words and brackets.
dd_string rt_sig_trim(dd_string s);
dd_string rt_sig_sub(dd_string s, size_t from, size_t to);
size_t rt_sig_ifind(dd_string text, dd_string needle, size_t from);
bool rt_sig_istarts_with(dd_string text, dd_string lower_prefix);
bool rt_sig_iends_with(dd_string text, dd_string lower_suffix);
bool rt_sig_starts_with(dd_string text, dd_string prefix);
bool rt_sig_ends_with(dd_string text, dd_string suffix);
bool rt_sig_equal(dd_string a, dd_string b);
bool rt_sig_iequal(dd_string a, dd_string b);
size_t rt_sig_find(dd_string text, dd_string pattern, size_t from);
size_t rt_sig_find_byte(dd_string text, uint8_t c, size_t from);
size_t rt_sig_rfind_byte(dd_string text, uint8_t c);
size_t rt_sig_find_token(dd_string text, dd_string pattern, size_t from);
size_t rt_sig_find_word(dd_string text, dd_string word, size_t from);
bool rt_sig_ends_with_word(dd_string text, dd_string word);
int32_t rt_sig_count_tokens(dd_string code, dd_view_string patterns, bool whole_word);
dd_string rt_sig_first_token(dd_string code, dd_view_string patterns);
bool rt_sig_one_of(dd_string word, dd_view_string words);
dd_string rt_sig_file_name_of(dd_string path);
dd_string rt_sig_folder_of(dd_string path);
dd_string rt_sig_extension_of(dd_string name);
bool rt_sig_looks_like_test(dd_string path);
size_t rt_sig_skip_space(dd_string code, size_t k);
size_t rt_sig_match_bracket(dd_string code, size_t open, size_t limit);
size_t rt_sig_match_open(dd_string code, size_t close, size_t floor);
int32_t rt_sig_indent_of(dd_string line);
uint64_t rt_sig_normal_hash(dd_string t);
bool rt_sig_normal_equal(dd_string a, dd_string b);
dd_string rt_sig_clip(dd_arena* arena, dd_string text, size_t max_bytes);
size_t rt_sig_offset_in(dd_string whole, dd_string part);

// The scanner and the line changes (rt_sig_scan.c).
rt_sig_kind rt_sig_kind_of(dd_string path);
dd_status rt_sig_scan(dd_string text, rt_sig_dialect d, dd_arena* arena, rt_signal_work* work, rt_sig_scanned* out);
dd_string rt_sig_line_text(const rt_sig_scanned* s, size_t line);
dd_string rt_sig_code_line(const rt_sig_scanned* s, size_t line);
bool rt_sig_has(const rt_sig_scanned* s, size_t line, uint8_t flag);
size_t rt_sig_line_offset(const rt_sig_scanned* s, size_t line);
int32_t rt_sig_line_at(const rt_sig_scanned* s, size_t offset);
rt_sig_piece_view rt_sig_pieces_on(rt_sig_piece_view pieces, size_t line);
dd_string rt_sig_piece_text(const rt_sig_scanned* s, const rt_sig_piece* piece);
dd_status rt_sig_compare_lines(const rt_sig_scanned* base, const rt_sig_scanned* cur, dd_arena* arena,
                               rt_sig_changes* out);
dd_status rt_sig_runs_of(dd_arena* arena, dd_view_u8 mask, rt_sig_array* out);
dd_status rt_sig_mask_of(dd_arena* arena, rt_range_view runs, size_t size, dd_slice_u8* out);
dd_status rt_sig_gaps_of(dd_arena* arena, dd_view_u8 changed, dd_slice_i32* out);
bool rt_sig_is_significant(const rt_sig_scanned* s, size_t line);
dd_status rt_sig_significant_lines(const rt_sig_scanned* s, dd_arena* arena, rt_sig_array* out);
dd_status rt_sig_stable_sort(dd_arena* arena, rt_sig_array* a, bool (*less)(const void* x, const void* y));
void rt_sig_finish_report(rt_sig_file* f);

// The declarations and tests of a text, and the count of its assertions (rt_sig_checks.c).
dd_status rt_sig_functions_of(const rt_sig_scanned* s, rt_sig_kind kind, dd_arena* arena, rt_signal_work* work,
                              rt_sig_array* out);
dd_status rt_sig_test_units(const rt_sig_scanned* s, rt_sig_dialect d, dd_arena* arena, rt_sig_array* out);
int32_t rt_sig_count_assertions(dd_string code, rt_sig_dialect d);
dd_status rt_sig_file_checks(rt_sig_file* f);

// The change-wide checks (rt_sig_clone.c): copies, moves, untested changes, unresolved imports and large changes.
dd_status rt_sig_change_wide(rt_sig_file* files, size_t count, const rt_signal_queries* queries);

// Appends a signal to f's report, with its evidence clipped as the report keeps it. The symbol and message are views in
// the analysis arena, or empty.
void rt_sig_emit(rt_sig_file* f, rt_signal_kind kind, rt_signal_level level, int32_t line, dd_string symbol,
                 dd_string message, dd_string evidence);

#endif
