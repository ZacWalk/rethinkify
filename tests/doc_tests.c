// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The Document, Encoding, encoding detection, conversion and line-ending cases of tests.cpp, and the round trips that
// the foundation's acceptance requires. Document edits run on the text buffer each document holds.

#include "rt_doc.h"

#include "rt_test_support.h"

#include "rt_path.h"
#include "rt_util.h"

#include "libdesktop/text/buffer.h"
#include "libdesktop/text/utf.h"

#include <stdio.h>
#include <string.h>

typedef void (*edit_fn)(txt_buffer* buffer, txt_group* group, rt_test_run* run);

static txt_buffer* buffer_of(const char* text)
{
	txt_buffer* buffer = NULL;
	const txt_buffer_config config = {.alloc = rt_alloc()};
	if (txt_buffer_create(&config, rt_alloc(), &buffer) != DD_OK) return NULL;
	if (text[0] != 0 && txt_buffer_set_text(buffer, dd_string_cstr(text)) != DD_OK)
	{
		txt_buffer_destroy(buffer, rt_alloc());
		return NULL;
	}
	return buffer;
}

// The document's whole text, in the case's arena.
static dd_string text_of(rt_test_run* run, const txt_buffer* buffer)
{
	size_t len = 0;
	const dd_status measured = txt_buffer_document(buffer, (dd_slice_u8){0}, &len);
	if (measured != DD_OK && measured != DD_TOO_SMALL) return dd_string_cstr("(no text)");
	if (len == 0) return ld_string_make(NULL, 0);
	const dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), len);
	if (storage.p == NULL || txt_buffer_document(buffer, storage, &len) != DD_OK) return dd_string_cstr("(no text)");
	return dd_string_make(storage.p, len);
}

// One edit as a case: the text it makes, its undo and its redo, as the C++ test_edit_undo_redo checks them.
static void check_edit(rt_test_run* run, const char* initial, const char* expected, edit_fn edit)
{
	txt_buffer* buffer = buffer_of(initial);
	if (buffer == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the buffer could not be made"));
		return;
	}
	{
		txt_group group;
		txt_group_begin(buffer, &group);
		edit(buffer, &group, run);
		rt_test_expect_equal_string(run, dd_string_cstr(expected), text_of(run, buffer), dd_string_cstr("the edit"));
		txt_group_end(&group);
	}
	txt_location at;
	if (txt_buffer_undo(buffer, &at) == DD_OK)
		rt_test_expect_equal_string(run, dd_string_cstr(initial), text_of(run, buffer), dd_string_cstr("undo"));
	else rt_test_expect_true(run, false, dd_string_cstr("undo"));
	if (txt_buffer_redo(buffer, &at) == DD_OK)
		rt_test_expect_equal_string(run, dd_string_cstr(expected), text_of(run, buffer), dd_string_cstr("redo"));
	else rt_test_expect_true(run, false, dd_string_cstr("redo"));
	txt_buffer_destroy(buffer, rt_alloc());
}

static void insert_chars(txt_buffer* buffer, txt_group* group, const char* chars, txt_location at)
{
	for (const char* c = chars; *c != 0; ++c)
	{
		txt_location end;
		txt_buffer_insert_char(group, at, (uint8_t)*c, &end);
		at = end;
	}
	(void)buffer;
}

static txt_selection sel(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
	const txt_selection s = {{x0, y0}, {x1, y1}};
	return s;
}

static txt_location loc(int32_t x, int32_t y)
{
	const txt_location at = {x, y};
	return at;
}

static void insert_text_at(txt_group* group, txt_location at, const char* text)
{
	txt_location end;
	txt_buffer_insert_text(group, at, dd_string_cstr(text), &end);
}

// ---- Document -----------------------------------------------------------------------------------------------------------

static void should_insert_single_chars(rt_test_run* run)
{
	txt_buffer* buffer = buffer_of("");
	txt_group group;
	txt_group_begin(buffer, &group);
	insert_chars(buffer, &group, "Hello\nWorld", loc(0, 0));
	txt_group_end(&group);
	rt_test_expect_equal_string(run, dd_string_cstr("Hello\nWorld"), text_of(run, buffer), dd_string_cstr("the text"));

	txt_group_begin(buffer, &group);
	insert_chars(buffer, &group, "Line\n", loc(0, 0));
	txt_group_end(&group);
	rt_test_expect_equal_string(run, dd_string_cstr("Line\nHello\nWorld"), text_of(run, buffer),
	                            dd_string_cstr("the text after a second insert"));
	txt_buffer_destroy(buffer, rt_alloc());
}

static void split_line_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	(void)run;
	txt_location end;
	txt_buffer_insert_char(g, loc(4, 0), '\n', &end);
}

static void should_split_line(rt_test_run* run)
{
	check_edit(run, "line of text", "line\n of text", split_line_edit);
}

static void combine_line_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	(void)run;
	txt_location result;
	txt_buffer_delete_before(g, loc(0, 1), &result);
}

static void should_combine_line(rt_test_run* run)
{
	check_edit(run, "line \nof text", "line of text", combine_line_edit);
}

static void delete_chars_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	(void)run;
	txt_location result;
	txt_buffer_delete_before(g, loc(2, 0), &result);
	txt_buffer_delete_before(g, loc(2, 1), &result);
	txt_buffer_delete_before(g, loc(2, 2), &result);
}

static void should_delete_chars(rt_test_run* run)
{
	check_edit(run, "one\ntwo\nthree", "oe\nto\ntree", delete_chars_edit);
}

static void delete_selection_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	(void)run;
	txt_location start;
	txt_buffer_delete_selection(g, sel(2, 0, 10, 0), &start);
}

static void should_delete_selection(rt_test_run* run)
{
	check_edit(run, "line of text", "lixt", delete_selection_edit);
}

static void delete2_line_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	(void)run;
	txt_location start;
	txt_buffer_delete_selection(g, sel(2, 0, 2, 2), &start);
}

static void should_delete2_line_selection(rt_test_run* run)
{
	check_edit(run, "one\ntwo\nthree", "onree", delete2_line_edit);
}

static void delete1_line_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	txt_location start;
	txt_buffer_delete_selection(g, sel(2, 1, 2, 2), &start);
	rt_test_expect_equal_string(run, dd_string_cstr("one\ntwree"), text_of(run, b),
	                            dd_string_cstr("the first deletion"));
	txt_buffer_delete_selection(g, sel(2, 0, 5, 1), &start);
}

static void should_delete1_line_selection(rt_test_run* run)
{
	check_edit(run, "one\ntwo\nthree", "on", delete1_line_edit);
}

static void insert_selection_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	(void)run;
	insert_text_at(g, loc(6, 0), "one\ntwo\nthree");
}

static void should_insert_selection(rt_test_run* run)
{
	check_edit(run, "line of text", "line oone\ntwo\nthreef text", insert_selection_edit);
}

