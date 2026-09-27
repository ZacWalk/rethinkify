// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rt_search.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_disk.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_index.h"
#include "rt_path.h"
#include "rt_refs.h"
#include "rt_rindex.h"
#include "rt_sort.h"
#include "rt_workspace.h"

#include "rt_ui.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/compare.h"

#include <stdlib.h>
#include <string.h>

#define RT_SEARCH_CHUNK (64 * 1024)
#define RT_SEARCH_BATCH 16u      // the files one task of the pool scans
#define RT_SEARCH_ROUND_MAX 256u // the most batches scanned before their hits are joined
#define RT_SEARCH_NONE SIZE_MAX
#define RT_SEARCH_NO_FILE UINT32_MAX // the file index of a scan before its first hit
#define RT_SEARCH_CONTEXT_MAX 400u   // a line's text shown: the window round a match, as app.cpp keeps it
#define RT_SEARCH_BINARY_SNIFF (64u * 1024u)
#define RT_SEARCH_INPUT_MAGIC UINT32_C(0x4E495352)  /* RSIN: a search's snapshot */
#define RT_SEARCH_ANSWER_MAGIC UINT32_C(0x41525352) /* RSRA: a search's answer */

static uint64_t now_ms(void)
{
	return sys_monotonic_ns() / 1000000u;
}

// ---- Snapshot input --------------------------------------------------------------------------------------------------

// A file the scan reads: its path, and for an open document the buffer it had when the search started. The layout copies
// the buffer's lines into the snapshot on the UI thread, so the worker never reads a document.
typedef struct search_draft_input
{
	dd_string path;
	txt_buffer* buffer;
	bool has_lines;
	uint32_t index_file;
	uint32_t rank;
	uint32_t order;
} search_draft_input;

typedef struct search_input_draft
{
	dd_string text;
	rt_search_mode mode;
	const search_draft_input* entries;
	size_t count;
} search_input_draft;

typedef struct search_input_record
{
	dd_ref path;
	uint32_t has_lines;
	uint32_t line_count;
	dd_span lines; // a dd_ref per line, when has_lines
	uint32_t index_file;
	uint32_t rank;
} search_input_record;

typedef struct search_input_block
{
	dd_block block;
	uint32_t count;
	uint32_t mode;
	dd_ref text;
	dd_span records;
} search_input_block;

static void layout_input(dd_packer* p, const void* draft)
{
	const search_input_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(search_input_block), _Alignof(search_input_block));
	const dd_ref text = dd_pack_string(p, d->text);
	const dd_span recs = dd_pack_array(p, d->count, sizeof(search_input_record), _Alignof(search_input_record));
	search_input_block* hdr = dd_packer_at(p, head);
	search_input_record* out = dd_packer_records(p, recs);
	if (hdr != NULL)
	{
		hdr->count = (uint32_t)d->count;
		hdr->mode = (uint32_t)d->mode;
		hdr->text = text;
		hdr->records = recs;
	}
	for (size_t i = 0; i < d->count; ++i)
	{
		const search_draft_input* e = &d->entries[i];
		search_input_record rec;
		memset(&rec, 0, sizeof rec);
		rec.path = dd_pack_string(p, e->path);
		rec.index_file = e->index_file;
		rec.rank = e->rank;
		if (e->has_lines)
		{
			const size_t n = txt_buffer_line_count(e->buffer);
			rec.has_lines = 1;
			rec.line_count = (uint32_t)n;
			rec.lines = dd_pack_array(p, n, sizeof(dd_ref), _Alignof(dd_ref));
			dd_ref* refs = dd_packer_records(p, rec.lines);
			for (size_t j = 0; j < n; ++j)
			{
				const dd_ref line = dd_pack_string(p, txt_buffer_line(e->buffer, j));
				if (refs != NULL) refs[j] = line;
			}
		}
		if (out != NULL) out[i] = rec;
	}
}

// ---- The scan --------------------------------------------------------------------------------------------------------------

// The binary extensions app.cpp's is_binary_extension skips, by name, in any case.
static bool is_binary_extension(const dd_string path)
{
	static const char* const extensions[] = {".exe", ".dll", ".obj",  ".lib",    ".pdb",  ".ilk",   ".pch",
	                                         ".o",   ".a",   ".so",   ".png",    ".jpg",  ".jpeg",  ".gif",
	                                         ".bmp", ".ico", ".zip",  ".7z",     ".rar",  ".tar",   ".gz",
	                                         ".pdf", ".doc", ".docx", ".xls",    ".xlsx", ".mp3",   ".mp4",
	                                         ".avi", ".mov", ".wav",  ".ttf",    ".otf",  ".woff",  ".woff2",
	                                         ".bin", ".dat", ".db",   ".sqlite", ".res",  ".recipe"};
	const dd_string ext = rt_path_extension(path);
	for (size_t i = 0; i < sizeof extensions / sizeof extensions[0]; ++i)
		if (txt_icmp(ext, dd_string_cstr(extensions[i])) == 0) return true;
	return false;
}

// app.cpp's is_binary_data over the bytes it sniffs: a NUL, or a control byte other than BEL, unless a byte order mark or the
// alternating-NUL pattern of UTF-16 says the text is UTF-16 or UTF-8.
static bool is_binary_bytes(const uint8_t* buf, const size_t len)
{
	if (len == 0) return false;
	if (len >= 2 && ((buf[0] == 0xFF && buf[1] == 0xFE) || (buf[0] == 0xFE && buf[1] == 0xFF))) return false;
	if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) return false;
	if (len >= 4)
	{
		if (buf[0] != 0 && buf[1] == 0 && buf[2] != 0 && buf[3] == 0) return false;
		if (buf[0] == 0 && buf[1] != 0 && buf[2] == 0 && buf[3] != 0) return false;
	}
	for (size_t i = 0; i < len; ++i)
	{
		const uint8_t c = buf[i];
		if (c == 0) return true;
		if (c < 8 && c != 7) return true;
	}
	return false;
}

