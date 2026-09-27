// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_doc.h"

#include "rt_path.h"
#include "rt_util.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/utf.h"

#include <string.h>

// The packed read: the text or bytes and what the file was.
#define RT_DOC_MAGIC UINT32_C(0x434F4452) // "RDOC"
#define RT_DOC_VERSION UINT32_C(1)
#define RT_RELOAD_MAGIC UINT32_C(0x444C5252) // "RRLD"
#define RT_DOC_FLAG_BOM UINT32_C(1)
#define RT_DOC_FLAG_TRUNCATED UINT32_C(2)

enum
{
	RT_HEX_ROW_BYTES = 16
};

typedef struct rt_doc_block
{
	dd_block head;
	uint32_t encoding;   // rt_encoding
	int32_t line_ending; // rt_line_ending
	uint32_t flags;      // RT_DOC_FLAG_*
	uint32_t zero;
	uint64_t disk_time;
	uint64_t fingerprint;
	dd_ref text; // the text, its line breaks as LF; for a binary file, its bytes
} rt_doc_block;

_Static_assert(sizeof(rt_doc_block) == 56, "rt_doc_block is 56 bytes");

typedef struct rt_doc_draft
{
	rt_encoding encoding;
	rt_line_ending line_ending;
	bool has_bom;
	bool truncated;
	uint64_t disk_time;
	uint64_t fingerprint;
	dd_string text;
} rt_doc_draft;

struct rt_doc
{
	dd_arena arena; // the record and the path: freed whole with the document
	txt_buffer* buffer;
	dd_string path;
	const dd_block* reload;
	rt_encoding encoding;
	rt_line_ending line_ending;
	bool has_bom;
	bool truncated;
	uint64_t disk_time;
	uint64_t fingerprint;
};

// ---- Helpers ----------------------------------------------------------------------------------------------------------

static void set_error(dd_error* error, const dd_status status, const char* text)
{
	if (error == NULL) return;
	error->status = status;
	size_t n = strlen(text);
	if (n >= sizeof error->text) n = sizeof error->text - 1;
	memcpy(error->text, text, n);
	error->text[n] = 0;
}

static uint64_t disk_time_of(const int64_t modified)
{
	const uint64_t value = (uint64_t)modified;
	return value <= RT_DISK_TIME_PLACEHOLDER ? 2 : value;
}

static uint8_t lower_ascii(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

// Whether text is name, compared as ASCII without case.
static bool ascii_equal_folded(const dd_string text, const char* name)
{
	const size_t n = strlen(name);
	if (text.len != n) return false;
	for (size_t i = 0; i < n; ++i)
	{
		if (lower_ascii(text.p[i]) != (uint8_t)name[i]) return false;
	}
	return true;
}

// The extension without its dot, as the C++ program's document kinds read it.
static dd_string extension_without_dot(const dd_string path)
{
	const dd_string ext = rt_path_extension(path);
	if (ext.len != 0 && ext.p[0] == '.') return ld_string_sub(ext, 1, ext.len - 1);
	return ext;
}

static bool has_extension(const dd_string path, const char* const* names, const size_t count)
{
	const dd_string ext = extension_without_dot(path);
	for (size_t i = 0; i < count; ++i)
	{
		if (ascii_equal_folded(ext, names[i])) return true;
	}
	return false;
}

// The extensions a file is binary by, whatever its bytes say (document.cpp's is_binary_extension).
static bool is_binary_extension(const dd_string path)
{
	static const char* const names[] = {
		".exe",  ".dll",   ".obj", ".lib",  ".pdb", ".ilk",    ".pch", ".o",      ".a",   ".so",  ".png",
		".jpg",  ".jpeg",  ".gif", ".bmp",  ".ico", ".zip",    ".7z",  ".rar",    ".tar", ".gz",  ".pdf",
		".doc",  ".docx",  ".xls", ".xlsx", ".mp3", ".mp4",    ".avi", ".mov",    ".wav", ".ttf", ".otf",
		".woff", ".woff2", ".bin", ".dat",  ".db",  ".sqlite", ".res", ".recipe",
	};
	const dd_string ext = rt_path_extension(path);
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (ascii_equal_folded(ext, names[i])) return true;
	}
	return false;
}

// document.cpp's is_binary_data: a text byte order mark or a UTF-16 pattern is text; otherwise a NUL, or a byte of 1 to 6,
// makes it binary.
static bool is_binary_bytes(const dd_view_u8 bytes)
{
	if (bytes.len == 0) return false;
	if (bytes.len >= 2)
	{
		if (bytes.p[0] == 0xFF && bytes.p[1] == 0xFE) return false;
		if (bytes.p[0] == 0xFE && bytes.p[1] == 0xFF) return false;
	}
	if (bytes.len >= 4)
	{
		// The UTF-32 marks, which the C program reads as text although the C++ program takes them for binary.
		if (bytes.p[0] == 0xFF && bytes.p[1] == 0xFE && bytes.p[2] == 0 && bytes.p[3] == 0) return false;
		if (bytes.p[0] == 0 && bytes.p[1] == 0 && bytes.p[2] == 0xFE && bytes.p[3] == 0xFF) return false;
	}
	if (bytes.len >= 3 && bytes.p[0] == 0xEF && bytes.p[1] == 0xBB && bytes.p[2] == 0xBF) return false;
	if (bytes.len >= 4)
	{
		if (bytes.p[0] != 0 && bytes.p[1] == 0 && bytes.p[2] != 0 && bytes.p[3] == 0) return false;
		if (bytes.p[0] == 0 && bytes.p[1] != 0 && bytes.p[2] == 0 && bytes.p[3] != 0) return false;
	}
	for (size_t i = 0; i < bytes.len; ++i)
	{
		const uint8_t c = bytes.p[i];
		if (c == 0) return true;
		if (c < 8 && c != 7) return true;
	}
	return false;
}