static void insert_crlf_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	(void)b;
	(void)run;
	insert_text_at(g, loc(1, 0), "one\r\ntwo\r\nthree");
}

static void should_insert_crlf_text(rt_test_run* run)
{
	check_edit(run, "ab", "aone\ntwo\nthreeb", insert_crlf_edit);
}

static void should_return_selection(rt_test_run* run)
{
	txt_buffer* buffer = buffer_of("one\ntwo\nthree");
	dd_string out = ld_string_make(NULL, 0);
	size_t len = 0;
	dd_status status = txt_buffer_text(buffer, sel(2, 0, 2, 2), dd_string_cstr("\n"), (dd_slice_u8){0}, &len);
	if (status == DD_OK || status == DD_TOO_SMALL)
	{
		const dd_slice_u8 storage = dd_arena_bytes(rt_test_arena(run), len != 0 ? len : 1);
		status = storage.p != NULL ? txt_buffer_text(buffer, sel(2, 0, 2, 2), dd_string_cstr("\n"), storage, &len)
		                           : DD_NO_MEMORY;
		if (status == DD_OK) out = dd_string_make(storage.p, len);
	}
	rt_test_expect_true(run, status == DD_OK, dd_string_cstr("the selection's text"));
	rt_test_expect_equal_string(run, dd_string_cstr("e\ntwo\nth"), out, dd_string_cstr("the selected text"));
	txt_buffer_destroy(buffer, rt_alloc());
}

static void cut_and_paste_edit(txt_buffer* b, txt_group* g, rt_test_run* run)
{
	const dd_string whole = text_of(run, b);
	txt_location end;
	txt_buffer_insert_text(g, loc(0, 1), whole, &end);
}

static void should_cut_and_paste(rt_test_run* run)
{
	check_edit(run, "one\ntwo\nthree", "one\none\ntwo\nthreetwo\nthree", cut_and_paste_edit);
}

static void should_ignore_carriage_return_char(rt_test_run* run)
{
	txt_buffer* buffer = buffer_of("ab");
	txt_group group;
	txt_group_begin(buffer, &group);
	txt_location end;
	txt_buffer_insert_char(&group, loc(1, 0), '\r', &end);
	txt_group_end(&group);
	rt_test_expect_equal_string(run, dd_string_cstr("ab"), text_of(run, buffer), dd_string_cstr("the text"));
	rt_test_expect_true(run, !txt_buffer_can_undo(buffer), dd_string_cstr("CR records no undo step"));
	rt_test_expect_true(run, !txt_buffer_is_modified(buffer), dd_string_cstr("CR does not modify"));
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_delete_back_multibyte_char(rt_test_run* run)
{
	const char* initial = "a\xC3\xA9"
						  "b";
	txt_buffer* buffer = buffer_of(initial);
	txt_group group;
	txt_group_begin(buffer, &group);
	txt_location result;
	txt_buffer_delete_before(&group, loc(3, 0), &result);
	txt_group_end(&group);
	rt_test_expect_equal_string(run, dd_string_cstr("ab"), text_of(run, buffer),
	                            dd_string_cstr("whole codepoint erased"));
	txt_location at;
	txt_buffer_undo(buffer, &at);
	rt_test_expect_equal_string(run, dd_string_cstr(initial), text_of(run, buffer),
	                            dd_string_cstr("undo restores the codepoint"));
	txt_buffer_redo(buffer, &at);
	rt_test_expect_equal_string(run, dd_string_cstr("ab"), text_of(run, buffer), dd_string_cstr("redo"));
	txt_buffer_destroy(buffer, rt_alloc());
}

static void should_max_line_length_grows_on_typing(rt_test_run* run)
{
	txt_buffer* buffer = buffer_of("ab\nlonger line");
	rt_test_expect_equal_i64(run, 11, txt_buffer_max_line_length(buffer), dd_string_cstr("initial longest line"));
	txt_group group;
	txt_group_begin(buffer, &group);
	insert_chars(buffer, &group, "cdefghijklmn", loc(2, 0));
	txt_group_end(&group);
	rt_test_expect_equal_i64(run, 14, txt_buffer_max_line_length(buffer),
	                         dd_string_cstr("max line length after typing"));
	txt_buffer_destroy(buffer, rt_alloc());
}

// ---- Encoding -----------------------------------------------------------------------------------------------------------

typedef void (*edit_fn)(txt_buffer* buffer, txt_group* group, rt_test_run* run);
// Reads path as a document, fills a document with it and saves it: the bytes that come back.
static bool save_round_trip(rt_test_run* run, dd_string path, dd_view_u8* saved, dd_error* error)
{
	dd_arena* arena = rt_test_arena(run);
	const dd_arena_mark mark = dd_arena_save(arena);
	const dd_block* read = NULL;
	const dd_status status = rt_doc_read(path, arena, &read, error);
	if (status != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return false;
	}
	rt_doc* doc = NULL;
	bool ok = rt_doc_new(path, &doc) == DD_OK && rt_doc_fill(doc, read) == DD_OK;
	rt_block_free(read);
	dd_arena_restore(arena, mark);
	if (ok) ok = rt_doc_save(doc, path, rt_doc_saved_fingerprint(doc), arena, error) == DD_OK;
	if (doc != NULL) rt_doc_free(doc);
	return ok && rt_test_read_file(run, path, saved);
}

static void should_save_preserve_bom_presence(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("no_bom.txt"), &path)) return;
	const dd_string no_bom = dd_string_cstr("hello\r\nworld");
	dd_view_u8 back;
	if (!rt_test_write_file(run, path, ld_view_u8_make(no_bom.p, no_bom.len))) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!save_round_trip(run, path, &back, &error)) return;
	rt_test_expect_equal_string(run, no_bom, ld_string_make(back.p, back.len), dd_string_cstr("no BOM added on save"));

	dd_string bom_path;
	if (!rt_test_file(run, dd_string_cstr("bom.txt"), &bom_path)) return;
	const dd_string with_bom = dd_string_cstr("\xEF\xBB\xBF"
	                                          "hello");
	if (!rt_test_write_file(run, bom_path, ld_view_u8_make(with_bom.p, with_bom.len))) return;
	if (!save_round_trip(run, bom_path, &back, &error)) return;
	rt_test_expect_equal_string(run, with_bom, ld_string_make(back.p, back.len),
	                            dd_string_cstr("BOM preserved on save"));
}