static bool is_word_byte(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

static uint8_t lower_byte(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

static uint8_t upper_byte(const uint8_t c)
{
	return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c;
}

// A text to find. The search looks for its byte that is rarest in source text and compares the rest only there.
typedef struct search_needle
{
	dd_string text;
	size_t rare;
	uint8_t lower; // the rare byte in both cases; the same byte when case counts or it has none
	uint8_t upper;
	bool exact;
} search_needle;

static search_needle make_needle(const dd_string text, const bool exact)
{
	static const char common[] = " etaonisrlcdupmhgf_ybvwk().,;*-/=\"0x1:>2{}<&3\t"; // most common first
	search_needle n = {.text = text, .exact = exact};
	size_t best = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const char* at = text.p[i] != 0 ? strchr(common, (char)lower_byte(text.p[i])) : NULL;
		const size_t rarity = at != NULL ? (size_t)(at - common) + 1 : sizeof common;
		if (rarity <= best) continue;
		best = rarity;
		n.rare = i;
	}
	if (text.len != 0)
	{
		n.lower = exact ? text.p[n.rare] : lower_byte(text.p[n.rare]);
		n.upper = exact ? n.lower : upper_byte(n.lower);
	}
	return n;
}

static bool needle_at(const search_needle* n, const uint8_t* p)
{
	if (n->exact) return memcmp(p, n->text.p, n->text.len) == 0;
	for (size_t i = 0; i < n->text.len; ++i)
		if (lower_byte(p[i]) != lower_byte(n->text.p[i])) return false;
	return true;
}

// The byte offset of the needle in text from start on, or none. ASCII letters match in either case unless it is exact.
static size_t find_from(const dd_string text, const size_t start, const search_needle* n)
{
	if (n->text.len == 0 || start > text.len || n->text.len > text.len - start) return RT_SEARCH_NONE;
	const uint8_t* const end = text.p + text.len - n->text.len + n->rare + 1; // past the rare byte's last place
	const uint8_t* at = text.p + start + n->rare;
	const uint8_t* lower = memchr(at, n->lower, (size_t)(end - at));
	const uint8_t* upper = n->upper != n->lower ? memchr(at, n->upper, (size_t)(end - at)) : NULL;
	while (lower != NULL || upper != NULL)
	{
		const bool first = upper == NULL || (lower != NULL && lower < upper);
		at = first ? lower : upper;
		if (needle_at(n, at - n->rare)) return (size_t)(at - n->rare - text.p);
		++at;
		const uint8_t* next = at < end ? memchr(at, first ? n->lower : n->upper, (size_t)(end - at)) : NULL;
		if (first) lower = next;
		else upper = next;
	}
	return RT_SEARCH_NONE;
}

typedef struct search_draft_hit
{
	uint32_t file;
	uint32_t line;
	uint32_t column;
	uint32_t length;
	dd_string text;
	dd_string detail;
} search_draft_hit;

typedef struct search_worker
{
	dd_arena* arena;      // the hits, their texts and the paths of their files
	search_needle needle; // the query
	dd_string path;       // the file being scanned
	rt_search_mode mode;
	bool whole_word;
	search_draft_hit* hits;
	size_t hit_count;
	size_t hit_cap;
	dd_string* files; // the paths of the files with a hit, in scan order
	size_t file_count;
	size_t file_cap;
	uint32_t current; // the index in files of the file being scanned, or none before its first hit
	bool full;        // the cap is reached
	dd_status status;
} search_worker;

// The window of text a match shows: at most RT_SEARCH_CONTEXT_MAX bytes, from a quarter window before the match and moved
// to character boundaries (app.cpp's clip_result_context).
static dd_status clip_context(dd_arena* arena, const dd_string line, const size_t match, dd_string* out)
{
	if (line.len <= RT_SEARCH_CONTEXT_MAX)
	{
		*out = dd_arena_string(arena, line);
		return out->p != NULL || line.len == 0 ? DD_OK : DD_NO_MEMORY;
	}
	size_t start = match >= RT_SEARCH_CONTEXT_MAX / 4 ? match - RT_SEARCH_CONTEXT_MAX / 4 : 0;
	while (start > 0 && (line.p[start] & 0xC0) == 0x80) --start;
	size_t end = start + RT_SEARCH_CONTEXT_MAX < line.len ? start + RT_SEARCH_CONTEXT_MAX : line.len;
	while (end < line.len && (line.p[end] & 0xC0) == 0x80) ++end;
	*out = dd_arena_string(arena, dd_string_make(line.p + start, end - start));
	return out->p != NULL ? DD_OK : DD_NO_MEMORY;
}

static void add_hit(search_worker* wk, const uint32_t line, const uint32_t column, const uint32_t length,
                    const dd_string text, const dd_string detail)
{
	if (wk->current == RT_SEARCH_NO_FILE)
	{
		if (wk->file_count == wk->file_cap)
		{
			const size_t next = wk->file_cap == 0 ? 64 : wk->file_cap * 2;
			dd_string* grown = dd_arena_array(wk->arena, next, sizeof *grown, _Alignof(dd_string));
			if (grown == NULL)
			{
				wk->status = DD_NO_MEMORY;
				return;
			}
			if (wk->file_count != 0) memcpy(grown, wk->files, wk->file_count * sizeof *grown);
			wk->files = grown;
			wk->file_cap = next;
		}
		wk->files[wk->file_count] = wk->path;
		wk->current = (uint32_t)wk->file_count;
		++wk->file_count;
	}
	if (wk->hit_count == wk->hit_cap)
	{
		const size_t next = wk->hit_cap == 0 ? 256 : wk->hit_cap * 2;
		search_draft_hit* grown = dd_arena_array(wk->arena, next, sizeof *grown, _Alignof(search_draft_hit));
		if (grown == NULL)
		{
			wk->status = DD_NO_MEMORY;
			return;
		}
		if (wk->hit_count != 0) memcpy(grown, wk->hits, wk->hit_count * sizeof *grown);
		wk->hits = grown;
		wk->hit_cap = next;
	}
	wk->hits[wk->hit_count] = (search_draft_hit){wk->current, line, column, length, text, detail};
	++wk->hit_count;
	if (wk->hit_count == RT_SEARCH_RESULTS_MAX) wk->full = true;
}

static bool word_bounded(const dd_string line, const size_t pos, const dd_string pattern)
{
	if (pattern.len == 0) return false;
	if (is_word_byte(pattern.p[0]) && pos > 0 && is_word_byte(line.p[pos - 1])) return false;
	if (is_word_byte(pattern.p[pattern.len - 1]) && pos + pattern.len < line.len &&
	    is_word_byte(line.p[pos + pattern.len]))
		return false;
	return true;
}

// Trim and clip only the preview. Navigation needs the byte offset in the original line.
static void line_matches(search_worker* wk, const dd_string line, const uint32_t line_number)
{
	if (line.len == 0) return;
	size_t trim = 0;
	while (trim < line.len && (line.p[trim] == ' ' || line.p[trim] == '\t')) ++trim;
	const dd_string trimmed = dd_string_make(line.p + trim, line.len - trim);
	const size_t length = wk->needle.text.len;
	size_t pos = find_from(line, 0, &wk->needle);
	while (pos != RT_SEARCH_NONE && !wk->full && wk->status == DD_OK)
	{
		size_t next = pos + 1;
		if (!wk->whole_word || word_bounded(line, pos, wk->needle.text))
		{
			dd_string shown;
			wk->status = clip_context(wk->arena, trimmed, pos >= trim ? pos - trim : 0, &shown);
			if (wk->status != DD_OK) return;
			add_hit(wk, line_number, (uint32_t)pos, (uint32_t)length, shown, (dd_string){0});
			next = pos + length;
		}
		pos = find_from(line, next, &wk->needle);
	}
}

// The lines of a file's bytes that hold a match, split at CR, LF or CRLF; a byte order mark is not text (app.cpp's
// iterate_file_lines). The match is looked for first, over all the bytes, so a file without one is never split.
static void scan_bytes(search_worker* wk, const uint8_t* data, const size_t len)
{
	const dd_string text = dd_string_make(data, len);
	size_t line_start = len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF ? 3 : 0;
	uint32_t line_number = 0;
	size_t match = find_from(text, line_start, &wk->needle);
	for (size_t i = line_start; match != RT_SEARCH_NONE && !wk->full && wk->status == DD_OK; ++i)
	{
		if (i < len && data[i] != '\r' && data[i] != '\n') continue;
		if (match < i)
		{
			line_matches(wk, dd_string_make(data + line_start, i - line_start), line_number);
			match = i < len ? find_from(text, i + 1, &wk->needle) : RT_SEARCH_NONE;
		}
		++line_number;
		if (i + 1 < len && data[i] == '\r' && data[i + 1] == '\n') ++i;
		line_start = i + 1;
	}
}

// The answer: its hits, and the paths of the files they are in.
typedef struct search_answer
{
	dd_block block;
	uint32_t hit_count;
	uint32_t file_count;
	uint32_t capped;
	uint32_t generation;
	dd_span hits;  // rt_search_hit records
	dd_span files; // a dd_ref per file
} search_answer;

typedef struct search_answer_draft
{
	const search_draft_hit* hits;
	size_t hit_count;
	const dd_string* files;
	size_t file_count;
	uint32_t capped;
	uint32_t generation;
} search_answer_draft;

static void layout_answer(dd_packer* p, const void* draft)
{
	const search_answer_draft* d = draft;
	const dd_ref head = dd_pack_space(p, sizeof(search_answer), _Alignof(search_answer));
	const dd_span hits = dd_pack_array(p, d->hit_count, sizeof(rt_search_hit), _Alignof(rt_search_hit));
	const dd_span files = dd_pack_array(p, d->file_count, sizeof(dd_ref), _Alignof(dd_ref));
	search_answer* hdr = dd_packer_at(p, head);
	rt_search_hit* out = dd_packer_records(p, hits);
	dd_ref* file_refs = dd_packer_records(p, files);
	if (hdr != NULL)
	{
		hdr->hit_count = (uint32_t)d->hit_count;
		hdr->file_count = (uint32_t)d->file_count;
		hdr->capped = d->capped;
		hdr->generation = d->generation;
		hdr->hits = hits;
		hdr->files = files;
	}
	for (size_t i = 0; i < d->hit_count; ++i)
	{
		const search_draft_hit* h = &d->hits[i];
		rt_search_hit rec;
		rec.file = h->file;
		rec.line = h->line;
		rec.column = h->column;
		rec.length = h->length;
		rec.text = dd_pack_string(p, h->text);
		rec.detail = dd_pack_string(p, h->detail);
		if (out != NULL) out[i] = rec;
	}
	for (size_t i = 0; i < d->file_count; ++i)
	{
		const dd_ref ref = dd_pack_string(p, d->files[i]);
		if (file_refs != NULL) file_refs[i] = ref;
	}
}

static dd_string join_snapshot_lines(const dd_block* block, const dd_span lines, dd_arena* scratch)
{
	size_t n = 0;
	const dd_ref* refs = dd_block_array(block, lines, sizeof(dd_ref), _Alignof(dd_ref), &n);
	size_t total = n > 1 ? n - 1 : 0;
	for (size_t i = 0; i < n; ++i) total += dd_block_string(block, refs[i]).len;
	// An empty document is an empty text, not null: the find reads it as open rather than from disk
	uint8_t* out = dd_arena_alloc_uninit(scratch, total == 0 ? 1 : total, 1);
	if (out == NULL) return (dd_string){0};
	size_t at = 0;
	for (size_t i = 0; i < n; ++i)
	{
		if (i != 0) out[at++] = '\n';
		const dd_string line = dd_block_string(block, refs[i]);
		if (line.len != 0)
		{
			memcpy(out + at, line.p, line.len);
			at += line.len;
		}
	}
	return ld_string_make(out, total);
}

static void scan_refs(search_worker* wk, const search_input_block* block, const search_input_record* rec,
                      const dd_block* index_block, dd_arena* scratch)
{
	rt_refs_input in = {0};
	in.file = rec->index_file;
	in.path = wk->path;
	in.rank = rec->rank;
	in.has_text = rec->has_lines;
	if (rec->has_lines) in.open_text = join_snapshot_lines(&block->block, rec->lines, scratch);
	rt_refs_result res = {0};
	const dd_status status = rt_refs_find_in(wk->needle.text, index_block, NULL, (rt_refs_input_view){&in, 1}, scratch,
	                                         &res);
	if (status != DD_OK)
	{
		wk->status = status;
		return;
	}
	for (size_t i = 0; i < res.len && !wk->full && wk->status == DD_OK; ++i)
	{
		const dd_string text = dd_arena_string(wk->arena, res.p[i].line_text);
		const dd_string detail = res.p[i].enclosing.len != 0 ? dd_arena_string(wk->arena, res.p[i].enclosing)
		                                                     : (dd_string){0};
		if ((res.p[i].line_text.len != 0 && text.p == NULL) || (res.p[i].enclosing.len != 0 && detail.p == NULL))
		{
			wk->status = DD_NO_MEMORY;
			return;
		}
		add_hit(wk, res.p[i].line, res.p[i].column, res.p[i].length, text, detail);
	}
}

// A search's run over its snapshot: rounds of batches of files, which the pool's participants scan side by side. A batch
// keeps its own hits, and the batches of a round are joined in file order, so the answer does not depend on the timing.
typedef struct search_run
{
	const search_input_block* block;
	const dd_block* index_block;
	const search_input_record* records;
	size_t count;
	size_t first;                                // the first file of the round
	uint32_t generation;                         // the search's ticket
	search_worker* batches;                      // RT_SEARCH_ROUND_MAX of them
	dd_arena* arenas;                            // one per batch: its hits
	dd_arena scratch[SYS_POOL_MAX_PARTICIPANTS]; // one per participant: the file it reads
} search_run;

// Whether the answer is wanted no more: a newer search was started, the query changed or was cleared, or the
// application is closing.
static bool search_is_stale(const search_run* run)
{
	const rt_app* app = rt_state();
	return sys_atomic_load_u32(&app->search.generation) != run->generation || sys_cancel_requested(&app->jobs.stopping);
}

static void scan_file(const search_run* run, search_worker* wk, const search_input_record* rec, dd_arena* scratch)
{
	const dd_block* block = &run->block->block;
	wk->path = dd_block_string(block, rec->path);
	wk->current = RT_SEARCH_NO_FILE;
	if (is_binary_extension(wk->path)) return;
	if (wk->mode == RT_SEARCH_REFS && rt_code_language_of(wk->path) != RT_LANG_NONE)
	{
		scan_refs(wk, run->block, rec, run->index_block, scratch);
		return;
	}
	if (rec->has_lines)
	{
		size_t n = 0;
		const dd_ref* refs = dd_block_array(block, rec->lines, sizeof(dd_ref), _Alignof(dd_ref), &n);
		for (size_t j = 0; j < n && !wk->full && wk->status == DD_OK; ++j)
			line_matches(wk, dd_block_string(block, refs[j]), (uint32_t)j);
		return;
	}
	dd_view_u8 bytes = dd_view_u8_make(NULL, 0);
	bool too_large = false;
	if (rt_disk_read_file(wk->path, RT_SEARCH_FILE_MAX, scratch, &bytes, &too_large) != DD_OK || too_large ||
	    bytes.len == 0)
		return;
	const size_t sniff = bytes.len < RT_SEARCH_BINARY_SNIFF ? bytes.len : RT_SEARCH_BINARY_SNIFF;
	if (is_binary_bytes(bytes.p, sniff)) return;
	dd_view_u8 text;
	const dd_status decoded = rt_doc_text_utf8(bytes, scratch, &text);
	if (decoded == DD_NO_MEMORY) wk->status = decoded;
	if (decoded == DD_OK) scan_bytes(wk, text.p, text.len);
}

static void scan_batch(void* ctx, const size_t index, const uint32_t participant)
{
	search_run* run = ctx;
	search_worker* wk = &run->batches[index];
	dd_arena* scratch = &run->scratch[participant];
	const size_t first = run->first + index * RT_SEARCH_BATCH;
	const size_t end = first + RT_SEARCH_BATCH < run->count ? first + RT_SEARCH_BATCH : run->count;
	for (size_t i = first; i < end && !wk->full && wk->status == DD_OK && !search_is_stale(run); ++i)
	{
		const dd_arena_mark mark = dd_arena_save(scratch);
		scan_file(run, wk, &run->records[i], scratch);
		dd_arena_restore(scratch, mark);
	}
}

// Adds a batch's hits to the answer's, up to the cap.
static void join_batch(search_worker* all, const search_worker* batch)
{
	if (all->status == DD_OK) all->status = batch->status;
	uint32_t file = RT_SEARCH_NO_FILE;
	for (size_t i = 0; i < batch->hit_count && !all->full && all->status == DD_OK; ++i)
	{
		const search_draft_hit* hit = &batch->hits[i];
		if (hit->file != file)
		{
			file = hit->file;
			all->path = batch->files[file];
			all->current = RT_SEARCH_NO_FILE;
		}
		const dd_string text = dd_arena_string(all->arena, hit->text);
		const dd_string detail = dd_arena_string(all->arena, hit->detail);
		if ((hit->text.len != 0 && text.p == NULL) || (hit->detail.len != 0 && detail.p == NULL))
		{
			all->status = DD_NO_MEMORY;
			return;
		}
		add_hit(all, hit->line, hit->column, hit->length, text, detail);
	}
}

// RT_JOB_SEARCH: scans the snapshot's files, stops at the cap, and delivers the answer, or null once it is stale. The
// workers read files from disk and never a document: an open document is scanned from the lines its snapshot holds.
static void search_work(void* ctx, const rt_ticket ticket)
{
	const rt_search_job* job = ctx;
	sys_pool* pool = &rt_state()->jobs.pool;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_SEARCH_CHUNK);
	search_run run = {.block = (const search_input_block*)job->input->block,
	                  .index_block = job->index != NULL ? job->index->block : NULL,
	                  .generation = ticket.generation};
	for (size_t i = 0; i < SYS_POOL_MAX_PARTICIPANTS; ++i)
		dd_arena_init_growable(&run.scratch[i], rt_alloc(), RT_SEARCH_CHUNK);
	run.records = dd_block_array(&run.block->block, run.block->records, sizeof *run.records,
	                             _Alignof(search_input_record), &run.count);
	run.batches = dd_arena_array(&arena, RT_SEARCH_ROUND_MAX, sizeof *run.batches, _Alignof(search_worker));
	run.arenas = dd_arena_array(&arena, RT_SEARCH_ROUND_MAX, sizeof *run.arenas, _Alignof(dd_arena));

	const rt_search_mode mode = (rt_search_mode)run.block->mode;
	const search_worker fresh = {
		.arena = &arena,
		.needle = make_needle(dd_block_string(&run.block->block, run.block->text), mode == RT_SEARCH_REFS),
		.mode = mode,
		.whole_word = mode != RT_SEARCH_TEXT,
		.current = RT_SEARCH_NO_FILE,
		.status = DD_OK,
	};
	search_worker all = fresh;
	if (run.batches == NULL || run.arenas == NULL) all.status = DD_NO_MEMORY;

	// The rounds grow, so a query that matches everywhere reaches the cap having scanned little
	size_t round = sys_pool_participants(pool);
	while (run.first < run.count && !all.full && all.status == DD_OK && !search_is_stale(&run))
	{
		const size_t left = (run.count - run.first + RT_SEARCH_BATCH - 1) / RT_SEARCH_BATCH;
		const size_t batches = round < left ? round : left;
		for (size_t i = 0; i < batches; ++i)
		{
			dd_arena_init_growable(&run.arenas[i], rt_alloc(), RT_SEARCH_CHUNK);
			run.batches[i] = fresh;
			run.batches[i].arena = &run.arenas[i];
		}
		sys_pool_run(pool, scan_batch, &run, batches);
		for (size_t i = 0; i < batches; ++i)
		{
			join_batch(&all, &run.batches[i]);
			dd_arena_free(&run.arenas[i]);
		}
		run.first += batches * RT_SEARCH_BATCH;
		round = round * 2 < RT_SEARCH_ROUND_MAX ? round * 2 : RT_SEARCH_ROUND_MAX;
	}

	const dd_block* answer = NULL;
	if (all.status == DD_OK && !search_is_stale(&run))
	{
		const search_answer_draft d = {all.hits,       all.hit_count,      all.files,
		                               all.file_count, all.full ? 1u : 0u, ticket.generation};
		answer = rt_pack(layout_answer, &d, RT_SEARCH_ANSWER_MAGIC, 1u);
	}
	for (size_t i = 0; i < SYS_POOL_MAX_PARTICIPANTS; ++i) dd_arena_free(&run.scratch[i]);
	dd_arena_free(&arena);
	rt_job_deliver(&rt_state()->jobs, ticket, answer);
}