// The length of data up to its last complete UTF-8 sequence: a truncated read may stop mid-character.
static size_t utf8_complete_prefix(const uint8_t* data, const size_t len)
{
	for (size_t back = 0; back < 4 && back < len; ++back)
	{
		const uint8_t c = data[len - 1 - back];
		if ((c & 0xC0) == 0x80) continue;
		size_t sequence = 1;
		if ((c & 0xE0) == 0xC0) sequence = 2;
		else if ((c & 0xF0) == 0xE0) sequence = 3;
		else if ((c & 0xF8) == 0xF0) sequence = 4;
		return back + 1 >= sequence ? len : len - back - 1;
	}
	return len;
}

// Line breaks as LF, in place: CRLF and CR each become LF, as the C++ program's lines end. Returns the new length.
static size_t normalize_line_breaks(uint8_t* p, const size_t n)
{
	size_t w = 0;
	for (size_t r = 0; r < n; ++r)
	{
		const uint8_t c = p[r];
		if (c == '\r')
		{
			if (r + 1 < n && p[r + 1] == '\n') ++r;
			p[w++] = '\n';
		}
		else
		{
			p[w++] = c;
		}
	}
	return w;
}

// ---- The packed blocks ------------------------------------------------------------------------------------------------

static void layout_doc(dd_packer* p, const void* draft_value)
{
	const rt_doc_draft* d = draft_value;
	const dd_ref at = dd_pack_space(p, sizeof(rt_doc_block), 8);
	const dd_ref text = dd_pack_string(p, d->text);
	rt_doc_block* b = dd_packer_at(p, at);
	if (b == NULL) return;
	b->encoding = (uint32_t)d->encoding;
	b->line_ending = (int32_t)d->line_ending;
	b->flags = (d->has_bom ? RT_DOC_FLAG_BOM : 0) | (d->truncated ? RT_DOC_FLAG_TRUNCATED : 0);
	b->zero = 0;
	b->fingerprint = d->fingerprint;
	b->disk_time = d->disk_time;
	b->text = text;
}

// ---- Making and freeing -----------------------------------------------------------------------------------------------

dd_status rt_doc_new(const dd_string path, rt_doc** out)
{
	*out = NULL;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 4096);
	rt_doc* doc = dd_arena_alloc(&arena, sizeof *doc, _Alignof(rt_doc));
	if (doc == NULL)
	{
		dd_arena_free(&arena);
		return DD_NO_MEMORY;
	}
	doc->arena = arena;
	doc->path = dd_arena_string(&doc->arena, path);
	if (doc->path.p == NULL)
	{
		arena = doc->arena;
		dd_arena_free(&arena);
		return DD_NO_MEMORY;
	}
	const txt_buffer_config config = {.alloc = rt_alloc()};
	const dd_status status = txt_buffer_create(&config, rt_alloc(), &doc->buffer);
	if (status != DD_OK)
	{
		arena = doc->arena;
		dd_arena_free(&arena);
		return status;
	}
	doc->encoding = RT_ENC_UTF8;
	doc->line_ending = RT_EOL_AUTOMATIC;
	*out = doc;
	return DD_OK;
}

void rt_doc_free(rt_doc* doc)
{
	if (doc == NULL) return;
	dd_arena arena = doc->arena; // the record is in the arena, so the arena is taken out before it is freed
	txt_buffer_destroy(doc->buffer, rt_alloc());
	rt_block_free(doc->reload);
	dd_arena_free(&arena);
}

// ---- Accessors --------------------------------------------------------------------------------------------------------

txt_buffer* rt_doc_buffer(rt_doc* doc)
{
	return doc->buffer;
}

dd_status rt_doc_text_copy(const rt_doc* doc, const uint64_t max_bytes, dd_arena* arena, dd_string* out)
{
	*out = dd_string_make(NULL, 0);
	size_t len = 0;
	const dd_status measured = txt_buffer_document(doc->buffer, dd_slice_u8_make(NULL, 0), &len);
	if (measured != DD_OK && measured != DD_TOO_SMALL) return measured;
	if ((uint64_t)len > max_bytes) return DD_TOO_LARGE;
	// An empty text still gets a byte, so it is a valid empty string rather than the null a refusal answers
	uint8_t* p = dd_arena_alloc_uninit(arena, len == 0 ? 1 : len, 1);
	if (p == NULL) return DD_NO_MEMORY;
	const dd_status copied = txt_buffer_document(doc->buffer, dd_slice_u8_make(p, len), &len);
	if (copied != DD_OK) return copied;
	*out = ld_string_make(p, len);
	return DD_OK;
}

typedef struct rt_reload_block
{
	dd_block block;
	dd_span ranges;
} rt_reload_block;