static void should_save_preserves_utf16_encoding(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("utf16.txt"), &path)) return;
	static const uint8_t le[] = {0xFF, 0xFE, 0x68, 0x00, 0x69, 0x00};
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_view_u8 back;
	if (!rt_test_write_file(run, path, ld_view_u8_make(le, sizeof le))) return;
	if (!save_round_trip(run, path, &back, &error)) return;
	rt_test_expect_equal_string(run, ld_string_make(le, sizeof le), ld_string_make(back.p, back.len),
	                            dd_string_cstr("written back as UTF-16 with its BOM"));

	// Each unit goes out in the file's order, a surrogate pair's too.
	dd_string be_path;
	if (!rt_test_file(run, dd_string_cstr("utf16be.txt"), &be_path)) return;
	static const uint8_t be[] = {0xFE, 0xFF, 0x00, 0x68, 0xD8, 0x3D, 0xDE, 0x00};
	if (!rt_test_write_file(run, be_path, ld_view_u8_make(be, sizeof be))) return;
	if (!save_round_trip(run, be_path, &back, &error)) return;
	rt_test_expect_equal_string(run, ld_string_make(be, sizeof be), ld_string_make(back.p, back.len),
	                            dd_string_cstr("written back big-endian, byte for byte"));
}

static void should_write_a_new_document_with_the_systems_line_ending(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("new.txt"), &path)) return;
	rt_doc* doc = NULL;
	if (rt_doc_new(path, &doc) != DD_OK)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the document"));
		return;
	}
	txt_buffer_set_text(rt_doc_buffer(doc), dd_string_cstr("one\ntwo"));
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = rt_doc_save(doc, path, 0, rt_test_arena(run), &error);
	rt_doc_free(doc);
	if (!rt_test_expect_true(run, status == DD_OK, dd_string_cstr("the save"))) return;
	dd_view_u8 back;
	if (!rt_test_read_file(run, path, &back)) return;
	const dd_string expected = rt_host_is_windows() ? dd_string_cstr("one\r\ntwo") : dd_string_cstr("one\ntwo");
	rt_test_expect_equal_string(run, expected, ld_string_make(back.p, back.len),
	                            dd_string_cstr("the system's line ending"));
}

// ---- Encoding detection -------------------------------------------------------------------------------------------------

static void check_encoding(rt_test_run* run, const uint8_t* data, size_t size, rt_encoding expected, size_t header,
                           const char* message)
{
	size_t bom = 0;
	const rt_encoding enc = rt_doc_detect_encoding(ld_view_u8_make(data, size), &bom);
	char text[96];
	snprintf(text, sizeof text, "%s encoding", message);
	rt_test_expect_equal_i64(run, (int64_t)expected, (int64_t)enc, dd_string_cstr(text));
	snprintf(text, sizeof text, "%s header", message);
	rt_test_expect_equal_size(run, header, bom, dd_string_cstr(text));
}

static void should_detect_utf8_bom(rt_test_run* run)
{
	static const uint8_t d[] = {0xEF, 0xBB, 0xBF, 'H', 'e', 'l', 'l', 'o'};
	check_encoding(run, d, sizeof d, RT_ENC_UTF8, 3, "UTF-8 BOM");
}

static void should_detect_utf16le_bom(rt_test_run* run)
{
	static const uint8_t d[] = {0xFF, 0xFE, 'H', 0x00, 'i', 0x00};
	check_encoding(run, d, sizeof d, RT_ENC_UTF16LE, 2, "UTF-16 LE BOM");
}

static void should_detect_utf16be_bom(rt_test_run* run)
{
	static const uint8_t d[] = {0xFE, 0xFF, 0x00, 'H', 0x00, 'i'};
	check_encoding(run, d, sizeof d, RT_ENC_UTF16BE, 2, "UTF-16 BE BOM");
}

static void should_detect_utf32le_bom(rt_test_run* run)
{
	static const uint8_t d[] = {0xFF, 0xFE, 0x00, 0x00, 'H', 0x00, 0x00, 0x00};
	check_encoding(run, d, sizeof d, RT_ENC_UTF32LE, 4, "UTF-32 LE BOM");
}

static void should_detect_utf32be_bom(rt_test_run* run)
{
	static const uint8_t d[] = {0x00, 0x00, 0xFE, 0xFF, 0x00, 0x00, 0x00, 'H'};
	check_encoding(run, d, sizeof d, RT_ENC_UTF32BE, 4, "UTF-32 BE BOM");
}

static void should_detect_utf16le_no_bom(rt_test_run* run)
{
	static const uint8_t d[] = {'H', 0x00, 'i', 0x00};
	check_encoding(run, d, sizeof d, RT_ENC_UTF16LE, 0, "UTF-16 LE no BOM");
}

static void should_detect_utf16be_no_bom(rt_test_run* run)
{
	static const uint8_t d[] = {0x00, 'H', 0x00, 'i'};
	check_encoding(run, d, sizeof d, RT_ENC_UTF16BE, 0, "UTF-16 BE no BOM");
}

static void should_detect_utf8_default(rt_test_run* run)
{
	static const uint8_t d[] = {'H', 'e', 'l', 'l', 'o'};
	check_encoding(run, d, sizeof d, RT_ENC_UTF8, 0, "default UTF-8");
}

static void should_detect_utf8_without_bom(rt_test_run* run)
{
	static const uint8_t d[] = {'H', 'e', 'l', 'l', 'o', ' ', 'W', 'o', 'r', 'l', 'd'};
	check_encoding(run, d, sizeof d, RT_ENC_UTF8, 0, "UTF-8 without BOM");
}

static void should_detect_small_files(rt_test_run* run)
{
	static const uint8_t one[] = {'A'};
	check_encoding(run, one, 1, RT_ENC_UTF8, 0, "1-byte file");
	static const uint8_t bom16[] = {0xFF, 0xFE};
	check_encoding(run, bom16, 2, RT_ENC_UTF16LE, 2, "2-byte UTF-16 LE BOM");
	static const uint8_t bom8[] = {0xEF, 0xBB, 0xBF};
	check_encoding(run, bom8, 3, RT_ENC_UTF8, 3, "3-byte UTF-8 BOM");
}

static void should_prioritize_utf32_over_utf16_bom(rt_test_run* run)
{
	static const uint8_t d[] = {0xFF, 0xFE, 0x00, 0x00, 0x41, 0x00, 0x00, 0x00};
	check_encoding(run, d, sizeof d, RT_ENC_UTF32LE, 4, "UTF-32 LE over UTF-16 LE");
}

// ---- Conversion ---------------------------------------------------------------------------------------------------------

static dd_view_u16 to_utf16(rt_test_run* run, const char* utf8)
{
	const dd_string s = dd_string_cstr(utf8);
	const size_t n = txt_utf8_to_utf16_size(s);
	uint16_t* units = dd_arena_array(rt_test_arena(run), n == 0 ? 1 : n, sizeof *units, _Alignof(uint16_t));
	size_t written = 0;
	if (units == NULL || txt_utf8_to_utf16(s, ld_slice_u16_make(units, n), &written) != DD_OK) written = 0;
	return ld_view_u16_make(units, written);
}