// ---- Starting a search -------------------------------------------------------------------------------------------------------

// The query and texts arena is made on first use: a zeroed arena has no storage to give.
static void ensure_text(rt_search_state* ss)
{
	if (ss->text_ready) return;
	dd_arena_init_growable(&ss->text, rt_alloc(), 0);
	ss->text_ready = true;
}

// Copies text into arena: an empty text stays empty.
static dd_status copy_text(dd_arena* arena, const dd_string text, dd_string* out)
{
	if (text.len == 0)
	{
		*out = dd_string_make(NULL, 0);
		return DD_OK;
	}
	*out = dd_arena_string(arena, text);
	return out->p != NULL ? DD_OK : DD_NO_MEMORY;
}

// Copies text into the query and texts arena. Once the arena has taken a second chunk it is made again: the texts in use
// (the query, the searched and started texts, and text, which may be one of them) move to a new arena and the old one is
// freed, so a box typed in all day holds only the texts in use.
static dd_status keep_text(rt_search_state* ss, const dd_string text, dd_string* out)
{
	ensure_text(ss);
	if (ss->text.chunks != NULL && ss->text.chunks->prev != NULL)
	{
		dd_arena fresh;
		dd_arena_init_growable(&fresh, rt_alloc(), 0);
		dd_string query;
		dd_string searched;
		dd_string started;
		dd_string copy;
		if (copy_text(&fresh, ss->query, &query) == DD_OK && copy_text(&fresh, ss->searched, &searched) == DD_OK &&
		    copy_text(&fresh, ss->started, &started) == DD_OK && copy_text(&fresh, text, &copy) == DD_OK)
		{
			dd_arena_free(&ss->text);
			ss->text = fresh;
			ss->query = query;
			ss->searched = searched;
			ss->started = started;
			*out = copy;
			return DD_OK;
		}
		dd_arena_free(&fresh);
	}
	return copy_text(&ss->text, text, out);
}