static void pack_reload(dd_packer* pack, const void* draft)
{
	const rt_range_view* ranges = draft;
	const dd_ref header = dd_pack_space(pack, sizeof(rt_reload_block), _Alignof(rt_reload_block));
	const dd_span ref = dd_pack_array(pack, ranges->len, sizeof(rt_line_range), _Alignof(rt_line_range));
	rt_line_range* data = dd_packer_records(pack, ref);
	rt_reload_block* block = dd_packer_at(pack, header);
	if (data != NULL && block != NULL)
	{
		block->ranges = ref;
		memcpy(data, ranges->p, ranges->len * sizeof *data);
	}
}

dd_status rt_doc_set_reloaded_ranges(rt_doc* doc, rt_range_view ranges)
{
	const dd_block* replacement = ranges.len != 0 ? rt_pack(pack_reload, &ranges, RT_RELOAD_MAGIC, 1) : NULL;
	if (ranges.len != 0 && replacement == NULL)
	{
		return DD_NO_MEMORY;
	}
	rt_block_free(doc->reload);
	doc->reload = replacement;
	return DD_OK;
}

rt_range_view rt_doc_reloaded_ranges(const rt_doc* doc)
{
	rt_range_view ranges = {0};
	if (doc->reload != NULL)
	{
		const rt_reload_block* block = (const rt_reload_block*)doc->reload;
		ranges.p = dd_block_array(doc->reload, block->ranges, sizeof(rt_line_range), _Alignof(rt_line_range),
		                          &ranges.len);
	}
	return ranges;
}

dd_string rt_doc_path(const rt_doc* doc)
{
	return doc->path;
}

rt_doc_type rt_doc_kind(const rt_doc* doc)
{
	if (doc->path.len == 0 && txt_buffer_is_read_only(doc->buffer)) return RT_DOC_MARKDOWN;
	return rt_doc_type_of(doc->path, doc->encoding);
}

rt_encoding rt_doc_encoding(const rt_doc* doc)
{
	return doc->encoding;
}

rt_line_ending rt_doc_line_ending(const rt_doc* doc)
{
	return doc->line_ending;
}

bool rt_doc_is_truncated(const rt_doc* doc)
{
	return doc->truncated;
}

uint64_t rt_doc_disk_time(const rt_doc* doc)
{
	return doc->disk_time;
}

void rt_doc_set_disk_time(rt_doc* doc, const uint64_t disk_time)
{
	doc->disk_time = disk_time;
}

// ---- Pure rules -------------------------------------------------------------------------------------------------------

rt_encoding rt_doc_detect_encoding(const dd_view_u8 bytes, size_t* bom_bytes)
{
	const uint8_t* h = bytes.p;
	const size_t n = bytes.len;
	*bom_bytes = 0;
	if (n >= 4 && h[0] == 0xFF && h[1] == 0xFE && h[2] == 0 && h[3] == 0)
	{
		*bom_bytes = 4;
		return RT_ENC_UTF32LE;
	}
	if (n >= 4 && h[0] == 0 && h[1] == 0 && h[2] == 0xFE && h[3] == 0xFF)
	{
		*bom_bytes = 4;
		return RT_ENC_UTF32BE;
	}
	if (n >= 3 && h[0] == 0xEF && h[1] == 0xBB && h[2] == 0xBF)
	{
		*bom_bytes = 3;
		return RT_ENC_UTF8;
	}
	if (n >= 2 && h[0] == 0xFF && h[1] == 0xFE)
	{
		*bom_bytes = 2;
		return RT_ENC_UTF16LE;
	}
	if (n >= 2 && h[0] == 0xFE && h[1] == 0xFF)
	{
		*bom_bytes = 2;
		return RT_ENC_UTF16BE;
	}
	if (n >= 4 && h[0] != 0 && h[1] == 0 && h[2] != 0 && h[3] == 0) return RT_ENC_UTF16LE;
	if (n >= 4 && h[0] == 0 && h[1] != 0 && h[2] == 0 && h[3] != 0) return RT_ENC_UTF16BE;
	return RT_ENC_UTF8;
}

rt_line_ending rt_doc_detect_line_endings(const dd_view_u8 bytes)
{
	for (size_t i = 0; i < bytes.len; ++i)
	{
		if (bytes.p[i] == '\r')
		{
			return i + 1 < bytes.len && bytes.p[i + 1] == '\n' ? RT_EOL_DOS : RT_EOL_MAC;
		}
		if (bytes.p[i] == '\n') return RT_EOL_UNIX;
	}
	return rt_default_line_ending();
}

bool rt_doc_is_binary(const dd_view_u8 bytes, const dd_string path)
{
	return is_binary_extension(path) || is_binary_bytes(bytes);
}

rt_doc_type rt_doc_type_of(const dd_string path, const rt_encoding encoding)
{
	static const char* const csv[] = {"csv"};
	static const char* const markdown[] = {"md", "markdown"};
	if (encoding == RT_ENC_BINARY) return RT_DOC_HEX;
	if (has_extension(path, csv, 1)) return RT_DOC_CSV;
	if (has_extension(path, markdown, 2)) return RT_DOC_MARKDOWN;
	return RT_DOC_TEXT;
}

bool rt_doc_spell_checks(const dd_string path)
{
	static const char* const prose[] = {"md", "txt"};
	return has_extension(path, prose, 2);
}

// ---- Reading ----------------------------------------------------------------------------------------------------------