static void should_utf8_to_utf16_ascii(rt_test_run* run)
{
	const dd_view_u16 hello = to_utf16(run, "Hello");
	rt_test_expect_equal_size(run, 5, hello.len, dd_string_cstr("ascii length"));
	rt_test_expect_true(run, hello.len == 5 && hello.p[0] == 'H' && hello.p[4] == 'o', dd_string_cstr("ascii units"));
	rt_test_expect_equal_size(run, 0, to_utf16(run, "").len, dd_string_cstr("empty text"));
}

static void should_utf8_to_utf16_multibyte(rt_test_run* run)
{
	const dd_view_u16 em = to_utf16(run, "\xE2\x80\x94");
	rt_test_expect_equal_size(run, 1, em.len, dd_string_cstr("em-dash length"));
	rt_test_expect_true(run, em.len == 1 && em.p[0] == 0x2014, dd_string_cstr("em-dash codepoint"));
}

static void should_utf16_to_utf8_roundtrip(rt_test_run* run)
{
	const uint16_t emdash[] = {0x2014};
	const size_t n = txt_utf16_to_utf8_size(ld_view_u16_make(emdash, 1));
	rt_test_expect_equal_size(run, 3, n, dd_string_cstr("em-dash UTF-8 byte count"));
	uint8_t utf8[3];
	size_t written = 0;
	rt_test_expect_true(run,
	                    txt_utf16_to_utf8(ld_view_u16_make(emdash, 1), ld_slice_u8_make(utf8, 3), &written) == DD_OK,
	                    dd_string_cstr("the conversion"));
	rt_test_expect_true(run, written == 3 && utf8[0] == 0xE2 && utf8[1] == 0x80 && utf8[2] == 0x94,
	                    dd_string_cstr("em-dash bytes E2 80 94"));
	const dd_view_u16 back = to_utf16(run, "\xE2\x80\x94");
	rt_test_expect_true(run, back.len == 1 && back.p[0] == 0x2014, dd_string_cstr("em-dash round-trip"));
}

static void should_utf8_to_utf16_mixed(rt_test_run* run)
{
	const dd_view_u16 r = to_utf16(run, "key \xE2\x80\x94 value");
	rt_test_expect_equal_size(run, 11, r.len, dd_string_cstr("mixed UTF-8 length"));
	if (r.len != 11) return;
	rt_test_expect_true(run, r.p[0] == 'k', dd_string_cstr("mixed char 0"));
	rt_test_expect_true(run, r.p[4] == 0x2014, dd_string_cstr("mixed em-dash"));
	rt_test_expect_true(run, r.p[6] == 'v', dd_string_cstr("mixed char after em-dash"));
}

static void should_utf8_to_utf16_various_symbols(rt_test_run* run)
{
	const dd_view_u16 euro = to_utf16(run, "\xE2\x82\xAC");
	rt_test_expect_true(run, euro.len == 1 && euro.p[0] == 0x20AC, dd_string_cstr("euro sign"));
	const dd_view_u16 copyright = to_utf16(run, "\xC2\xA9");
	rt_test_expect_true(run, copyright.len == 1 && copyright.p[0] == 0x00A9, dd_string_cstr("copyright sign"));
	const dd_view_u16 hiragana = to_utf16(run, "\xE3\x81\x82");
	rt_test_expect_true(run, hiragana.len == 1 && hiragana.p[0] == 0x3042, dd_string_cstr("hiragana A"));
}

// ---- Line endings -------------------------------------------------------------------------------------------------------

static void should_detect_crlf_line_endings(rt_test_run* run)
{
	static const uint8_t d[] = {'H', 'e', 'l', 'l', 'o', 0x0D, 0x0A, 'W', 'o', 'r', 'l', 'd'};
	rt_test_expect_equal_i64(run, RT_EOL_DOS, rt_doc_detect_line_endings(ld_view_u8_make(d, sizeof d)),
	                         dd_string_cstr("CRLF"));
}

static void should_detect_lf_line_endings(rt_test_run* run)
{
	static const uint8_t d[] = {'H', 'e', 'l', 'l', 'o', 0x0A, 'W', 'o', 'r', 'l', 'd'};
	rt_test_expect_equal_i64(run, RT_EOL_UNIX, rt_doc_detect_line_endings(ld_view_u8_make(d, sizeof d)),
	                         dd_string_cstr("LF"));
}

static void should_detect_lfcr_line_endings(rt_test_run* run)
{
	static const uint8_t d[] = {'H', 'e', 'l', 'l', 'o', 0x0A, 0x0D, 'W', 'o', 'r', 'l', 'd'};
	rt_test_expect_equal_i64(run, RT_EOL_UNIX, rt_doc_detect_line_endings(ld_view_u8_make(d, sizeof d)),
	                         dd_string_cstr("LFCR"));
}

// ---- Round trips --------------------------------------------------------------------------------------------------------

// The sample as code points: a line break is LF, which each case replaces with its own line ending.
static const uint32_t sample[] = {'f', 'i', 'r', 's', 't', ' ',     'l',  'i', 'n',    'e',  '\n', 's',
                                  'e', 'c', 'o', 'n', 'd', ' ',     0xFC, ' ', 0x20AC, '\n', '\n', 'e',
                                  'm', 'o', 'j', 'i', ' ', 0x1F600, ' ',  'e', 'n',    'd'};

typedef enum sample_eol
{
	EOL_CRLF,
	EOL_LF,
	EOL_CR,
	EOL_NONE,
} sample_eol;

static const char* const eol_names[] = {"CRLF", "LF", "CR", "no line break"};
static const char* const encoding_names[] = {"UTF-8", "UTF-16LE", "UTF-16BE", "UTF-32LE", "UTF-32BE"};

static size_t put_unit(uint8_t* out, size_t at, uint32_t value, size_t width, bool big)
{
	for (size_t i = 0; i < width; ++i)
	{
		const size_t shift = big ? 8 * (width - 1 - i) : 8 * i;
		out[at + i] = (uint8_t)(value >> shift);
	}
	return at + width;
}