static int compare_keys(const void* a, const void* b)
{
	const uint64_t l = *(const uint64_t*)a;
	const uint64_t r = *(const uint64_t*)b;
	return l < r ? -1 : l > r ? 1 : 0;
}

// The keys of the files the shown results hit, sorted: a narrowed search reads only those.
static dd_status previous_keys(dd_arena* arena, const rt_search_state* ss, uint64_t** keys, size_t* count)
{
	*keys = NULL;
	*count = 0;
	if (ss->hits == NULL) return DD_OK;
	const search_answer* answer = (const search_answer*)ss->hits;
	size_t n = 0;
	const dd_ref* refs = dd_block_array(ss->hits, answer->files, sizeof(dd_ref), _Alignof(dd_ref), &n);
	if (n == 0) return DD_OK;
	uint64_t* arr = dd_arena_array(arena, n, sizeof *arr, _Alignof(uint64_t));
	if (arr == NULL) return DD_NO_MEMORY;
	for (size_t i = 0; i < n; ++i) arr[i] = rt_path_key(dd_block_string(ss->hits, refs[i]));
	qsort(arr, n, sizeof *arr, compare_keys);
	*keys = arr;
	*count = n;
	return DD_OK;
}

// The buffer of the open document at path, which the snapshot copies; null when none is open there.
static txt_buffer* open_buffer_of(const dd_string path)
{
	rt_app* app = rt_state();
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = app->docs.slot[i];
		if (doc != NULL && rt_path_compare(rt_doc_path(doc), path) == 0) return rt_doc_buffer(doc);
	}
	return NULL;
}