// UTF-16 units in the byte order given, transcoded to UTF-8 in scratch. The units are read into scratch first.
static dd_status transcode_utf16(const dd_view_u8 bytes, const bool big_endian, const bool truncated, dd_arena* scratch,
                                 uint8_t** out, size_t* out_len)
{
	const size_t units = bytes.len / 2;
	uint16_t* u = dd_arena_array(scratch, units, sizeof *u, _Alignof(uint16_t));
	if (u == NULL && units != 0) return DD_NO_MEMORY;
	for (size_t i = 0; i < units; ++i)
	{
		const uint8_t a = bytes.p[2 * i];
		const uint8_t b = bytes.p[2 * i + 1];
		u[i] = (uint16_t)(big_endian ? (a << 8) | b : a | (b << 8));
	}
	bool high = false;
	for (size_t i = 0; i < units; ++i)
	{
		const bool low = u[i] >= 0xDC00 && u[i] <= 0xDFFF;
		if (high != low) return DD_MALFORMED;
		high = u[i] >= 0xD800 && u[i] <= 0xDBFF;
	}
	if (high && !truncated) return DD_MALFORMED;
	const dd_view_u16 view = ld_view_u16_make(u, high ? units - 1 : units);
	const size_t cap = txt_utf16_to_utf8_size(view);
	uint8_t* text = dd_arena_alloc_uninit(scratch, cap == 0 ? 1 : cap, 1);
	if (text == NULL) return DD_NO_MEMORY;
	size_t written = 0;
	const dd_status status = txt_utf16_to_utf8(view, ld_slice_u8_make(text, cap), &written);
	if (status != DD_OK) return status;
	*out = text;
	*out_len = written;
	return DD_OK;
}

// UTF-32 code points in the byte order given, as UTF-8 in scratch. A value that is no code point is U+FFFD.
static dd_status transcode_utf32(const dd_view_u8 bytes, const bool big_endian, dd_arena* scratch, uint8_t** out,
                                 size_t* out_len)
{
	const size_t units = bytes.len / 4;
	uint8_t* text = dd_arena_alloc_uninit(scratch, units * 4 == 0 ? 1 : units * 4, 1);
	if (text == NULL) return DD_NO_MEMORY;
	size_t written = 0;
	for (size_t i = 0; i < units; ++i)
	{
		const uint8_t* b = bytes.p + 4 * i;
		uint32_t cp = big_endian ? ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]
		                         : ((uint32_t)b[3] << 24) | ((uint32_t)b[2] << 16) | ((uint32_t)b[1] << 8) | b[0];
		if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return DD_MALFORMED;
		written += txt_utf8_encode(cp, ld_slice_u8_make(text + written, 4));
	}
	*out = text;
	*out_len = written;
	return DD_OK;
}

dd_status rt_doc_text_utf8(const dd_view_u8 bytes, dd_arena* scratch, dd_view_u8* text)
{
	*text = bytes;
	size_t bom = 0;
	const rt_encoding encoding = rt_doc_detect_encoding(bytes, &bom);
	const dd_view_u8 units = ld_view_u8_make(bytes.p + bom, bytes.len - bom);
	uint8_t* out = NULL;
	size_t len = 0;
	dd_status status = DD_OK;
	if (encoding == RT_ENC_UTF16LE || encoding == RT_ENC_UTF16BE)
	{
		status = transcode_utf16(units, encoding == RT_ENC_UTF16BE, false, scratch, &out, &len);
	}
	else if (encoding == RT_ENC_UTF32LE || encoding == RT_ENC_UTF32BE)
	{
		status = transcode_utf32(units, encoding == RT_ENC_UTF32BE, scratch, &out, &len);
	}
	else
	{
		return DD_OK;
	}
	if (status == DD_OK) *text = ld_view_u8_make(out, len);
	return status;
}

static uint64_t fingerprint(const dd_view_u8 bytes)
{
	return (((uint64_t)bytes.len + 1) << 32) | txt_number_crc32c(bytes);
}