// Encodes the sample in encoding with eol and the byte order mark, if bom, and a line break at the end if trailing.
static size_t encode_sample(uint8_t* out, rt_encoding encoding, sample_eol eol, bool bom, bool trailing)
{
	size_t at = 0;
	const bool big = encoding == RT_ENC_UTF16BE || encoding == RT_ENC_UTF32BE;
	if (bom)
	{
		if (encoding == RT_ENC_UTF8)
		{
			static const uint8_t utf8_bom[] = {0xEF, 0xBB, 0xBF};
			memcpy(out, utf8_bom, sizeof utf8_bom);
			at = sizeof utf8_bom;
		}
		else if (encoding == RT_ENC_UTF16LE || encoding == RT_ENC_UTF16BE) at = put_unit(out, at, 0xFEFF, 2, big);
		else at = put_unit(out, at, 0xFEFF, 4, big);
	}
	const size_t count = sizeof sample / sizeof sample[0];
	for (size_t i = 0; i < count + (trailing ? 1 : 0); ++i)
	{
		uint32_t cp = i < count ? sample[i] : '\n';
		if (cp == '\n')
		{
			if (eol == EOL_NONE)
			{
				cp = ' ';
			}
			else if (eol == EOL_CRLF)
			{
				if (encoding == RT_ENC_UTF8) out[at++] = '\r';
				else
					at = put_unit(out, at, '\r', encoding == RT_ENC_UTF16LE || encoding == RT_ENC_UTF16BE ? 2 : 4, big);
				cp = '\n';
			}
			else if (eol == EOL_CR)
			{
				cp = '\r';
			}
		}
		switch (encoding)
		{
		case RT_ENC_UTF8:
			if (cp < 0x80) out[at++] = (uint8_t)cp;
			else if (cp < 0x800)
			{
				out[at++] = (uint8_t)(0xC0 | (cp >> 6));
				out[at++] = (uint8_t)(0x80 | (cp & 0x3F));
			}
			else if (cp < 0x10000)
			{
				out[at++] = (uint8_t)(0xE0 | (cp >> 12));
				out[at++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
				out[at++] = (uint8_t)(0x80 | (cp & 0x3F));
			}
			else
			{
				out[at++] = (uint8_t)(0xF0 | (cp >> 18));
				out[at++] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
				out[at++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
				out[at++] = (uint8_t)(0x80 | (cp & 0x3F));
			}
			break;
		case RT_ENC_UTF16LE:
		case RT_ENC_UTF16BE:
			if (cp < 0x10000) at = put_unit(out, at, cp, 2, big);
			else
			{
				const uint32_t v = cp - 0x10000;
				at = put_unit(out, at, 0xD800 + (v >> 10), 2, big);
				at = put_unit(out, at, 0xDC00 + (v & 0x3FF), 2, big);
			}
			break;
		case RT_ENC_UTF32LE:
		case RT_ENC_UTF32BE:
		case RT_ENC_BINARY: at = put_unit(out, at, cp, 4, big); break;
		}
	}
	return at;
}

static void round_trip_case(rt_test_run* run, rt_encoding encoding, sample_eol eol, bool bom, bool trailing)
{
	uint8_t* bytes = dd_arena_alloc_uninit(rt_test_arena(run), 4096, 1);
	if (bytes == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the sample does not fit"));
		return;
	}
	const size_t size = encode_sample(bytes, encoding, eol, bom, trailing);
	char name[160];
	snprintf(name, sizeof name, "%s, %s, %s BOM, %s", encoding_names[encoding <= RT_ENC_UTF32BE ? encoding : 0],
	         eol_names[eol], bom ? "with a" : "without a", trailing ? "a trailing line break" : "no trailing break");
	dd_string path;
	const char file[] = "round.txt";
	if (!rt_test_file(run, dd_string_cstr(file), &path)) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_view_u8 back;
	if (!rt_test_write_file(run, path, ld_view_u8_make(bytes, size))) return;
	if (!save_round_trip(run, path, &back, &error))
	{
		rt_test_expect_true(run, false, dd_string_cstr(error.text[0] != 0 ? error.text : "the round trip failed"));
		return;
	}
	rt_test_expect_equal_string(run, ld_string_make(bytes, size), ld_string_make(back.p, back.len),
	                            dd_string_cstr(name));
}

static void should_round_trip_every_encoding_line_ending_and_bom(rt_test_run* run)
{
	const rt_encoding encodings[] = {RT_ENC_UTF8, RT_ENC_UTF16LE, RT_ENC_UTF16BE, RT_ENC_UTF32LE, RT_ENC_UTF32BE};
	const sample_eol eols[] = {EOL_CRLF, EOL_LF, EOL_CR, EOL_NONE};
	for (size_t e = 0; e < sizeof encodings / sizeof encodings[0]; ++e)
	{
		// UTF-32 is recognised by its byte order mark alone, as the C++ program recognises it.
		const bool utf32 = encodings[e] == RT_ENC_UTF32LE || encodings[e] == RT_ENC_UTF32BE;
		for (size_t l = 0; l < sizeof eols / sizeof eols[0]; ++l)
		{
			for (int32_t bom = 0; bom <= 1; ++bom)
			{
				if (utf32 && !bom) continue;
				for (int32_t trailing = 0; trailing <= 1; ++trailing)
					round_trip_case(run, encodings[e], eols[l], bom != 0, trailing != 0);
			}
		}
	}
}

static void should_refuse_to_save_truncated_document(rt_test_run* run)
{
	// A file of ASCII lines, larger than the load limit: the read holds its first 2 MiB and the document is read only.
	const size_t size = RT_DOCUMENT_LOAD_MAX + 4096;
	uint8_t* bytes = dd_arena_alloc_uninit(rt_test_arena(run), size, 1);
	if (bytes == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the file does not fit"));
		return;
	}
	for (size_t i = 0; i < size; ++i) bytes[i] = (uint8_t)(i % 60 == 59 ? '\n' : 'a' + (i % 26));
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("big.txt"), &path)) return;
	if (!rt_test_write_file(run, path, ld_view_u8_make(bytes, size))) return;

	dd_arena* arena = rt_test_arena(run);
	const dd_block* read = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!rt_test_expect_true(run, rt_doc_read(path, arena, &read, &error) == DD_OK, dd_string_cstr("the read"))) return;
	rt_doc* doc = NULL;
	rt_doc_new(path, &doc);
	rt_doc_fill(doc, read);
	rt_block_free(read);
	rt_test_expect_true(run, rt_doc_is_truncated(doc), dd_string_cstr("document reports truncation"));
	rt_test_expect_true(run, txt_buffer_is_read_only(rt_doc_buffer(doc)), dd_string_cstr("truncated is read only"));
	rt_test_expect_true(run, rt_doc_save(doc, path, 0, arena, &error) == DD_ACCESS_DENIED,
	                    dd_string_cstr("save refused"));
	dd_view_u8 back;
	if (rt_test_read_file(run, path, &back))
		rt_test_expect_equal_string(run, ld_string_make(bytes, size), ld_string_make(back.p, back.len),
		                            dd_string_cstr("file left untouched"));
	rt_doc_free(doc);
}