// The open documents as a search reads them now.
static void open_texts(rt_search_texts* out)
{
	memset(out, 0, sizeof *out);
	rt_app* app = rt_state();
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		rt_doc* doc = app->docs.slot[i];
		if (doc == NULL) continue;
		out->open[i] = true;
		out->keys[i] = rt_path_key(rt_doc_path(doc));
		out->revisions[i] = txt_buffer_revision(rt_doc_buffer(doc));
	}
}

static bool same_texts(const rt_search_texts* a, const rt_search_texts* b)
{
	for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
	{
		if (a->open[i] != b->open[i] || a->keys[i] != b->keys[i] || a->revisions[i] != b->revisions[i]) return false;
	}
	return true;
}

static int32_t compare_ranked_inputs(const void* a, const void* b)
{
	const search_draft_input* x = a;
	const search_draft_input* y = b;
	if (x->rank != y->rank) return x->rank < y->rank ? -1 : 1;
	if (x->order != y->order) return x->order < y->order ? -1 : 1;
	return 0;
}

static bool u32_sorted_has(const rt_u32_view sorted, const uint32_t id)
{
	size_t lo = 0;
	size_t hi = sorted.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (sorted.p[mid] < id) lo = mid + 1;
		else hi = mid;
	}
	return lo < sorted.len && sorted.p[lo] == id;
}