// Reads path as rt_doc_read reads it: its flags and its text, decoded into scratch, with every line break as LF.
// A binary file's text is its bytes. The draft is the caller's.
static dd_status read_draft(const dd_string path, dd_arena* scratch, rt_doc_draft* draft_out, dd_error* error)
{
	if (!rt_path_is_usable(path))
	{
		set_error(error, DD_INVALID_ARGUMENT, "The path is empty, longer than the program allows, or has a NUL.");
		return DD_INVALID_ARGUMENT;
	}

	// The time is taken before the text is read, so a write while it is read leaves the file newer than the time kept.
	dd_error se;
	memset(&se, 0, sizeof se);
	sys_file_info info;
	dd_status st = sys_path_info(path, &info, &se);
	if (st != DD_OK)
	{
		(void)dd_fail(error, se.status, dd_string_cstr(se.text));
		return st;
	}
	if (info.kind == SYS_KIND_DIRECTORY)
	{
		set_error(error, DD_IS_DIRECTORY, "The path names a folder, not a file.");
		return DD_IS_DIRECTORY;
	}
	const uint64_t disk_time = disk_time_of(info.modified);

	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;
	sys_file file;
	memset(&file, 0, sizeof file);
	st = sys_file_open(path, mode, &file, &se);
	if (st != DD_OK)
	{
		(void)dd_fail(error, se.status, dd_string_cstr(se.text));
		return st;
	}

	uint64_t size = 0;
	st = sys_file_size(&file, &size, &se);
	if (st != DD_OK)
	{
		sys_file_close(&file);
		(void)dd_fail(error, se.status, dd_string_cstr(se.text));
		return st;
	}
	const bool truncated = size > (uint64_t)RT_DOCUMENT_LOAD_MAX;
	const size_t want = truncated ? (size_t)RT_DOCUMENT_LOAD_MAX : (size_t)size;

	uint8_t* bytes = dd_arena_alloc_uninit(scratch, want == 0 ? 1 : want, 1);
	if (bytes == NULL)
	{
		sys_file_close(&file);
		set_error(error, DD_NO_MEMORY, "The file does not fit in the memory the read has.");
		return DD_NO_MEMORY;
	}
	size_t got = 0;
	while (got < want)
	{
		size_t done = 0;
		st = sys_file_read_at(&file, got, ld_slice_u8_make(bytes + got, want - got), &done, &se);
		if (st != DD_OK)
		{
			sys_file_close(&file);
			(void)dd_fail(error, se.status, dd_string_cstr(se.text));
			return st;
		}
		if (done == 0) break;
		got += done;
	}
	sys_file_close(&file);

	if (got != want)
	{
		set_error(error, DD_CHANGED, "The file changed while it was being read.");
		return DD_CHANGED;
	}
	const dd_view_u8 data = ld_view_u8_make(bytes, got);
	rt_doc_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.disk_time = disk_time;
	draft.fingerprint = fingerprint(data);
	draft.truncated = truncated;

	if (rt_doc_is_binary(data, path))
	{
		draft.encoding = RT_ENC_BINARY;
		draft.line_ending = RT_EOL_BINARY;
		draft.text = ld_string_make(bytes, got);
	}
	else
	{
		size_t bom = 0;
		draft.encoding = rt_doc_detect_encoding(data, &bom);
		draft.has_bom = bom > 0;

		// A truncated read can stop mid-character, so its partial tail is dropped.
		size_t length = got;
		if (truncated && draft.encoding == RT_ENC_UTF8) length = utf8_complete_prefix(bytes, got);
		if (bom > length) bom = length;

		uint8_t* text = bytes + bom;
		size_t text_len = length - bom;
		const bool wide16 = draft.encoding == RT_ENC_UTF16LE || draft.encoding == RT_ENC_UTF16BE;
		const bool wide32 = draft.encoding == RT_ENC_UTF32LE || draft.encoding == RT_ENC_UTF32BE;
		if (!truncated && ((wide16 && text_len % 2 != 0) || (wide32 && text_len % 4 != 0)))
		{
			set_error(error, DD_MALFORMED, "The file ends with an incomplete Unicode code unit.");
			return DD_MALFORMED;
		}
		dd_status decoded = DD_OK;
		if (wide16)
		{
			decoded = transcode_utf16(ld_view_u8_make(text, text_len), draft.encoding == RT_ENC_UTF16BE, truncated,
			                          scratch, &text, &text_len);
			if (decoded != DD_OK) set_error(error, decoded, "The file's UTF-16 text does not decode.");
		}
		else if (wide32)
		{
			decoded = transcode_utf32(ld_view_u8_make(text, text_len), draft.encoding == RT_ENC_UTF32BE, scratch, &text,
			                          &text_len);
			if (decoded != DD_OK) set_error(error, decoded, "The file's UTF-32 text does not decode.");
		}
		if (decoded != DD_OK) return decoded;

		// The line ending is read from the text as UTF-8, where a line break is one LF or CR byte. Reading the raw bytes
		// of a UTF-16 file would see the CR of a CRLF followed by a NUL, and would save the file with bare CRs.
		draft.line_ending = rt_doc_detect_line_endings(ld_view_u8_make(text, text_len));
		text_len = normalize_line_breaks(text, text_len);
		draft.text = ld_string_make(text, text_len);
	}

	*draft_out = draft;
	return DD_OK;
}