static void should_read_the_first_two_mebibytes_and_trim_a_cut_character(rt_test_run* run)
{
	// The character starts two bytes before the limit, so the read ends inside it, and the partial character is dropped.
	const size_t limit = RT_DOCUMENT_LOAD_MAX;
	uint8_t* bytes = dd_arena_alloc_uninit(rt_test_arena(run), limit + 16, 1);
	if (bytes == NULL)
	{
		rt_test_expect_true(run, false, dd_string_cstr("the file does not fit"));
		return;
	}
	memset(bytes, 'x', limit - 2);
	bytes[limit - 2] = 0xE2;
	bytes[limit - 1] = 0x82;
	bytes[limit] = 0xAC;
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("cut.txt"), &path)) return;
	if (!rt_test_write_file(run, path, ld_view_u8_make(bytes, limit + 1))) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_block* read = NULL;
	if (!rt_test_expect_true(run, rt_doc_read(path, rt_test_arena(run), &read, &error) == DD_OK,
	                         dd_string_cstr("the read")))
		return;
	rt_doc* doc = NULL;
	rt_doc_new(path, &doc);
	rt_doc_fill(doc, read);
	rt_block_free(read);
	rt_test_expect_equal_size(run, limit - 2, text_of(run, rt_doc_buffer(doc)).len, dd_string_cstr("the text kept"));
	rt_doc_free(doc);
}

static void should_read_a_binary_file_as_read_only_bytes(rt_test_run* run)
{
	static const uint8_t data[] = {
		0x00, 0x01, 0x02, 0xFF, 'A', '\r', '\n', '1', '2', '3', '4', '5', '6', '7', '8', '9', 0x00, 'Z',
	};
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("data.bin"), &path)) return;
	if (!rt_test_write_file(run, path, ld_view_u8_make(data, sizeof data))) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_block* read = NULL;
	if (!rt_test_expect_true(run, rt_doc_read(path, rt_test_arena(run), &read, &error) == DD_OK,
	                         dd_string_cstr("the read")))
		return;
	rt_doc* doc = NULL;
	if (!rt_test_expect_true(run, rt_doc_new(path, &doc) == DD_OK, dd_string_cstr("the document opens")))
	{
		rt_block_free(read);
		return;
	}
	const dd_status filled = rt_doc_fill(doc, read);
	rt_block_free(read);
	if (!rt_test_expect_true(run, filled == DD_OK, dd_string_cstr("the bytes load into the document")))
	{
		rt_doc_free(doc);
		return;
	}
	txt_buffer* buffer = rt_doc_buffer(doc);
	rt_test_expect_true(run, rt_doc_kind(doc) == RT_DOC_HEX, dd_string_cstr("shown as hex"));
	if (rt_test_expect_true(run, txt_buffer_line_count(buffer) == 2, dd_string_cstr("the hex view has two rows")))
	{
		rt_test_expect_equal_string(run, ld_string_make(data, 16), txt_buffer_line(buffer, 0),
		                            dd_string_cstr("the first row keeps all sixteen bytes, including CR and LF"));
		rt_test_expect_equal_string(run, ld_string_make(data + 16, sizeof data - 16), txt_buffer_line(buffer, 1),
		                            dd_string_cstr("the last row keeps the remaining bytes"));
	}
	rt_test_expect_true(run, txt_buffer_is_read_only(buffer), dd_string_cstr("the binary buffer is read-only"));
	rt_test_expect_true(run, rt_doc_save(doc, path, 0, rt_test_arena(run), &error) == DD_ACCESS_DENIED,
	                    dd_string_cstr("a binary file is not saved"));
	rt_doc_free(doc);
}

static void should_read_text_with_lf_line_breaks_in_scratch_or_a_block(rt_test_run* run)
{
	static const uint8_t mixed[] = {'a', '\r', '\n', 'b', '\r', 'c', '\n'};
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("lines.txt"), &path)) return;
	if (!rt_test_write_file(run, path, ld_view_u8_make(mixed, sizeof mixed))) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_string text = ld_string_make(NULL, 0);
	rt_test_expect_true(run, rt_doc_read_text_scratch(path, rt_test_arena(run), &text, &error) == DD_OK,
	                    dd_string_cstr("the scratch read"));
	rt_test_expect_equal_string(run, dd_string_cstr("a\nb\nc\n"), text,
	                            dd_string_cstr("the scratch text has LF line breaks"));
	const dd_block* read = NULL;
	if (rt_test_expect_true(run, rt_doc_read(path, rt_test_arena(run), &read, &error) == DD_OK,
	                        dd_string_cstr("the block read")))
	{
		rt_test_expect_equal_string(run, dd_string_cstr("a\nb\nc\n"), rt_doc_read_text(read),
		                            dd_string_cstr("the block's text has LF line breaks"));
		rt_block_free(read);
	}
	static const uint8_t data[] = {0x00, 0x01, 0x02, 0xFF, 'A'};
	dd_string binary_path;
	if (!rt_test_file(run, dd_string_cstr("text.bin"), &binary_path)) return;
	if (!rt_test_write_file(run, binary_path, ld_view_u8_make(data, sizeof data))) return;
	dd_string none = ld_string_make(NULL, 0);
	rt_test_expect_true(run, rt_doc_read_text_scratch(binary_path, rt_test_arena(run), &none, &error) == DD_UNSUPPORTED,
	                    dd_string_cstr("a binary file has no text"));
}

static void should_round_trip_a_path_beyond_the_old_limit(rt_test_run* run)
{
	// A name of 240 characters puts the file's path past 260, which Windows refused before its long paths.
	char name[300];
	memset(name, 'n', 240);
	memcpy(name + 240, ".txt", 5);
	dd_string path;
	if (!rt_test_file(run, ld_string_make((const uint8_t*)name, 244), &path)) return;
	const dd_string text = dd_string_cstr("long path\r\nline two");
	if (!rt_test_write_file(run, path, ld_view_u8_make(text.p, text.len))) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_view_u8 back;
	if (!save_round_trip(run, path, &back, &error)) return;
	rt_test_expect_equal_string(run, text, ld_string_make(back.p, back.len), dd_string_cstr("the long path's bytes"));
}

static void should_report_a_missing_file_and_a_folder(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("absent.txt"), &path)) return;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_block* read = NULL;
	rt_test_expect_true(run, rt_doc_read(path, rt_test_arena(run), &read, &error) == DD_NOT_FOUND,
	                    dd_string_cstr("a missing file"));
	rt_test_expect_true(run, rt_doc_read(rt_path_parent(path), rt_test_arena(run), &read, &error) == DD_IS_DIRECTORY,
	                    dd_string_cstr("a folder"));
}