static uint32_t ref_rank_of(const dd_string active_path, const rt_language active_lang, const dd_string active_repo,
                            const dd_string path)
{
	if (active_path.len != 0 && rt_path_compare(path, active_path) == 0) return 0;
	const bool same_lang = active_lang != RT_LANG_NONE && rt_code_language_of(path) == active_lang;
	const bool same_repo = active_repo.len != 0 && rt_path_contains(active_repo, path);
	if (same_lang && same_repo) return 1;
	return (same_lang || same_repo) ? 2 : 3;
}

// Starts the search of the query over the workspace's files: a snapshot of each file (an open document's lines as they are),
// then RT_JOB_SEARCH. A query that extends the shown one narrows to the files it hit only in Text mode when the answer was
// not capped and the content is unchanged. A refused search changes nothing: the caller keeps the query to try again.
static dd_status start_search(void)
{
	rt_app* app = rt_state();
	rt_search_state* ss = &app->search;
	const dd_string query = ss->query;
	const rt_search_mode mode = ss->mode;
	if (query.len == 0) return DD_OK;
	const size_t slot_index = ss->started_count % RT_JOB_QUEUE_MAX;
	rt_input* slot = &ss->inputs[slot_index];
	// The search started RT_JOB_QUEUE_MAX searches ago still holds the slot until its take: this one is refused before any work
	if (!rt_input_is_free(slot)) return DD_LIMIT;

	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), RT_SEARCH_CHUNK);
	dd_status status = DD_OK;
	rt_search_texts texts;
	open_texts(&texts);
	const bool narrow = mode == RT_SEARCH_TEXT && ss->searched_mode == RT_SEARCH_TEXT && !ss->capped &&
	                    ss->searched.len != 0 && ss->searched_content == ss->content_generation &&
	                    same_texts(&ss->searched_texts, &texts) && query.len > ss->searched.len &&
	                    memcmp(query.p, ss->searched.p, ss->searched.len) == 0;
	uint64_t* keys = NULL;
	size_t key_count = 0;
	if (narrow) status = previous_keys(&arena, ss, &keys, &key_count);

	const dd_block* index_block = mode == RT_SEARCH_REFS && app->index.input != NULL ? app->index.input->block : NULL;
	const rt_input* reverse = mode == RT_SEARCH_REFS ? rt_rindex_input() : NULL;
	const dd_block* rindex_block = reverse != NULL ? reverse->block : NULL;
	rt_u32_view postings = {0};
	const bool pruned = rindex_block != NULL && query.len >= 2;
	if (pruned && status == DD_OK) status = rt_rindex_files_with_in(rindex_block, query, &arena, &postings);
	const size_t reverse_files = pruned ? rt_rindex_file_count_in(rindex_block) : 0;

	const rt_doc* active = rt_docs_active(&app->docs);
	const dd_string active_path = active != NULL ? rt_doc_path(active) : (dd_string){0};
	const rt_language active_lang = active_path.len != 0 ? rt_code_language_of(active_path) : RT_LANG_NONE;
	dd_string active_repo = {0};
	if (mode == RT_SEARCH_REFS && active_path.len != 0)
	{
		rt_repo repo = {0};
		const uint32_t ri = rt_workspace_repo_index_of(active_path);
		if (ri != RT_WORKSPACE_NO_REPO && rt_workspace_repo_at(ri, &repo)) active_repo = repo.path;
	}

	const dd_block* listing = rt_workspace_files();
	size_t listed = 0;
	const rt_workspace_file* records = rt_workspace_files_in(listing, &listed);
	const size_t cap = listed + (mode == RT_SEARCH_REFS ? RT_RESIDENT_DOCUMENTS : 0u);
	search_draft_input* entries = NULL;
	if (cap != 0 && status == DD_OK)
	{
		entries = dd_arena_array(&arena, cap, sizeof *entries, _Alignof(search_draft_input));
		if (entries == NULL) status = DD_NO_MEMORY;
	}
	const dd_string root = app->workspace.root.len != 0 ? app->workspace.root : rt_flow_root();
	size_t n = 0;
	for (size_t i = 0; status == DD_OK && i < listed; ++i)
	{
		if ((records[i].flags & RT_WORKSPACE_ENTRY_FOLDER) != 0) continue;
		const dd_string rel = dd_block_string(listing, records[i].path);
		dd_string path = rel;
		if (root.len != 0 && !rt_path_is_absolute(rel))
		{
			if (rt_path_join(&arena, root, rel, &path) != DD_OK)
			{
				status = DD_NO_MEMORY;
				break;
			}
		}
		if (narrow)
		{
			const uint64_t key = rt_path_key(path);
			if (bsearch(&key, keys, key_count, sizeof key, compare_keys) == NULL) continue;
		}
		txt_buffer* buf = open_buffer_of(path);
		uint32_t index_file = RT_REFS_NO_FILE;
		if (mode == RT_SEARCH_REFS)
		{
			if (rt_code_language_of(path) == RT_LANG_NONE) continue;
			if (index_block != NULL)
			{
				uint32_t found_file = 0;
				if (rt_index_find_file_in(index_block, path, &found_file)) index_file = found_file;
			}
			if (pruned && buf == NULL && index_file < reverse_files && !u32_sorted_has(postings, index_file)) continue;
		}
		search_draft_input e;
		e.path = path;
		e.buffer = buf;
		e.has_lines = buf != NULL;
		e.index_file = index_file;
		e.rank = mode == RT_SEARCH_REFS ? ref_rank_of(active_path, active_lang, active_repo, path) : 0u;
		e.order = (uint32_t)n;
		entries[n++] = e;
	}
	if (mode == RT_SEARCH_REFS && status == DD_OK)
	{
		// Include open source documents outside the workspace listing (e.g. external headers or tests without a listing).
		for (size_t i = 0; i < RT_RESIDENT_DOCUMENTS; ++i)
		{
			rt_doc* doc = app->docs.slot[i];
			if (doc == NULL || rt_doc_encoding(doc) == RT_ENC_BINARY || rt_doc_is_truncated(doc)) continue;
			const dd_string path = rt_doc_path(doc);
			if (path.len == 0 || rt_code_language_of(path) == RT_LANG_NONE) continue;
			bool seen = false;
			for (size_t j = 0; j < n && !seen; ++j) seen = rt_path_compare(entries[j].path, path) == 0;
			if (seen) continue;
			uint32_t index_file = RT_REFS_NO_FILE;
			if (index_block != NULL)
			{
				uint32_t found_file = 0;
				if (rt_index_find_file_in(index_block, path, &found_file)) index_file = found_file;
			}
			search_draft_input e;
			e.path = path;
			e.buffer = rt_doc_buffer(doc);
			e.has_lines = true;
			e.index_file = index_file;
			e.rank = ref_rank_of(active_path, active_lang, active_repo, path);
			e.order = (uint32_t)n;
			entries[n++] = e;
		}
		rt_sort(entries, n, sizeof *entries, compare_ranked_inputs);
	}

	const search_input_draft draft = {query, mode, entries, n};
	const dd_block* input = NULL;
	if (status == DD_OK)
	{
		input = rt_pack(layout_input, &draft, RT_SEARCH_INPUT_MAGIC, 1u);
		if (input == NULL) status = DD_NO_MEMORY;
	}
	dd_string started = dd_string_make(NULL, 0);
	if (status == DD_OK) status = keep_text(ss, query, &started);
	dd_arena_free(&arena);
	if (status != DD_OK)
	{
		rt_block_free(input);
		return status;
	}

	rt_input_init(slot, input);
	rt_input* retained_index = mode == RT_SEARCH_REFS ? app->index.input : NULL;
	if (retained_index != NULL) rt_input_retain(retained_index);
	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_SEARCH);
	ss->jobs[slot_index] = (rt_search_job){.input = slot, .index = retained_index, .generation = ticket.generation};
	sys_atomic_store_u32(&ss->generation, ticket.generation); // before the run, which stops once it differs
	status = rt_job_run_input(&app->jobs, ticket, slot, search_work, &ss->jobs[slot_index]);
	if (status != DD_OK)
	{
		if (retained_index != NULL) rt_input_release(retained_index);
		ss->jobs[slot_index] = (rt_search_job){0};
		rt_input_release(slot);
		return status;
	}
	++ss->started_count;
	ss->started = started;
	ss->started_mode = mode;
	ss->started_content = ss->content_generation;
	ss->started_texts = texts;
	return DD_OK;
}