dd_status rt_doc_read(const dd_string path, dd_arena* scratch, const dd_block** out, dd_error* error)
{
	*out = NULL;
	rt_doc_draft draft;
	const dd_status status = read_draft(path, scratch, &draft, error);
	if (status != DD_OK) return status;
	*out = rt_pack(layout_doc, &draft, RT_DOC_MAGIC, RT_DOC_VERSION);
	if (*out == NULL)
	{
		set_error(error, DD_NO_MEMORY, "The read does not fit in memory.");
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

dd_status rt_doc_read_text_scratch(const dd_string path, dd_arena* scratch, dd_string* text, dd_error* error)
{
	*text = ld_string_make(NULL, 0);
	rt_doc_draft draft;
	const dd_status status = read_draft(path, scratch, &draft, error);
	if (status != DD_OK) return status;
	if (draft.encoding == RT_ENC_BINARY)
	{
		set_error(error, DD_UNSUPPORTED, "The file is binary, so it has no text.");
		return DD_UNSUPPORTED;
	}
	*text = draft.text;
	return DD_OK;
}

dd_string rt_doc_read_text(const dd_block* read)
{
	if (read == NULL) return ld_string_make(NULL, 0);
	const dd_block* checked = dd_block_check((dd_view_u8){(const uint8_t*)read, read->size}, RT_DOC_MAGIC,
	                                         RT_DOC_VERSION);
	if (checked == NULL) return ld_string_make(NULL, 0);
	const rt_doc_block* h = (const rt_doc_block*)read;
	return dd_block_string(read, h->text);
}

bool rt_doc_confirm_unchanged(rt_doc* doc, const dd_block* read)
{
	if (read == NULL ||
	    dd_block_check((dd_view_u8){(const uint8_t*)read, read->size}, RT_DOC_MAGIC, RT_DOC_VERSION) == NULL)
		return false;
	const rt_doc_block* h = (const rt_doc_block*)read;
	const rt_line_ending ending = doc->line_ending == RT_EOL_AUTOMATIC ? rt_default_line_ending() : doc->line_ending;
	if (doc->fingerprint != h->fingerprint || doc->encoding != (rt_encoding)h->encoding ||
	    ending != (rt_line_ending)h->line_ending || doc->has_bom != ((h->flags & RT_DOC_FLAG_BOM) != 0) ||
	    doc->truncated != ((h->flags & RT_DOC_FLAG_TRUNCATED) != 0))
		return false;
	doc->disk_time = h->disk_time;
	return true;
}

dd_status rt_doc_fill(rt_doc* doc, const dd_block* read)
{
	if (read == NULL) return DD_INVALID_ARGUMENT;
	const dd_block* checked = dd_block_check((dd_view_u8){(const uint8_t*)read, read->size}, RT_DOC_MAGIC,
	                                         RT_DOC_VERSION);
	if (checked == NULL) return DD_INVALID_ARGUMENT;
	const rt_doc_block* h = (const rt_doc_block*)read;
	const dd_string text = dd_block_string(read, h->text);
	if (text.p == NULL) return DD_INVALID_ARGUMENT;

	const bool binary = (rt_encoding)h->encoding == RT_ENC_BINARY;
	const dd_status status = binary ? txt_buffer_set_byte_lines(doc->buffer, text, RT_HEX_ROW_BYTES)
	                                : txt_buffer_set_text(doc->buffer, text);
	if (status != DD_OK)
	{
		return status;
	}
	rt_block_free(doc->reload);
	doc->reload = NULL;
	doc->encoding = (rt_encoding)h->encoding;
	doc->line_ending = (rt_line_ending)h->line_ending;
	doc->has_bom = (h->flags & RT_DOC_FLAG_BOM) != 0;
	doc->truncated = (h->flags & RT_DOC_FLAG_TRUNCATED) != 0;
	doc->disk_time = h->disk_time;
	doc->fingerprint = h->fingerprint;

	txt_buffer_reset(doc->buffer);
	txt_buffer_set_read_only(doc->buffer, binary || doc->truncated);
	txt_buffer_set_modified(doc->buffer, false);
	txt_buffer_set_spell_check(doc->buffer, rt_doc_spell_checks(doc->path));
	return DD_OK;
}

// ---- Writing ----------------------------------------------------------------------------------------------------------

typedef struct rt_doc_out
{
	sys_file file;
	uint64_t at; // the file offset buf[0] is written at
	uint32_t crc;
	uint8_t* buf; // RT_DOC_WRITE_CHUNK bytes of the scratch arena
	size_t len;   // the bytes buf holds
	rt_encoding encoding;
	dd_status status; // the first failure; the bytes after it are dropped
	dd_error error;
} rt_doc_out;

static void out_flush(rt_doc_out* o)
{
	o->crc = txt_number_crc32c_update(o->crc, ld_view_u8_make(o->buf, o->len));
	size_t written = 0;
	while (o->status == DD_OK && written < o->len)
	{
		size_t done = 0;
		const dd_status st = sys_file_write_at(&o->file, o->at + written,
		                                       ld_view_u8_make(o->buf + written, o->len - written), &done, &o->error);
		if (st != DD_OK) o->status = st;
		else if (done == 0) o->status = DD_IO;
		written += done;
	}
	o->at += written;
	o->len = 0;
}

static void out_bytes(rt_doc_out* o, const uint8_t* p, size_t n)
{
	while (n > 0 && o->status == DD_OK)
	{
		const size_t take = n < RT_DOC_WRITE_CHUNK - o->len ? n : RT_DOC_WRITE_CHUNK - o->len;
		memcpy(o->buf + o->len, p, take);
		o->len += take;
		p += take;
		n -= take;
		if (o->len == RT_DOC_WRITE_CHUNK) out_flush(o);
	}
}

static void out_unit16(rt_doc_out* o, const uint16_t unit, const bool big_endian)
{
	const uint8_t b[2] = {big_endian ? (uint8_t)(unit >> 8) : (uint8_t)unit,
	                      big_endian ? (uint8_t)unit : (uint8_t)(unit >> 8)};
	out_bytes(o, b, 2);
}

static void out_code_point(rt_doc_out* o, uint32_t cp)
{
	const bool big_endian = o->encoding == RT_ENC_UTF16BE || o->encoding == RT_ENC_UTF32BE;
	if (o->encoding == RT_ENC_UTF32LE || o->encoding == RT_ENC_UTF32BE)
	{
		const uint8_t b[4] = {(uint8_t)(cp >> (big_endian ? 24 : 0)), (uint8_t)(cp >> (big_endian ? 16 : 8)),
		                      (uint8_t)(cp >> (big_endian ? 8 : 16)), (uint8_t)(cp >> (big_endian ? 0 : 24))};
		out_bytes(o, b, 4);
		return;
	}
	if (cp >= 0x10000)
	{
		cp -= 0x10000;
		out_unit16(o, (uint16_t)(0xD800 + (cp >> 10)), big_endian);
		out_unit16(o, (uint16_t)(0xDC00 + (cp & 0x3FF)), big_endian);
		return;
	}
	out_unit16(o, (uint16_t)cp, big_endian);
}

// Text in UTF-8, written in the file's encoding.
static void out_text(rt_doc_out* o, const dd_string text)
{
	if (o->encoding == RT_ENC_UTF8)
	{
		out_bytes(o, text.p, text.len);
		return;
	}
	size_t at = 0;
	while (at < text.len && o->status == DD_OK) out_code_point(o, txt_utf8_pop(text, &at));
}

static void out_byte_order_mark(rt_doc_out* o)
{
	static const uint8_t utf8[] = {0xEF, 0xBB, 0xBF};
	static const uint8_t utf16le[] = {0xFF, 0xFE};
	static const uint8_t utf16be[] = {0xFE, 0xFF};
	static const uint8_t utf32le[] = {0xFF, 0xFE, 0x00, 0x00};
	static const uint8_t utf32be[] = {0x00, 0x00, 0xFE, 0xFF};
	switch (o->encoding)
	{
	case RT_ENC_UTF16LE: out_bytes(o, utf16le, sizeof utf16le); break;
	case RT_ENC_UTF16BE: out_bytes(o, utf16be, sizeof utf16be); break;
	case RT_ENC_UTF32LE: out_bytes(o, utf32le, sizeof utf32le); break;
	case RT_ENC_UTF32BE: out_bytes(o, utf32be, sizeof utf32be); break;
	case RT_ENC_UTF8:
	case RT_ENC_BINARY: out_bytes(o, utf8, sizeof utf8); break;
	}
}

// Writes the document into a new file at path, which must not exist. The lines go out one at a time through the chunk.
// The fingerprint of the file at path, read through one open that keeps writers out on Windows (POSIX has no such share
// mode), with the size and time the file had while it was held in *held. A read that comes out shorter or longer than the
// file's size answers DD_CHANGED: the fingerprint of a prefix is never given as the file's.
static dd_status held_fingerprint(const dd_string path, uint64_t* value, sys_file_info* held, dd_error* error)
{
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_READ | SYS_SHARE_DELETE;
	mode.sequential = true;
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_status status = sys_file_open(path, mode, &file, error);
	if (status != DD_OK) return status;
	uint64_t length = 0;
	status = sys_file_size(&file, &length, error);
	if (status == DD_OK && length > RT_DOCUMENT_LOAD_MAX)
		status = dd_fail(error, DD_LIMIT,
		                 dd_string_cstr("The target exceeds the document limit. Save to another name."));
	dd_arena scratch;
	dd_arena_init_growable(&scratch, rt_alloc(), RT_DOC_WRITE_CHUNK);
	const size_t want = (size_t)length;
	const dd_slice_u8 bytes = status == DD_OK ? dd_arena_bytes(&scratch, want + 1) : dd_slice_u8_make(NULL, 0);
	if (status == DD_OK && bytes.p == NULL)
		status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("Cannot verify the target file."));
	size_t got = 0;
	while (status == DD_OK && got < want)
	{
		size_t done = 0;
		status = sys_file_read_at(&file, got, dd_slice_u8_make(bytes.p + got, want - got), &done, error);
		if (status == DD_OK && done == 0) break;
		got += done;
	}
	size_t past = 0;
	if (status == DD_OK) status = sys_file_read_at(&file, want, dd_slice_u8_make(bytes.p + want, 1), &past, error);
	if (status == DD_OK && (got != want || past != 0))
		status = dd_fail(error, DD_CHANGED, dd_string_cstr("The target changed while it was read."));
	if (status == DD_OK) *value = fingerprint(ld_view_u8_make(bytes.p, got));
	if (status == DD_OK && held != NULL) status = sys_path_info(path, held, error);
	sys_file_close(&file);
	dd_arena_free(&scratch);
	return status;
}

dd_status rt_doc_disk_fingerprint(const dd_string path, uint64_t* value, dd_error* error)
{
	return held_fingerprint(path, value, NULL, error);
}

uint64_t rt_doc_saved_fingerprint(const rt_doc* doc)
{
	return doc->fingerprint;
}

static dd_status write_document(rt_doc* doc, const dd_string path, const uint64_t expected, dd_arena* scratch,
                                dd_error* error)
{
	const rt_line_ending effective = doc->line_ending == RT_EOL_AUTOMATIC || doc->line_ending == RT_EOL_BINARY
	                                     ? rt_default_line_ending()
	                                     : doc->line_ending;
	const dd_string eol = effective == RT_EOL_UNIX  ? dd_string_cstr("\n")
	                      : effective == RT_EOL_MAC ? dd_string_cstr("\r")
	                                                : dd_string_cstr("\r\n");
	dd_string folder = rt_path_parent(path);

	// A temporary name beside the target, unique by eight random bytes; a name taken is tried again.
	dd_string temp = ld_string_make(NULL, 0);
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_error se;
	memset(&se, 0, sizeof se);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_NEW;
	mode.share = SYS_SHARE_READ | SYS_SHARE_DELETE;
	mode.sequential = true;
	dd_status st = DD_EXISTS;
	for (int32_t attempt = 0; attempt < 8 && st == DD_EXISTS; ++attempt)
	{
		uint8_t random[8];
		st = sys_random_bytes(ld_slice_u8_make(random, sizeof random), &se);
		if (st != DD_OK) break;
		uint8_t name[32]; // ".rethinkify-" and 16 hex digits and ".tmp"
		size_t n = 0;
		const char* prefix = ".rethinkify-";
		for (; prefix[n] != 0; ++n) name[n] = (uint8_t)prefix[n];
		static const char digits[] = "0123456789abcdef";
		for (size_t i = 0; i < sizeof random; ++i)
		{
			name[n++] = (uint8_t)digits[random[i] >> 4];
			name[n++] = (uint8_t)digits[random[i] & 15];
		}
		const char* suffix = ".tmp";
		for (size_t i = 0; suffix[i] != 0; ++i) name[n++] = (uint8_t)suffix[i];
		const dd_status joined = rt_path_join(scratch, folder, ld_string_make(name, n), &temp);
		if (joined != DD_OK)
		{
			set_error(error, joined, "The temporary file's name does not fit.");
			return joined;
		}
		st = sys_file_open(temp, mode, &file, &se);
	}
	if (st != DD_OK)
	{
		(void)dd_fail(error, se.status, dd_string_cstr(se.text));
		return st;
	}

	rt_doc_out o;
	memset(&o, 0, sizeof o);
	o.file = file;
	o.crc = TXT_NUMBER_CRC32C_INIT;
	o.encoding = doc->encoding;
	o.status = DD_OK;
	o.buf = dd_arena_alloc_uninit(scratch, RT_DOC_WRITE_CHUNK, 8);
	if (o.buf == NULL)
	{
		sys_file_close(&file);
		sys_path_delete(temp, &se);
		set_error(error, DD_NO_MEMORY, "The save's buffer does not fit in memory.");
		return DD_NO_MEMORY;
	}

	if (doc->has_bom) out_byte_order_mark(&o);
	const txt_buffer* buffer = doc->buffer;
	const size_t lines = txt_buffer_line_count(buffer);
	for (size_t i = 0; i < lines && o.status == DD_OK; ++i)
	{
		if (i > 0) out_text(&o, eol);
		out_text(&o, txt_buffer_line(buffer, i));
	}
	out_flush(&o);
	if (o.status == DD_OK)
	{
		const dd_status flushed = sys_file_flush(&file, &se);
		if (flushed != DD_OK) o.status = flushed;
	}
	sys_file_close(&file);

	if (o.status != DD_OK)
	{
		sys_path_delete(temp, &se);
		if (o.error.status != DD_OK) (void)dd_fail(error, o.error.status, dd_string_cstr(o.error.text));
		else set_error(error, o.status, "The file could not be written.");
		return o.status;
	}

	// Recheck after staging, including after an asynchronous overwrite prompt. Neither system replaces a file only if it is
	// unchanged, so the check is made as near the replace as it can be: the fingerprint is read with writers kept out
	// (on Windows), and the size and time it had then are compared again just before the replace. What remains is the
	// moment between that last look and the replace, and a write that changes neither the size nor the time the file
	// system keeps.
	if (expected == 0) st = sys_path_rename(temp, path, &se);
	else
	{
		uint64_t current = 0;
		sys_file_info held;
		memset(&held, 0, sizeof held);
		st = held_fingerprint(path, &current, &held, &se);
		if (st == DD_OK && current != expected)
			st = dd_fail(&se, DD_CHANGED, dd_string_cstr("The target changed during the save."));
		if (st == DD_OK)
		{
			sys_file_info now;
			st = sys_path_info(path, &now, &se);
			if (st == DD_OK && (now.size != held.size || now.modified != held.modified))
				st = dd_fail(&se, DD_CHANGED, dd_string_cstr("The target changed during the save."));
		}
		if (st == DD_OK) st = sys_path_replace(temp, path, &se);
	}
	if (st != DD_OK)
	{
		(void)dd_fail(error, se.status, dd_string_cstr(se.text));
		sys_path_delete(temp, &se);
		return st;
	}
	doc->fingerprint = ((o.at + 1) << 32) | (o.crc ^ UINT32_MAX);
	return DD_OK;
}

dd_status rt_doc_save(rt_doc* doc, const dd_string path, const uint64_t expected, dd_arena* scratch, dd_error* error)
{
	if (doc->disk_time == RT_DISK_TIME_PLACEHOLDER || txt_buffer_is_read_only(doc->buffer))
	{
		set_error(error, DD_ACCESS_DENIED, "The document is read-only, so it is not written back.");
		return DD_ACCESS_DENIED;
	}
	if (!rt_path_is_usable(path))
	{
		set_error(error, DD_INVALID_ARGUMENT, "The path is empty, longer than the program allows, or has a NUL.");
		return DD_INVALID_ARGUMENT;
	}
	const dd_arena_mark before = dd_arena_save(&doc->arena);
	const dd_string target = rt_path_compare(doc->path, path) == 0 ? doc->path : dd_arena_string(&doc->arena, path);
	if (target.p == NULL) return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("Cannot store the new file name."));
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = write_document(doc, path, expected, scratch, error);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		dd_arena_restore(&doc->arena, before);
		return status;
	}

	doc->path = target;
	txt_buffer_mark_saved(doc->buffer);
	doc->disk_time = 2;
	dd_error se;
	memset(&se, 0, sizeof se);
	sys_file_info info;
	if (sys_path_info(path, &info, &se) == DD_OK) doc->disk_time = disk_time_of(info.modified);
	return DD_OK;
}