// An empty file is an empty document, not a missing one: its packed text is a valid empty string, which fills an editable buffer
// with one empty line, and the copy of an empty buffer is valid and empty too.
static void should_open_an_empty_file_as_an_empty_document(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("empty.txt"), &path))
	{
		return;
	}
	const dd_view_u8 nothing = {NULL, 0};
	if (!rt_test_write_file(run, path, nothing))
	{
		return;
	}
	const dd_block* read = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!rt_test_expect_true(run, rt_doc_read(path, rt_test_arena(run), &read, &error) == DD_OK,
	                         dd_string_cstr("the empty file reads")))
	{
		return;
	}
	const dd_string packed = rt_doc_read_text(read);
	rt_test_expect_true(run, packed.p != NULL && packed.len == 0, dd_string_cstr("its packed text is valid and empty"));

	rt_doc* doc = NULL;
	if (rt_test_expect_true(run, rt_doc_new(path, &doc) == DD_OK, dd_string_cstr("a document is made")))
	{
		rt_test_expect_true(run, rt_doc_fill(doc, read) == DD_OK, dd_string_cstr("the document takes the empty text"));
		txt_buffer* buffer = rt_doc_buffer(doc);
		rt_test_expect_equal_size(run, 1, txt_buffer_line_count(buffer), dd_string_cstr("it has one empty line"));
		rt_test_expect_true(run, !txt_buffer_is_read_only(buffer) && !txt_buffer_is_modified(buffer),
		                    dd_string_cstr("it is editable and unmodified"));
		dd_string copy = {0};
		const dd_status copied = rt_doc_text_copy(doc, UINT64_MAX, rt_test_arena(run), &copy);
		rt_test_expect_true(run, copied == DD_OK, dd_string_cstr("the copy of an empty buffer is made"));
		rt_test_expect_true(run, copy.p != NULL && copy.len == 0,
		                    dd_string_cstr("an empty buffer copies as a valid empty text"));
		rt_doc_free(doc);
	}
	rt_block_free(read);
}

static void should_spell_check_prose_only(rt_test_run* run)
{
	rt_test_expect_true(run, rt_doc_spell_checks(dd_string_cstr("C:\\notes\\a.md")), dd_string_cstr("markdown"));
	rt_test_expect_true(run, rt_doc_spell_checks(dd_string_cstr("C:\\notes\\a.TXT")), dd_string_cstr("txt, any case"));
	rt_test_expect_true(run, !rt_doc_spell_checks(dd_string_cstr("C:\\code\\a.cpp")), dd_string_cstr("source"));
}

// ---- The case list --------------------------------------------------------------------------------------------------------

static void should_insert_single_chars_case(dd_test* t)
{
	rt_test_case(t, should_insert_single_chars);
}

static void should_split_line_case(dd_test* t)
{
	rt_test_case(t, should_split_line);
}

static void should_combine_line_case(dd_test* t)
{
	rt_test_case(t, should_combine_line);
}

static void should_delete_chars_case(dd_test* t)
{
	rt_test_case(t, should_delete_chars);
}

static void should_delete_selection_case(dd_test* t)
{
	rt_test_case(t, should_delete_selection);
}

static void should_delete1_line_selection_case(dd_test* t)
{
	rt_test_case(t, should_delete1_line_selection);
}

static void should_delete2_line_selection_case(dd_test* t)
{
	rt_test_case(t, should_delete2_line_selection);
}

static void should_insert_selection_case(dd_test* t)
{
	rt_test_case(t, should_insert_selection);
}

static void should_insert_crlf_text_case(dd_test* t)
{
	rt_test_case(t, should_insert_crlf_text);
}

static void should_return_selection_case(dd_test* t)
{
	rt_test_case(t, should_return_selection);
}

static void should_cut_and_paste_case(dd_test* t)
{
	rt_test_case(t, should_cut_and_paste);
}

static void should_ignore_carriage_return_char_case(dd_test* t)
{
	rt_test_case(t, should_ignore_carriage_return_char);
}

static void should_delete_back_multibyte_char_case(dd_test* t)
{
	rt_test_case(t, should_delete_back_multibyte_char);
}

static void should_max_line_length_grows_on_typing_case(dd_test* t)
{
	rt_test_case(t, should_max_line_length_grows_on_typing);
}

static void should_save_preserve_bom_presence_case(dd_test* t)
{
	rt_test_case(t, should_save_preserve_bom_presence);
}

static void should_save_preserves_utf16_encoding_case(dd_test* t)
{
	rt_test_case(t, should_save_preserves_utf16_encoding);
}

static void should_write_a_new_document_with_the_systems_line_ending_case(dd_test* t)
{
	rt_test_case(t, should_write_a_new_document_with_the_systems_line_ending);
}

static void should_detect_utf8_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf8_bom);
}

static void should_detect_utf16le_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf16le_bom);
}

static void should_detect_utf16be_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf16be_bom);
}

static void should_detect_utf32le_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf32le_bom);
}

static void should_detect_utf32be_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf32be_bom);
}

static void should_detect_utf16le_no_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf16le_no_bom);
}

static void should_detect_utf16be_no_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf16be_no_bom);
}

static void should_detect_utf8_default_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf8_default);
}

static void should_detect_utf8_without_bom_case(dd_test* t)
{
	rt_test_case(t, should_detect_utf8_without_bom);
}

static void should_detect_small_files_case(dd_test* t)
{
	rt_test_case(t, should_detect_small_files);
}

static void should_prioritize_utf32_over_utf16_bom_case(dd_test* t)
{
	rt_test_case(t, should_prioritize_utf32_over_utf16_bom);
}

static void should_utf8_to_utf16_ascii_case(dd_test* t)
{
	rt_test_case(t, should_utf8_to_utf16_ascii);
}

static void should_utf8_to_utf16_multibyte_case(dd_test* t)
{
	rt_test_case(t, should_utf8_to_utf16_multibyte);
}

static void should_utf16_to_utf8_roundtrip_case(dd_test* t)
{
	rt_test_case(t, should_utf16_to_utf8_roundtrip);
}

static void should_utf8_to_utf16_mixed_case(dd_test* t)
{
	rt_test_case(t, should_utf8_to_utf16_mixed);
}

static void should_utf8_to_utf16_various_symbols_case(dd_test* t)
{
	rt_test_case(t, should_utf8_to_utf16_various_symbols);
}

static void should_detect_crlf_line_endings_case(dd_test* t)
{
	rt_test_case(t, should_detect_crlf_line_endings);
}

static void should_detect_lf_line_endings_case(dd_test* t)
{
	rt_test_case(t, should_detect_lf_line_endings);
}

static void should_detect_lfcr_line_endings_case(dd_test* t)
{
	rt_test_case(t, should_detect_lfcr_line_endings);
}

static void should_refuse_to_save_truncated_document_case(dd_test* t)
{
	rt_test_case(t, should_refuse_to_save_truncated_document);
}

static void should_read_the_first_two_mebibytes_and_trim_a_cut_character_case(dd_test* t)
{
	rt_test_case(t, should_read_the_first_two_mebibytes_and_trim_a_cut_character);
}

static void should_round_trip_every_encoding_line_ending_and_bom_case(dd_test* t)
{
	rt_test_case(t, should_round_trip_every_encoding_line_ending_and_bom);
}

static void should_read_a_binary_file_as_read_only_bytes_case(dd_test* t)
{
	rt_test_case(t, should_read_a_binary_file_as_read_only_bytes);
}

static void should_read_text_with_lf_line_breaks_in_scratch_or_a_block_case(dd_test* t)
{
	rt_test_case(t, should_read_text_with_lf_line_breaks_in_scratch_or_a_block);
}

