// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. References and the counterparts (cpp_refs.cpp and app.cpp's counterpart names). A use of a name is
// an identifier token of a C or C++ file that equals it, as the lexer reads the file, and carries the symbol its line
// is in.
#include "rt_refs.h"
#include "rt_sort.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_lex.h"
#include "rt_path.h"
#include "rt_rindex.h"
#include "rt_workspace.h"

#include "libdesktop/text/compare.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum
{
	RT_REFERENCES_MAX = 2000,   // the hits of one find, as cpp::max_reference_results
	RT_REFERENCES_WINDOW = 200, // a line's text shown: at most this many bytes around the name
	RT_REFERENCES_LEAD = 60,    // the window starts this many bytes before the name
	RT_REFERENCES_SCOPES = 32,  // the scopes a qualified name is built from, innermost first
	RT_REFERENCES_CHUNK = 64 * 1024,
	RT_REFS_NAME_MAX = 256, // the name at the caret a find copies
	// A find runs on the UI thread, so the files it reads from disk are bounded: at most this many, and once this many
	// bytes have been read it stops reading. A find that stops early reports limit_reached, as one that hits its cap.
	RT_REFERENCES_READ_FILES = 1000,
	RT_REFERENCES_READ_BYTES = 32 * 1024 * 1024,
};

static const uint32_t RT_REFS_OVERLAY_BIT = UINT32_C(0x80000000); // the overlay's ids carry this bit

// ---- Text rules: ASCII folding, as the C++ program's std::tolower does on its text ----------------------

static uint8_t lower_ascii(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
}