// ---- The module's functions ---------------------------------------------------------------------------------------------------

static bool same_text(const dd_string a, const dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

static void schedule_search(void)
{
	rt_app* app = rt_state();
	rt_search_state* ss = &app->search;
	ss->pending = true;
	ss->due_ms = now_ms() + (uint64_t)RT_SEARCH_DEBOUNCE_MS;
	rt_ui_timer_arm(&app->shell.timer_search, RT_ACT_SHELL_TIMER_SEARCH, RT_SEARCH_TICK_MS);
}

static dd_status set_query(const dd_string text, const bool typed, const bool immediate)
{
	rt_app* app = rt_state();
	rt_search_state* ss = &app->search;
	if (!typed && !same_text(text, ss->query)) ss->query_version += 1;
	if (text.len == 0)
	{
		// Nothing is searched: an answer in flight is dropped by its generation, and the results shown are cleared
		ss->query = dd_string_make(NULL, 0);
		ss->pending = false;
		sys_atomic_add_u32(&ss->generation, 1);
		rt_block_free(ss->hits);
		ss->hits = NULL;
		ss->hit_count = 0;
		ss->capped = false;
		ss->searched = dd_string_make(NULL, 0);
		ss->searched_content = 0;
		rt_ui_timer_disarm(&app->shell.timer_search, RT_ACT_SHELL_TIMER_SEARCH);
		rt_flow_invalidate(RT_INVALID_LISTS);
		return DD_OK;
	}
	if (!same_text(text, ss->query))
	{
		const dd_status status = keep_text(ss, text, &ss->query);
		if (status != DD_OK) return status;
		sys_atomic_add_u32(&ss->generation, 1); // the search in flight stops: its answer would be dropped
	}
	if (immediate && app->flow.verifying == 0 && !rt_job_running(&app->jobs, RT_JOB_DISK) && start_search() == DD_OK)
	{
		ss->pending = false;
		rt_ui_timer_disarm(&app->shell.timer_search, RT_ACT_SHELL_TIMER_SEARCH);
		rt_flow_invalidate(RT_INVALID_LISTS);
		return DD_OK;
	}
	schedule_search();
	rt_flow_invalidate(RT_INVALID_LISTS);
	return DD_OK;
}

dd_status rt_search_request(const dd_string text)
{
	return set_query(text, false, false);
}

dd_status rt_search_run(const dd_string text, const rt_search_mode mode, const bool immediate)
{
	rt_search_state* ss = &rt_state()->search;
	ss->mode = mode;
	return set_query(text, false, immediate);
}

dd_status rt_search_typed(const dd_string text)
{
	return set_query(text, true, false);
}

rt_search_mode rt_search_get_mode(void)
{
	return rt_state()->search.mode;
}

dd_status rt_search_set_mode(const rt_search_mode mode)
{
	rt_search_state* ss = &rt_state()->search;
	if (ss->mode == mode) return DD_OK;
	ss->mode = mode;
	rt_flow_invalidate(RT_INVALID_LISTS);
	if (ss->query.len == 0) return DD_OK;
	return set_query(ss->query, true, true);
}

void rt_search_timer(void)
{
	rt_app* app = rt_state();
	rt_search_state* ss = &app->search;
	if (!ss->pending) return;
	// A refresh can finish its listing and its open-document reads in either order.
	if (app->flow.verifying != 0 || rt_job_running(&app->jobs, RT_JOB_DISK)) return;
	const uint64_t now = now_ms();
	if (now < ss->due_ms) return;
	if (start_search() != DD_OK)
	{
		// A refused search keeps its query: the timer tries again after the debounce
		ss->due_ms = now + (uint64_t)RT_SEARCH_DEBOUNCE_MS;
		return;
	}
	ss->pending = false;
	rt_ui_timer_disarm(&app->shell.timer_search, RT_ACT_SHELL_TIMER_SEARCH);
}

void rt_search_note_changed(void)
{
	rt_search_state* ss = &rt_state()->search;
	ss->content_generation += 1;
	// Opening a hit invalidates narrowing, but must not restart an already completed search and reset F3.
	if (ss->query.len != 0 && rt_job_running(&rt_state()->jobs, RT_JOB_SEARCH)) schedule_search();
}

void rt_search_job_done(const rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_search_state* ss = &app->search;
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		if (ss->jobs[i].generation != ticket.generation) continue;
		if (ss->jobs[i].index != NULL) rt_input_release(ss->jobs[i].index);
		ss->jobs[i] = (rt_search_job){0};
		break;
	}
	if (result == NULL) return;
	const search_answer* header = (const search_answer*)result;
	if (!rt_job_is_current(&app->jobs, ticket) || header->generation != ss->generation ||
	    ss->started_content != ss->content_generation || ss->started_mode != ss->mode ||
	    !same_text(ss->started, ss->query))
	{
		rt_block_free(result);
		return;
	}
	rt_search_texts current;
	open_texts(&current);
	if (!same_texts(&ss->started_texts, &current))
	{
		rt_block_free(result);
		schedule_search();
		return;
	}
	rt_block_free(ss->hits);
	ss->hits = result;
	ss->hit_count = header->hit_count;
	ss->capped = header->capped != 0;
	ss->selected = SIZE_MAX;
	// The results shown are for the text and mode the search started with, and the content it read
	ss->searched = ss->started;
	ss->searched_mode = ss->started_mode;
	ss->searched_content = ss->started_content;
	ss->searched_texts = ss->started_texts;
	rt_flow_invalidate(RT_INVALID_LISTS);
}