static void should_round_trip_a_path_beyond_the_old_limit_case(dd_test* t)
{
	rt_test_case(t, should_round_trip_a_path_beyond_the_old_limit);
}

static void should_report_a_missing_file_and_a_folder_case(dd_test* t)
{
	rt_test_case(t, should_report_a_missing_file_and_a_folder);
}

static void should_spell_check_prose_only_case(dd_test* t)
{
	rt_test_case(t, should_spell_check_prose_only);
}

static void should_open_an_empty_file_as_an_empty_document_case(dd_test* t)
{
	rt_test_case(t, should_open_an_empty_file_as_an_empty_document);
}

static void should_reject_incomplete_unicode(rt_test_run* run)
{
	dd_string path;
	if (!rt_test_file(run, dd_string_cstr("partial.txt"), &path)) return;
	const uint8_t utf16[] = {0xff, 0xfe, 'A', 0, 'B'};
	const uint8_t utf32[] = {0, 0, 0xfe, 0xff, 0, 0, 0, 'A', 0, 0};
	const uint8_t surrogate[] = {0xfe, 0xff, 0xd8, 0};
	const dd_view_u8 inputs[] = {{utf16, sizeof utf16}, {utf32, sizeof utf32}, {surrogate, sizeof surrogate}};
	for (size_t i = 0; i < sizeof inputs / sizeof inputs[0]; ++i)
	{
		if (!rt_test_write_file(run, path, inputs[i])) return;
		dd_error error = {0};
		const dd_block* read = NULL;
		DD_EXPECT(rt_test_of(run), rt_doc_read(path, rt_test_arena(run), &read, &error) == DD_MALFORMED);
		DD_EXPECT(rt_test_of(run), read == NULL);
		rt_block_free(read);
	}
}

static void should_reject_incomplete_unicode_case(dd_test* t)
{
	rt_test_case(t, should_reject_incomplete_unicode);
}

static dd_status create_with_refusals(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)alloc;
	(void)ctx;
	static const uint8_t long_name[4096] = {'x'};
	rt_doc* doc = NULL;
	const dd_status status = rt_doc_new(dd_string_make(long_name, sizeof long_name), &doc);
	DD_EXPECT(t, (status == DD_OK) == (doc != NULL));
	rt_doc_free(doc);
	return status;
}

static void should_release_partial_documents(rt_test_run* run)
{
	dd_test_refuse_each(rt_test_of(run), create_with_refusals, NULL);
}

static void should_release_partial_documents_case(dd_test* t)
{
	rt_test_case(t, should_release_partial_documents);
}

static const dd_test_case cases[] = {
	{"should_release_partial_documents", should_release_partial_documents_case},
	{"should_reject_incomplete_unicode", should_reject_incomplete_unicode_case},
	{"should_insert_single_chars", should_insert_single_chars_case},
	{"should_split_line", should_split_line_case},
	{"should_combine_line", should_combine_line_case},
	{"should_delete_chars", should_delete_chars_case},
	{"should_delete_selection", should_delete_selection_case},
	{"should_delete1_line_selection", should_delete1_line_selection_case},
	{"should_delete2_line_selection", should_delete2_line_selection_case},
	{"should_insert_selection", should_insert_selection_case},
	{"should_insert_crlf_text", should_insert_crlf_text_case},
	{"should_return_selection", should_return_selection_case},
	{"should_cut_and_paste", should_cut_and_paste_case},
	{"should_ignore_carriage_return_char", should_ignore_carriage_return_char_case},
	{"should_delete_back_multibyte_char", should_delete_back_multibyte_char_case},
	{"should_max_line_length_grows_on_typing", should_max_line_length_grows_on_typing_case},
	{"should_save_preserve_bom_presence", should_save_preserve_bom_presence_case},
	{"should_save_preserves_utf16_encoding", should_save_preserves_utf16_encoding_case},
	{"should_write_a_new_document_with_the_systems_line_ending",
     should_write_a_new_document_with_the_systems_line_ending_case},
	{"should_detect_utf8_bom", should_detect_utf8_bom_case},
	{"should_detect_utf16le_bom", should_detect_utf16le_bom_case},
	{"should_detect_utf16be_bom", should_detect_utf16be_bom_case},
	{"should_detect_utf32le_bom", should_detect_utf32le_bom_case},
	{"should_detect_utf32be_bom", should_detect_utf32be_bom_case},
	{"should_detect_utf16le_no_bom", should_detect_utf16le_no_bom_case},
	{"should_detect_utf16be_no_bom", should_detect_utf16be_no_bom_case},
	{"should_detect_utf8_default", should_detect_utf8_default_case},
	{"should_detect_utf8_without_bom", should_detect_utf8_without_bom_case},
	{"should_detect_small_files", should_detect_small_files_case},
	{"should_prioritize_utf32_over_utf16_bom", should_prioritize_utf32_over_utf16_bom_case},
	{"should_utf8_to_utf16_ascii", should_utf8_to_utf16_ascii_case},
	{"should_utf8_to_utf16_multibyte", should_utf8_to_utf16_multibyte_case},
	{"should_utf16_to_utf8_roundtrip", should_utf16_to_utf8_roundtrip_case},
	{"should_utf8_to_utf16_mixed", should_utf8_to_utf16_mixed_case},
	{"should_utf8_to_utf16_various_symbols", should_utf8_to_utf16_various_symbols_case},
	{"should_detect_crlf_line_endings", should_detect_crlf_line_endings_case},
	{"should_detect_lf_line_endings", should_detect_lf_line_endings_case},
	{"should_detect_lfcr_line_endings", should_detect_lfcr_line_endings_case},
	{"should_refuse_to_save_truncated_document", should_refuse_to_save_truncated_document_case},
	{"should_read_the_first_two_mebibytes_and_trim_a_cut_character",
     should_read_the_first_two_mebibytes_and_trim_a_cut_character_case},
	{"should_round_trip_every_encoding_line_ending_and_bom", should_round_trip_every_encoding_line_ending_and_bom_case},
	{"should_read_a_binary_file_as_read_only_bytes", should_read_a_binary_file_as_read_only_bytes_case},
	{"should_read_text_with_lf_line_breaks_in_scratch_or_a_block",
     should_read_text_with_lf_line_breaks_in_scratch_or_a_block_case},
	{"should_round_trip_a_path_beyond_the_old_limit", should_round_trip_a_path_beyond_the_old_limit_case},
	{"should_report_a_missing_file_and_a_folder", should_report_a_missing_file_and_a_folder_case},
	{"should_spell_check_prose_only", should_spell_check_prose_only_case},
	{"should_open_an_empty_file_as_an_empty_document", should_open_an_empty_file_as_an_empty_document_case},
};

const dd_test_suite rt_doc_suite = {"doc", cases, sizeof cases / sizeof cases[0]};