static bool equal_ci(dd_string a, dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (lower_ascii(a.p[i]) != lower_ascii(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

static bool starts_ci(dd_string s, dd_string prefix)
{
	return prefix.len <= s.len && equal_ci(ld_string_sub(s, 0, prefix.len), prefix);
}

static bool ends_ci(dd_string s, dd_string suffix)
{
	return suffix.len <= s.len && equal_ci(ld_string_sub(s, s.len - suffix.len, suffix.len), suffix);
}

static bool contains_ci(dd_string hay, dd_string needle)
{
	for (size_t i = 0; i + needle.len <= hay.len; ++i)
	{
		if (equal_ci(ld_string_sub(hay, i, needle.len), needle))
		{
			return true;
		}
	}
	return false;
}

static bool is_one_of_ci(dd_string text, const dd_string* list, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (equal_ci(text, list[i]))
		{
			return true;
		}
	}
	return false;
}

static size_t common_prefix_ci(dd_string a, dd_string b)
{
	const size_t limit = a.len < b.len ? a.len : b.len;
	size_t common = 0;
	while (common < limit && lower_ascii(a.p[common]) == lower_ascii(b.p[common]))
	{
		++common;
	}
	return common;
}

// The name before its last dot, or the whole name when it has none.
static dd_string stem_of(dd_string name)
{
	for (size_t i = name.len; i > 0; --i)
	{
		if (name.p[i - 1] == '.')
		{
			return ld_string_sub(name, 0, i - 1);
		}
	}
	return name;
}

static dd_string strip_test_affixes(dd_string stem)
{
	static const dd_string prefixes[] = {DD_STR("test_"), DD_STR("tests_")};
	static const dd_string suffixes[] = {DD_STR(".tests"), DD_STR(".test"), DD_STR(".spec"), DD_STR("_tests"),
	                                     DD_STR("_test"),  DD_STR("tests"), DD_STR("test")};
	for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i)
	{
		if (starts_ci(stem, prefixes[i]))
		{
			return ld_string_sub(stem, prefixes[i].len, stem.len - prefixes[i].len);
		}
	}
	for (size_t i = 0; i < sizeof suffixes / sizeof suffixes[0]; ++i)
	{
		if (stem.len > suffixes[i].len && ends_ci(stem, suffixes[i]))
		{
			return ld_string_sub(stem, 0, stem.len - suffixes[i].len);
		}
	}
	return stem;
}

static bool looks_like_test_stem(dd_string stem)
{
	return equal_ci(stem, dd_string_cstr("tests")) || equal_ci(stem, dd_string_cstr("test")) ||
	       starts_ci(stem, dd_string_cstr("test_")) || starts_ci(stem, dd_string_cstr("tests_")) ||
	       ends_ci(stem, dd_string_cstr("_test")) || ends_ci(stem, dd_string_cstr("_tests")) ||
	       ends_ci(stem, dd_string_cstr(".test")) || ends_ci(stem, dd_string_cstr(".tests")) ||
	       ends_ci(stem, dd_string_cstr(".spec")) || (stem.len > 5 && ends_ci(stem, dd_string_cstr("tests"))) ||
	       (stem.len > 4 && ends_ci(stem, dd_string_cstr("test")));
}

// ---- Symbols and lines ---------------------------------------------------------------------------------

// A file's symbols as the references read them: the block they are in, the file's own in line order, every symbol of
// the block for the scopes.
typedef struct rt_refs_symbols
{
	const dd_block* block;
	rt_symbol_view file;
	rt_symbol_view all;
} rt_refs_symbols;

static void refs_symbols_of(const rt_refs_input* input, const dd_block* index_block, rt_refs_symbols* out)
{
	*out = (rt_refs_symbols){0};
	const dd_block* block = index_block;
	uint32_t file = input->file;
	if (input->symbols != NULL)
	{
		block = input->symbols;
		file = input->symbols_file;
	}
	if (block == NULL || file == RT_REFS_NO_FILE)
	{
		return;
	}
	size_t count = 0;
	const rt_symbol* all = rt_index_symbols_in(block, &count);
	out->block = block;
	out->all = (rt_symbol_view){all, count};
	out->file = rt_index_in_file_in(block, file);
}

// The innermost symbol whose body holds line. Symbols are read in order, as find_enclosing reads the ranges of
// cpp_refs.cpp: the first one that starts after line ends the search, and on a tie of spans the later one wins.
static const rt_symbol* enclosing_of(rt_symbol_view symbols, uint32_t line)
{
	const rt_symbol* best = NULL;
	uint32_t best_span = UINT32_MAX;
	for (size_t i = 0; i < symbols.len; ++i)
	{
		const rt_symbol* s = &symbols.p[i];
		if (s->end_line <= s->line || s->kind == RT_SYM_NAMESPACE)
		{
			continue;
		}
		if (s->line > line)
		{
			break;
		}
		if (line <= s->end_line)
		{
			const uint32_t span = s->end_line - s->line;
			if (span <= best_span)
			{
				best_span = span;
				best = s;
			}
		}
	}
	return best;
}

// The qualified name of a symbol, as cpp::index::qualified_name gives it: its scope's text, which the index holds qualified, and its
// name, joined by "::", in arena.
static dd_status qualified_name_of(const rt_refs_symbols* symbols, const rt_symbol* symbol, dd_arena* arena,
                                   dd_string* out)
{
	const dd_string name = rt_index_name_in(symbols->block, symbol->name & ~RT_REFS_OVERLAY_BIT);
	const dd_string scope = rt_index_name_in(symbols->block, symbol->scope & ~RT_REFS_OVERLAY_BIT);
	if (scope.len == 0)
	{
		// The name is copied: the result outlives the block the names were read from.
		uint8_t* copy = dd_arena_alloc_uninit(arena, name.len + 1, 1);
		if (copy == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (name.len != 0)
		{
			memcpy(copy, name.p, name.len);
		}
		copy[name.len] = 0;
		*out = ld_string_make(copy, name.len);
		return DD_OK;
	}
	const size_t total = scope.len + 2 + name.len;
	uint8_t* p = dd_arena_alloc_uninit(arena, total + 1, 1);
	if (p == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(p, scope.p, scope.len);
	p[scope.len] = ':';
	p[scope.len + 1] = ':';
	if (name.len != 0)
	{
		memcpy(p + scope.len + 2, name.p, name.len);
	}
	p[total] = 0;
	*out = ld_string_make(p, total);
	return DD_OK;
}

// The token's line, trimmed of leading blanks, and its column in it. Longer than the window, it is cut around it.
static dd_string line_window(dd_string text, uint32_t offset, uint32_t column, size_t* match)
{
	size_t start = offset;
	while (start > 0 && text.p[start - 1] != '\n')
	{
		--start;
	}
	size_t end = offset;
	while (end < text.len && text.p[end] != '\n' && text.p[end] != '\r')
	{
		++end;
	}
	const dd_string raw = ld_string_sub(text, start, end - start);
	size_t lead = 0;
	while (lead < raw.len && (raw.p[lead] == ' ' || raw.p[lead] == '\t'))
	{
		++lead;
	}
	dd_string shown = ld_string_sub(raw, lead, raw.len - lead);
	size_t pos = column >= lead ? column - lead : 0;
	if (shown.len > RT_REFERENCES_WINDOW)
	{
		size_t from = pos > RT_REFERENCES_LEAD ? pos - RT_REFERENCES_LEAD : 0;
		if (from > shown.len)
		{
			from = shown.len;
		}
		size_t len = shown.len - from;
		if (len > RT_REFERENCES_WINDOW)
		{
			len = RT_REFERENCES_WINDOW;
		}
		shown = ld_string_sub(shown, from, len);
		pos = pos > from ? pos - from : 0;
	}
	*match = pos;
	return shown;
}

static bool contains_bytes(dd_string text, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (needle.len > text.len)
	{
		return false;
	}
	const uint8_t first = needle.p[0];
	for (size_t i = 0; i + needle.len <= text.len; ++i)
	{
		if (text.p[i] == first && memcmp(text.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

// ---- Finds ---------------------------------------------------------------------------------------

typedef struct rt_refs_order
{
	uint32_t rank;
	uint32_t input;
} rt_refs_order;

static int32_t compare_order(const void* a, const void* b)
{
	const rt_refs_order* x = a;
	const rt_refs_order* y = b;
	if (x->rank != y->rank)
	{
		return x->rank < y->rank ? -1 : 1;
	}
	if (x->input != y->input)
	{
		return x->input < y->input ? -1 : 1;
	}
	return 0;
}

static bool contains_id(rt_u32_view sorted, uint32_t id)
{
	size_t lo = 0;
	size_t hi = sorted.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (sorted.p[mid] < id)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo < sorted.len && sorted.p[lo] == id;
}

// With the reverse index's postings, an input is scanned when it is open, when the index lacks it, or its id is listed.
static bool refs_keep(const rt_refs_input* input, rt_u32_view postings, size_t reverse_files)
{
	if (input->open_text.len != 0 || input->file >= reverse_files)
	{
		return true;
	}
	return contains_id(postings, input->file);
}

typedef struct rt_refs_scan
{
	dd_string name;
	const dd_block* index;
	dd_arena* answer;
	rt_ref_hit* hits;
	size_t count;
	rt_source_reader* reader;
	size_t files_read; // the files read from disk, readable or not
	size_t bytes_read;
	bool reads_exhausted; // a file was left unread because the reads reached their bounds
} rt_refs_scan;

static dd_status refs_fill_hit(rt_refs_scan* scan, const rt_refs_input* input, dd_string text, const rt_token* token,
                               dd_string path, const rt_refs_symbols* symbols, rt_ref_hit* hit)
{
	size_t match = 0;
	const dd_string shown = line_window(text, token->offset, token->column, &match);
	const dd_string line_text = dd_arena_string(scan->answer, shown);
	if (line_text.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	dd_string enclosing = {0};
	const rt_symbol* inside = enclosing_of(symbols->file, token->line);
	if (inside != NULL)
	{
		const dd_status status = qualified_name_of(symbols, inside, scan->answer, &enclosing);
		if (status != DD_OK)
		{
			return status;
		}
	}
	hit->file = input->file;
	hit->line = token->line;
	hit->column = token->column;
	hit->length = token->length;
	hit->line_match_pos = (uint32_t)match;
	hit->path = path;
	hit->enclosing = enclosing;
	hit->line_text = line_text;
	return DD_OK;
}

// The identifier tokens of text that equal the name, each a hit, until the cap.
static dd_status refs_scan_text(rt_refs_scan* scan, const rt_refs_input* input, dd_string text)
{
	rt_lexer lexer;
	rt_lex_init(&lexer, text);
	rt_token token;
	bool ready = false;
	dd_string path = {0};
	rt_refs_symbols symbols = {0};
	while (scan->count < RT_REFERENCES_MAX && rt_lex_next(&lexer, &token))
	{
		if (token.kind != RT_TOK_IDENTIFIER || token.length != scan->name.len)
		{
			continue;
		}
		if (!dd_string_eq(rt_token_text(text, &token), scan->name))
		{
			continue;
		}
		if (!ready)
		{
			path = dd_arena_string(scan->answer, input->path);
			if (path.p == NULL)
			{
				return DD_NO_MEMORY;
			}
			refs_symbols_of(input, scan->index, &symbols);
			ready = true;
		}
		const dd_status status = refs_fill_hit(scan, input, text, &token, path, &symbols, &scan->hits[scan->count]);
		if (status != DD_OK)
		{
			return status;
		}
		++scan->count;
	}
	return DD_OK;
}

static dd_status refs_scan_input(rt_refs_scan* scan, const rt_refs_input* input)
{
	// Rust, C#, TypeScript and Python have no scanner yet: their files are skipped until WP8 adds one.
	const rt_language language = rt_code_language_of(input->path);
	if (language != RT_LANG_NONE && language != RT_LANG_CPP)
	{
		return DD_OK;
	}
	dd_string text = input->open_text;
	if (text.len == 0)
	{
		if (scan->files_read >= RT_REFERENCES_READ_FILES || scan->bytes_read >= RT_REFERENCES_READ_BYTES)
		{
			scan->reads_exhausted = true;
			return DD_OK;
		}
		++scan->files_read;
		const dd_status status = rt_source_read(scan->reader, input->path, &text);
		if (status == DD_NO_MEMORY)
		{
			return status;
		}
		if (status != DD_OK)
		{
			// An unreadable file has no uses.
			return DD_OK;
		}
		scan->bytes_read += text.len;
	}
	if (!contains_bytes(text, scan->name))
	{
		return DD_OK;
	}
	return refs_scan_text(scan, input, text);
}

dd_status rt_refs_find_in(dd_string name, const dd_block* index, const dd_block* rindex, rt_refs_input_view inputs,
                          dd_arena* answer, rt_refs_result* out)
{
	*out = (rt_refs_result){0};
	if (name.len == 0 || inputs.len == 0)
	{
		return DD_OK;
	}
	const bool pruned = rindex != NULL && name.len >= 2;
	rt_u32_view postings = {0};
	if (pruned)
	{
		const dd_status status = rt_rindex_files_with_in(rindex, name, answer, &postings);
		if (status != DD_OK)
		{
			return status;
		}
	}
	const size_t reverse_files = rt_rindex_file_count_in(rindex);
	rt_refs_order* order = dd_arena_array(answer, inputs.len, sizeof *order, 4);
	rt_ref_hit* hits = dd_arena_array(answer, RT_REFERENCES_MAX, sizeof *hits, 8);
	if (order == NULL || hits == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t kept = 0;
	for (size_t i = 0; i < inputs.len; ++i)
	{
		if (pruned && !refs_keep(&inputs.p[i], postings, reverse_files))
		{
			continue;
		}
		order[kept].rank = inputs.p[i].rank;
		order[kept].input = (uint32_t)i;
		++kept;
	}
	rt_sort(order, kept, sizeof *order, compare_order);

	rt_source_reader reader;
	rt_source_reader_init(&reader);
	rt_refs_scan scan = {name, index, answer, hits, 0, &reader, 0, 0, false};
	dd_status status = DD_OK;
	for (size_t k = 0; k < kept && scan.count < RT_REFERENCES_MAX && status == DD_OK; ++k)
	{
		status = refs_scan_input(&scan, &inputs.p[order[k].input]);
	}
	rt_source_reader_free(&reader);
	if (status == DD_OK)
	{
		out->p = hits;
		out->len = scan.count;
		out->limit_reached = scan.count >= RT_REFERENCES_MAX || scan.reads_exhausted;
	}
	return status;
}

// ---- The state's find ----------------------------------------------------------------------------------

// The active document's folder facts, which rank the files the find scans.
typedef struct refs_context
{
	dd_string path;
	rt_language language;
	dd_string repo;
} refs_context;

static refs_context refs_context_of(dd_string active)
{
	refs_context context = {0};
	if (active.len == 0)
	{
		return context;
	}
	context.path = active;
	context.language = rt_code_language_of(active);
	rt_repo repo = {0};
	const uint32_t repo_index = rt_workspace_repo_index_of(active);
	if (repo_index != RT_WORKSPACE_NO_REPO && rt_workspace_repo_at(repo_index, &repo))
	{
		context.repo = repo.path;
	}
	return context;
}

// 0 the active file, 1 the same language in its repository, 2 either, 3 the rest.
static uint32_t refs_rank(const refs_context* context, dd_string path)
{
	if (context->path.len != 0 && rt_path_compare(path, context->path) == 0)
	{
		return 0;
	}
	const bool same_language = context->language != RT_LANG_NONE && rt_code_language_of(path) == context->language;
	const bool same_repo = context->repo.len != 0 && rt_path_contains(context->repo, path);
	if (same_language && same_repo)
	{
		return 1;
	}
	return (same_language || same_repo) ? 2 : 3;
}

static bool refs_open_has(const rt_app* app, dd_string path)
{
	for (size_t slot = 0; slot < RT_RESIDENT_DOCUMENTS; ++slot)
	{
		const rt_doc* doc = app->docs.slot[slot];
		if (doc != NULL && rt_path_compare(rt_doc_path(doc), path) == 0)
		{
			return true;
		}
	}
	return false;
}

// The overlay holds an open document's symbols when it has the document, so its symbols are the ones the find reads.
static void refs_overlay_of(const dd_block* overlay_block, dd_string path, rt_refs_input* input)
{
	uint32_t file = 0;
	if (overlay_block != NULL && rt_index_find_file_in(overlay_block, path, &file))
	{
		input->symbols = overlay_block;
		input->symbols_file = file;
	}
}

// The document's text as it is open, its lines joined with LF, in arena; empty when it does not fit.
static dd_string refs_open_text(rt_doc* doc, dd_arena* arena)
{
	const txt_buffer* buffer = rt_doc_buffer(doc);
	size_t len = 0;
	if (buffer == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	const dd_status measured = txt_buffer_document(buffer, dd_slice_u8_make(NULL, 0), &len);
	if ((measured != DD_OK && measured != DD_TOO_SMALL) || len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	uint8_t* p = dd_arena_alloc_uninit(arena, len, 1);
	if (p == NULL || txt_buffer_document(buffer, dd_slice_u8_make(p, len), &len) != DD_OK)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(p, len);
}

// An open document is scanned in the text it has open (collect_open_reference_inputs), which may be unsaved.
static rt_refs_input open_input(const dd_block* index_block, const dd_block* overlay_block, const refs_context* context,
                                rt_doc* doc, dd_arena* arena)
{
	const dd_string path = rt_doc_path(doc);
	rt_refs_input input = {0};
	input.file = RT_REFS_NO_FILE;
	uint32_t file = 0;
	if (index_block != NULL && rt_index_find_file_in(index_block, path, &file))
	{
		input.file = file;
	}
	input.path = path;
	input.open_text = refs_open_text(doc, arena);
	input.rank = refs_rank(context, path);
	refs_overlay_of(overlay_block, path, &input);
	return input;
}

static rt_refs_input candidate_input(uint32_t file, const refs_context* context, dd_string path)
{
	rt_refs_input input = {0};
	input.file = file;
	input.path = path;
	input.rank = refs_rank(context, path);
	return input;
}

dd_status rt_refs_find(dd_string name)
{
	rt_app* app = rt_state();
	rt_refs_state* refs = &app->refs;
	dd_arena_free(&refs->answer);
	dd_arena_init_growable(&refs->answer, rt_alloc(), RT_REFERENCES_CHUNK);
	refs->hits = (rt_ref_list){0};
	refs->limit_reached = false;
	refs->generation += 1;
	const dd_block* index_block = app->index.input != NULL ? app->index.input->block : NULL;
	const rt_input* reverse = rt_rindex_input();
	const dd_block* rindex_block = reverse != NULL ? reverse->block : NULL;
	const dd_block* overlay_block = app->symbols.symbols;

	rt_u32_view candidates = {0};
	if (rindex_block != NULL && name.len >= 2)
	{
		const dd_status status = rt_rindex_files_with_in(rindex_block, name, &refs->answer, &candidates);
		if (status != DD_OK)
		{
			return status;
		}
	}
	else if (index_block != NULL)
	{
		// With no reverse index to prune them (find_references), every file the index holds is a candidate
		const size_t files = rt_index_file_count_in(index_block);
		uint32_t* all = files != 0 ? dd_arena_array(&refs->answer, files, sizeof *all, _Alignof(uint32_t)) : NULL;
		if (files != 0 && all == NULL)
		{
			return DD_NO_MEMORY;
		}
		for (size_t k = 0; k < files; ++k)
		{
			all[k] = (uint32_t)k;
		}
		candidates = (rt_u32_view){all, files};
	}
	rt_refs_input* inputs = dd_arena_array(&refs->answer, RT_RESIDENT_DOCUMENTS + candidates.len, sizeof *inputs, 8);
	if (inputs == NULL)
	{
		return DD_NO_MEMORY;
	}
	const rt_doc* active = rt_docs_active(&app->docs);
	const refs_context context = refs_context_of(active != NULL ? rt_doc_path(active) : (dd_string){0});
	size_t count = 0;
	for (size_t slot = 0; slot < RT_RESIDENT_DOCUMENTS; ++slot)
	{
		rt_doc* doc = app->docs.slot[slot];
		if (doc == NULL || rt_doc_encoding(doc) == RT_ENC_BINARY || rt_doc_is_truncated(doc) ||
		    rt_code_language_of(rt_doc_path(doc)) == RT_LANG_NONE)
		{
			continue;
		}
		inputs[count] = open_input(index_block, overlay_block, &context, doc, &refs->answer);
		++count;
	}
	for (size_t k = 0; k < candidates.len; ++k)
	{
		const uint32_t file = candidates.p[k];
		const dd_string path = index_block != NULL ? rt_index_file_in(index_block, file) : (dd_string){0};
		if (path.len == 0 || refs_open_has(app, path))
		{
			continue;
		}
		inputs[count] = candidate_input(file, &context, path);
		++count;
	}
	rt_refs_result result = {0};
	const rt_refs_input_view views = {inputs, count};
	const dd_status status = rt_refs_find_in(name, index_block, NULL, views, &refs->answer, &result);
	if (status == DD_OK)
	{
		refs->hits = (rt_ref_list){result.p, result.len};
		refs->limit_reached = result.limit_reached;
	}
	return status;
}

// The find's answer as the status bar says it (find_references_for's message).
static void refs_report(const dd_string name, const rt_ref_list hits, const bool limit_reached)
{
	char text[320];
	const int shown = name.len > 200 ? 200 : (int)name.len;
	if (hits.len == 0)
	{
		(void)snprintf(text, sizeof text, "No references found for '%.*s'.", shown, (const char*)name.p);
	}
	else
	{
		(void)snprintf(text, sizeof text, "%lu reference%s to '%.*s'%s", (unsigned long)hits.len,
		               hits.len == 1 ? "" : "s", shown, (const char*)name.p, limit_reached ? " (limit reached)" : "");
	}
	rt_chrome_set_message(dd_string_cstr(text));
}

dd_status rt_refs_find_at_caret(void)
{
	rt_app* app = rt_state();
	const rt_doc* doc = rt_docs_active(&app->docs);
	// can_navigate_cpp: the text has the keyboard in the editor, the document is text, and its file is a source
	if (doc == NULL || app->flow.focus != RT_FOCUS_TEXT || app->flow.mode.content != RT_VIEW_EDIT_TEXT ||
	    rt_doc_encoding(doc) == RT_ENC_BINARY || rt_code_language_of(rt_doc_path(doc)) == RT_LANG_NONE)
	{
		return DD_NOT_FOUND;
	}
	dd_string at = dd_string_make(NULL, 0);
	if (!rt_docview_name_at_caret(&at) || at.len == 0)
	{
		rt_chrome_set_message(dd_string_cstr("Place the caret on a C/C++ symbol name to find references."));
		return DD_NOT_FOUND;
	}
	// The name lies in the document's line; a copy keeps it while the find reads the documents
	uint8_t name_bytes[RT_REFS_NAME_MAX];
	const size_t len = at.len < sizeof name_bytes ? at.len : sizeof name_bytes;
	memcpy(name_bytes, at.p, len);
	const dd_string name = dd_string_make(name_bytes, len);
	const dd_status status = rt_refs_find(name);
	if (status == DD_OK)
	{
		refs_report(name, app->refs.hits, app->refs.limit_reached);
	}
	return status;
}

rt_ref_list rt_refs_hits(void)
{
	return rt_state()->refs.hits;
}

// ---- Counterparts --------------------------------------------------------------------------------------

// A candidate folder's score against the file's: the common prefix, half of it at most 30 (cpp_refs.cpp).
static int32_t common_prefix_score(dd_string candidate_folder, dd_string folder)
{
	const size_t half = common_prefix_ci(candidate_folder, folder) / 2;
	return (int32_t)(half < 30 ? half : 30);
}

bool rt_refs_test_of(dd_string path, dd_view_string all_files, dd_string* test)
{
	if (path.len == 0)
	{
		return false;
	}
	const dd_string stem = stem_of(rt_path_leaf(path));
	const bool is_test = looks_like_test_stem(stem);
	const dd_string base = strip_test_affixes(stem);
	if (base.len == 0)
	{
		return false;
	}
	const dd_string folder = rt_path_parent(path);
	int32_t best_score = 0;
	size_t best = 0;
	for (size_t i = 0; i < all_files.len; ++i)
	{
		const dd_string candidate = all_files.p[i];
		if (rt_path_compare(candidate, path) == 0)
		{
			continue;
		}
		const dd_string candidate_stem = stem_of(rt_path_leaf(candidate));
		if (looks_like_test_stem(candidate_stem) == is_test)
		{
			continue;
		}
		const dd_string candidate_base = strip_test_affixes(candidate_stem);
		if (!is_test && rt_code_category_of(candidate) == RT_CODE_CPP_HEADER && !equal_ci(candidate_base, base))
		{
			continue;
		}
		int32_t score = 0;
		if (equal_ci(candidate_base, base))
		{
			score += 100;
		}
		else if (!is_test && (dd_string_eq(candidate_stem, dd_string_cstr("tests")) ||
		                      dd_string_eq(candidate_stem, dd_string_cstr("test"))))
		{
			score += 20;
		}
		else if (contains_ci(candidate_base, base) || contains_ci(base, candidate_base))
		{
			score += 45;
		}
		else
		{
			continue;
		}
		const dd_string candidate_folder = rt_path_parent(candidate);
		if (txt_icmp(candidate_folder, folder) == 0)
		{
			score += 40;
		}
		else
		{
			score += common_prefix_score(candidate_folder, folder);
		}
		if (score > best_score)
		{
			best_score = score;
			best = i;
		}
	}
	if (best_score <= 0)
	{
		return false;
	}
	*test = all_files.p[best];
	return true;
}

dd_status rt_refs_counterpart_names(dd_string name, dd_arena* arena, dd_view_string* names)
{
	*names = (dd_view_string){0};
	size_t dot = name.len;
	for (size_t i = name.len; i > 0; --i)
	{
		if (name.p[i - 1] == '.')
		{
			dot = i - 1;
			break;
		}
	}
	if (dot == name.len || rt_code_language_of(name) != RT_LANG_CPP)
	{
		return DD_OK;
	}
	static const dd_string header_extensions[] = {DD_STR(".h"), DD_STR(".hpp"), DD_STR(".hh"), DD_STR(".hxx")};
	static const dd_string source_extensions[] = {DD_STR(".cpp"), DD_STR(".cc"),  DD_STR(".cxx"),
	                                              DD_STR(".c"),   DD_STR(".inl"), DD_STR(".ixx")};
	const dd_string stem = ld_string_sub(name, 0, dot);
	const dd_string extension = ld_string_sub(name, dot, name.len - dot);
	const size_t header_count = sizeof header_extensions / sizeof header_extensions[0];
	const size_t source_count = sizeof source_extensions / sizeof source_extensions[0];
	const bool from_header = is_one_of_ci(extension, header_extensions, header_count);
	const dd_string* wanted = from_header ? source_extensions : header_extensions;
	const size_t count = from_header ? source_count : header_count;
	dd_string* out = dd_arena_array(arena, count, sizeof *out, 8);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const size_t total = stem.len + wanted[i].len;
		uint8_t* p = dd_arena_alloc_uninit(arena, total, 1);
		if (p == NULL)
		{
			return DD_NO_MEMORY;
		}
		memcpy(p, stem.p, stem.len);
		memcpy(p + stem.len, wanted[i].p, wanted[i].len);
		out[i] = ld_string_make(p, total);
	}
	names->p = out;
	names->len = count;
	return DD_OK;
}