size_t rt_search_count(void)
{
	return rt_state()->search.hit_count;
}

bool rt_search_capped(void)
{
	return rt_state()->search.capped;
}

bool rt_search_at(const size_t index, rt_search_hit* out)
{
	const rt_search_state* ss = &rt_state()->search;
	if (ss->hits == NULL || index >= ss->hit_count) return false;
	const search_answer* header = (const search_answer*)ss->hits;
	size_t count = 0;
	const rt_search_hit* hits = dd_block_array(ss->hits, header->hits, sizeof *hits, _Alignof(rt_search_hit), &count);
	if (index >= count) return false;
	*out = hits[index];
	return true;
}

dd_string rt_search_hit_text(const rt_search_hit* hit)
{
	const dd_block* answer = rt_state()->search.hits;
	return answer != NULL ? dd_block_string(answer, hit->text) : dd_string_make(NULL, 0);
}

dd_string rt_search_file_path(const uint32_t file)
{
	const dd_block* answer = rt_state()->search.hits;
	if (answer == NULL) return dd_string_make(NULL, 0);
	const search_answer* header = (const search_answer*)answer;
	size_t count = 0;
	const dd_ref* files = dd_block_array(answer, header->files, sizeof(dd_ref), _Alignof(dd_ref), &count);
	return file < count ? dd_block_string(answer, files[file]) : dd_string_make(NULL, 0);
}

void rt_search_free(void)
{
	rt_search_state* ss = &rt_state()->search;
	for (size_t i = 0; i < RT_JOB_QUEUE_MAX; ++i)
	{
		if (ss->jobs[i].index != NULL) rt_input_release(ss->jobs[i].index);
		if (!rt_input_is_free(&ss->inputs[i])) rt_input_release(&ss->inputs[i]);
	}
	if (ss->text_ready) dd_arena_free(&ss->text);
	if (ss->rows_ready) dd_arena_free(&ss->rows);
	rt_block_free(ss->hits);
	memset(ss, 0, sizeof *ss);
}
