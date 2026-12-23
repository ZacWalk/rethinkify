// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8. The F12 flow of cpp's go_to_definition (app.cpp): the name at the caret, its declaration opened and selected, the cycle
// of a repeat press, the #include under the caret, and the external headers the index does not hold. It also holds the readers the
// resolver asks through: the app's index, the open documents and the external headers.

#include "rt_resolve.h"

#include "rt_app.h"
#include "rt_chrome.h"
#include "rt_cmake.h"
#include "rt_cmd.h"
#include "rt_code.h"
#include "rt_cparse.h"
#include "rt_disk.h"
#include "rt_doc.h"
#include "rt_flow.h"
#include "rt_index.h"
#include "rt_lang.h"
#include "rt_lex.h"
#include "rt_path.h"
#include "rt_refs.h"
#include "rt_searchview.h"
#include "rt_workspace.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/utf.h"

#include <stdarg.h>
#include <string.h>

#define NAV_EM_DASH "\xE2\x80\x94"
#define NAV_MIDDLE_DOT "\xC2\xB7"

// One go-to: the application, the state, the active document and the resolver's environment.
typedef struct nav_ctx
{
	rt_app* app;
	rt_resolve_state* st;
	dd_arena* scratch;
	rt_doc* doc;
	dd_string path;
	rt_resolve_env env;
} nav_ctx;

// The name under the caret (cpp's caret_name): its word, the qualifier written before it, and whether it follows . or ->.
typedef struct nav_name
{
	dd_string word;
	dd_string qualifier;
	bool member;
} nav_name;

typedef enum nav_include
{
	NAV_INCLUDE_NONE,
	NAV_INCLUDE_OPENED,
	NAV_INCLUDE_MISSING,
} nav_include;

// A candidate with its score, for the ranking.
typedef struct nav_scored
{
	rt_symbol sym;
	int32_t score;
} nav_scored;

// ---- Text ------------------------------------------------------------------------------------------------------------------

static dd_string nav_empty(void)
{
	return ld_string_make(NULL, 0);
}

static dd_status nav_document_text(const txt_buffer* buffer, dd_arena* arena, dd_string* out)
{
	*out = nav_empty();
	size_t len = 0;
	dd_status st = txt_buffer_document(buffer, (dd_slice_u8){0}, &len);
	if (st != DD_OK && st != DD_TOO_SMALL) return st;
	if (len == 0) return DD_OK;
	const dd_slice_u8 storage = dd_arena_bytes(arena, len);
	if (storage.p == NULL) return DD_NO_MEMORY;
	st = txt_buffer_document(buffer, storage, &len);
	if (st == DD_OK) *out = ld_string_make(storage.p, len);
	return st;
}

static dd_string nav_copy(dd_arena* arena, const dd_string s)
{
	if (s.len == 0) return nav_empty();
	uint8_t* p = dd_arena_alloc_uninit(arena, s.len, 1);
	if (p == NULL) return nav_empty();
	memcpy(p, s.p, s.len);
	return ld_string_make(p, s.len);
}

// The pieces, joined in arena with one allocation.
static dd_string nav_cat(dd_arena* arena, const size_t count, ...)
{
	size_t total = 0;
	va_list args;
	va_start(args, count);
	for (size_t i = 0; i < count; ++i) total += va_arg(args, dd_string).len;
	va_end(args);
	uint8_t* p = total == 0 ? NULL : dd_arena_alloc_uninit(arena, total, 1);
	if (p == NULL) return nav_empty();
	size_t at = 0;
	va_start(args, count);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string s = va_arg(args, dd_string);
		if (s.len != 0) memcpy(p + at, s.p, s.len);
		at += s.len;
	}
	va_end(args);
	return ld_string_make(p, total);
}

static dd_string nav_num(dd_arena* arena, uint64_t value)
{
	char digits[24];
	size_t n = 0;
	do
	{
		digits[n++] = (char)('0' + value % 10);
		value /= 10;
	} while (value != 0);
	uint8_t* p = dd_arena_alloc_uninit(arena, n, 1);
	if (p == NULL) return nav_empty();
	for (size_t i = 0; i < n; ++i) p[i] = (uint8_t)digits[n - 1 - i];
	return ld_string_make(p, n);
}

static int32_t nav_lower(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

// cpp's core::icmp: ASCII case-insensitive, and an empty text after every other.
static int32_t nav_icmp(const dd_string a, const dd_string b)
{
	if (a.len == 0 || b.len == 0) return a.len == 0 ? (b.len == 0 ? 0 : 1) : -1;
	const size_t n = a.len < b.len ? a.len : b.len;
	for (size_t i = 0; i < n; ++i)
	{
		const int32_t x = nav_lower(a.p[i]);
		const int32_t y = nav_lower(b.p[i]);
		if (x != y) return x - y;
	}
	return a.len == b.len ? 0 : (a.len < b.len ? -1 : 1);
}

// cpp's standard-library qualifier: std, or std::...
static bool nav_is_std(const dd_string qualifier)
{
	return dd_string_eq(qualifier, dd_string_cstr("std")) ||
	       (qualifier.len >= 5 && memcmp(qualifier.p, "std::", 5) == 0);
}

// The file or folder exists (cpp's platform::exists).
static bool path_exists(const dd_string path)
{
	sys_path_state state;
	dd_error error = {0};
	memset(&state, 0, sizeof state);
	return path.len != 0 && sys_path_state_get(path, &state, &error) == DD_OK && state.presence == SYS_PRESENCE_FOUND;
}

// ---- The resolver's readers: the app's index, the external headers and the open documents -------------------------------------

static const rt_resolve_external_file* ext_file(const void* ctx, const uint32_t file)
{
	const nav_ctx* n = ctx;
	const uint32_t k = file & ~RT_RESOLVE_EXTERNAL_BIT;
	if ((file & RT_RESOLVE_EXTERNAL_BIT) == 0 || k >= n->st->external.file_count) return NULL;
	return &n->st->external.files[k];
}

static dd_string ix_name(const void* ctx, const uint32_t id)
{
	const nav_ctx* n = ctx;
	if ((id & RT_RESOLVE_EXTERNAL_BIT) != 0)
		return rt_names_text(&n->st->external.names, id & ~RT_RESOLVE_EXTERNAL_BIT);
	return rt_index_name(id);
}

static dd_string ix_file_path(const void* ctx, const uint32_t file)
{
	const rt_resolve_external_file* f = ext_file(ctx, file);
	if (f != NULL) return f->path;
	return (file & RT_RESOLVE_EXTERNAL_BIT) != 0 ? nav_empty() : rt_index_file_path(file);
}

static rt_symbol_view ix_in_file(const void* ctx, const uint32_t file)
{
	const rt_resolve_external_file* f = ext_file(ctx, file);
	const rt_symbol_view none = {NULL, 0};
	if (f != NULL) return f->symbols;
	return (file & RT_RESOLVE_EXTERNAL_BIT) != 0 ? none : rt_index_in_file(file);
}

static rt_include_view ix_includes(const void* ctx, const uint32_t file)
{
	const rt_resolve_external_file* f = ext_file(ctx, file);
	const rt_include_view none = {NULL, 0};
	if (f != NULL) return f->includes;
	return (file & RT_RESOLVE_EXTERNAL_BIT) != 0 ? none : rt_index_includes(file);
}

// The symbols called name, in cpp's index order: the index's (the frozen ones, then the overlay's), then the external headers', which
// cpp keeps in the overlay.
static dd_status ix_find(const void* ctx, const dd_string name, dd_arena* scratch, rt_symbol_view* out)
{
	const nav_ctx* n = ctx;
	rt_symbol_view frozen = {NULL, 0};
	const dd_status status = rt_index_find(name, scratch, &frozen);
	if (status != DD_OK) return status;
	size_t external = 0;
	for (size_t f = 0; f < n->st->external.file_count; ++f)
	{
		const rt_symbol_view s = n->st->external.files[f].symbols;
		for (size_t i = 0; i < s.len; ++i)
			if (dd_string_eq(ix_name(n, s.p[i].name), name)) ++external;
	}
	if (external == 0)
	{
		*out = frozen;
		return DD_OK;
	}
	rt_symbol* all = dd_arena_array(scratch, frozen.len + external, sizeof(rt_symbol), _Alignof(rt_symbol));
	if (all == NULL) return DD_NO_MEMORY;
	if (frozen.len != 0) memcpy(all, frozen.p, frozen.len * sizeof(rt_symbol));
	size_t k = frozen.len;
	for (size_t f = 0; f < n->st->external.file_count; ++f)
	{
		const rt_symbol_view s = n->st->external.files[f].symbols;
		for (size_t i = 0; i < s.len; ++i)
			if (dd_string_eq(ix_name(n, s.p[i].name), name)) all[k++] = s.p[i];
	}
	out->p = all;
	out->len = k;
	return DD_OK;
}

// The index's id of a path first, then the external headers' (cpp's find_file, whose overlay holds them).
static bool ix_find_file(const void* ctx, const dd_string path, uint32_t* file)
{
	const nav_ctx* n = ctx;
	if (rt_index_find_file(path, file)) return true;
	for (size_t f = 0; f < n->st->external.file_count; ++f)
	{
		if (dd_string_eq(n->st->external.files[f].path, path))
		{
			*file = RT_RESOLVE_EXTERNAL_BIT | (uint32_t)f;
			return true;
		}
	}
	return false;
}

static size_t ix_frozen_count(const void* ctx)
{
	(void)ctx;
	return rt_index_frozen_count();
}

// The index's overlay files, then the external headers', in scratch.
static rt_u32_view ix_overlay_files(const void* ctx, dd_arena* scratch)
{
	const nav_ctx* n = ctx;
	const rt_u32_view overlay = rt_index_overlay_file_ids();
	const size_t external = n->st->external.file_count;
	rt_u32_view out = {NULL, 0};
	if (overlay.len + external == 0) return out;
	uint32_t* ids = dd_arena_array(scratch, overlay.len + external, sizeof(uint32_t), _Alignof(uint32_t));
	if (ids == NULL) return out;
	size_t k = 0;
	for (size_t i = 0; i < overlay.len; ++i) ids[k++] = overlay.p[i];
	for (size_t f = 0; f < external; ++f) ids[k++] = RT_RESOLVE_EXTERNAL_BIT | (uint32_t)f;
	out.p = ids;
	out.len = k;
	return out;
}

static rt_language ix_language(const void* ctx, const uint32_t file)
{
	const rt_resolve_external_file* f = ext_file(ctx, file);
	if (f != NULL) return rt_code_language_of(f->path);
	return (file & RT_RESOLVE_EXTERNAL_BIT) != 0 ? RT_LANG_NONE : rt_index_language(file);
}

// The text of a file as the editor holds it where it is open and changed (cpp's indexed_text), else as it is on disk.
static dd_string tx_text(const void* ctx, const uint32_t file, dd_arena* scratch)
{
	const nav_ctx* n = ctx;
	const dd_string path = ix_file_path(n, file);
	if (path.len == 0) return nav_empty();
	rt_doc* opened = rt_docs_find(&n->app->docs, path);
	if (opened != NULL && !rt_doc_is_truncated(opened) &&
	    (rt_doc_disk_time(opened) != 1 || txt_buffer_is_modified(rt_doc_buffer(opened))))
	{
		dd_string text = nav_empty();
		return nav_document_text(rt_doc_buffer(opened), scratch, &text) == DD_OK ? text : nav_empty();
	}
	dd_view_u8 bytes = {NULL, 0};
	bool too_large = false;
	if (rt_disk_read_file(path, RT_INDEXED_SOURCE_MAX, scratch, &bytes, &too_large) != DD_OK || too_large)
		return nav_empty();
	return ld_string_make(bytes.p, bytes.len);
}

// The resolver's environment over those readers: tables is the index's RRSV block, or null; home the folder a guess lies in.
static void env_build(nav_ctx* n, const dd_block* tables, const dd_string home)
{
	n->env.index.ctx = n;
	n->env.index.find = ix_find;
	n->env.index.in_file = ix_in_file;
	n->env.index.includes = ix_includes;
	n->env.index.name = ix_name;
	n->env.index.file_path = ix_file_path;
	n->env.index.language = ix_language;
	n->env.index.find_file = ix_find_file;
	n->env.index.frozen_count = ix_frozen_count;
	n->env.index.overlay_files = ix_overlay_files;
	n->env.text.ctx = n;
	n->env.text.text = tx_text;
	n->env.tables = tables;
	n->env.home = home;
	n->env.scratch = n->scratch;
}

static const dd_block* newest_index(const rt_app* app)
{
	return app->index.input != NULL ? app->index.input->block : NULL;
}

// The RRSV tables of the newest index, which the state keeps a view of.
static const dd_block* tables_of(rt_resolve_state* st, const dd_block* index)
{
	st->index = index;
	st->block = index != NULL ? rt_resolve_check(rt_index_resolve_bytes(index)) : NULL;
	return st->block;
}

// The folder a guess lies in: the document's repository, else the folder open (cpp's guess_within).
static dd_string home_of(const nav_ctx* n)
{
	rt_repo repo;
	memset(&repo, 0, sizeof repo);
	return rt_workspace_repo_of(n->path, &repo) ? repo.path : rt_flow_root();
}

// ---- The external headers: the ones an #include of the folder's build reaches, which the index does not hold ---------------------

// The store follows the folder open: another folder empties it, as cpp's set_root does.
static void ext_reset(rt_resolve_state* st, const dd_string root)
{
	rt_resolve_external* ext = &st->external;
	if (ext->ready && dd_string_eq(ext->root, root)) return;
	if (ext->ready) dd_arena_free(&ext->arena);
	memset(ext, 0, sizeof *ext);
	dd_arena_init_growable(&ext->arena, rt_alloc(), 4096);
	(void)rt_names_init(&ext->names, &ext->arena);
	ext->root = nav_copy(&ext->arena, root);
	ext->ready = true;
}

static bool ext_seen(const rt_resolve_external* ext, const dd_string path)
{
	for (size_t i = 0; i < ext->seen_count; ++i)
		if (dd_string_eq(ext->seen[i], path)) return true;
	return false;
}

static bool ext_push_seen(rt_resolve_external* ext, const dd_string path)
{
	if (ext->seen_count == ext->seen_cap)
	{
		const size_t cap = ext->seen_cap == 0 ? 8 : ext->seen_cap * 2;
		dd_string* grown = dd_arena_array(&ext->arena, cap, sizeof(dd_string), _Alignof(dd_string));
		if (grown == NULL) return false;
		if (ext->seen_count != 0) memcpy(grown, ext->seen, ext->seen_count * sizeof(dd_string));
		ext->seen = grown;
		ext->seen_cap = cap;
	}
	const dd_string stored = nav_copy(&ext->arena, path);
	if (stored.len == 0) return false;
	ext->seen[ext->seen_count++] = stored;
	return true;
}

// Parses a header into the store: C and C++ by rt_cparse_file, the other languages by rt_lang_parse, and a file with no language
// as C++ (cpp's parse_declarations). The names of its records carry the external tag.
static dd_status ext_add(nav_ctx* n, const dd_string path, const dd_string text)
{
	rt_resolve_external* ext = &n->st->external;
	const dd_string stored = nav_copy(&ext->arena, path);
	if (stored.len == 0) return DD_NO_MEMORY;
	if (ext->file_count == ext->file_cap)
	{
		const size_t cap = ext->file_cap == 0 ? 8 : ext->file_cap * 2;
		rt_resolve_external_file* grown = dd_arena_array(&ext->arena, cap, sizeof(rt_resolve_external_file),
		                                                 _Alignof(rt_resolve_external_file));
		if (grown == NULL) return DD_NO_MEMORY;
		if (ext->file_count != 0) memcpy(grown, ext->files, ext->file_count * sizeof(rt_resolve_external_file));
		ext->files = grown;
		ext->file_cap = cap;
	}
	const uint32_t file = RT_RESOLVE_EXTERNAL_BIT | (uint32_t)ext->file_count;
	const rt_language lang = rt_code_language_of(path);
	rt_parsed_file parsed;
	memset(&parsed, 0, sizeof parsed);
	dd_status status;
	if (lang == RT_LANG_RUST || lang == RT_LANG_CSHARP || lang == RT_LANG_TYPESCRIPT || lang == RT_LANG_PYTHON)
		status = rt_lang_parse(lang, text, file, &ext->names, NULL, NULL, n->scratch, &ext->arena, &parsed);
	else status = rt_cparse_file(text, file, &ext->names, NULL, NULL, n->scratch, &ext->arena, &parsed);
	if (status != DD_OK) return status;
	rt_symbol* symbols = dd_arena_array(&ext->arena, parsed.symbols.len, sizeof(rt_symbol), _Alignof(rt_symbol));
	rt_include* includes = dd_arena_array(&ext->arena, parsed.includes.len, sizeof(rt_include), _Alignof(rt_include));
	if ((symbols == NULL && parsed.symbols.len != 0) || (includes == NULL && parsed.includes.len != 0))
		return DD_NO_MEMORY;
	for (size_t i = 0; i < parsed.symbols.len; ++i)
	{
		symbols[i] = parsed.symbols.p[i];
		symbols[i].name |= RT_RESOLVE_EXTERNAL_BIT;
		symbols[i].scope |= RT_RESOLVE_EXTERNAL_BIT;
	}
	for (size_t i = 0; i < parsed.includes.len; ++i)
	{
		includes[i] = parsed.includes.p[i];
		includes[i].name |= RT_RESOLVE_EXTERNAL_BIT;
	}
	rt_resolve_external_file* record = &ext->files[ext->file_count++];
	record->path = stored;
	record->symbols.p = symbols;
	record->symbols.len = parsed.symbols.len;
	record->includes.p = includes;
	record->includes.len = parsed.includes.len;
	return DD_OK;
}

// A header's text as cpp's iterate_file_lines gives it: UTF-8, every line break as LF, and the last line closed. The text is read
// by rt_doc_read, which decodes what the editor decodes. False when the file is missing, unreadable or over the indexed size.
static bool header_text(nav_ctx* n, const dd_string path, dd_string* out)
{
	*out = nav_empty();
	dd_view_u8 bytes = {NULL, 0};
	bool too_large = false;
	if (rt_disk_read_file(path, RT_INDEXED_SOURCE_MAX, n->scratch, &bytes, &too_large) != DD_OK || too_large)
		return false;
	const dd_block* read_block = NULL;
	dd_error error = {0};
	if (rt_doc_read(path, n->scratch, &read_block, &error) != DD_OK) return false;
	rt_doc* doc = NULL;
	if (rt_doc_new(path, &doc) != DD_OK)
	{
		rt_block_free(read_block);
		return false;
	}
	const bool filled = rt_doc_fill(doc, read_block) == DD_OK;
	rt_block_free(read_block);
	dd_string text = nav_empty();
	const bool ok = filled && nav_document_text(rt_doc_buffer(doc), n->scratch, &text) == DD_OK;
	rt_doc_free(doc);
	if (!ok) return false;
	if (text.len != 0 && text.p[text.len - 1] != '\n') text = nav_cat(n->scratch, 2, text, dd_string_cstr("\n"));
	*out = text;
	return true;
}

// The include folders of the target repository's build (cpp's active_include_dirs). The repository is the only one, else the one
// holding the document. The folders are read as cpp reads them, on the UI thread.
static bool active_include_dirs(nav_ctx* n, const dd_string** dirs, size_t* count)
{
	*dirs = NULL;
	*count = 0;
	rt_repo repo;
	memset(&repo, 0, sizeof repo);
	const bool found = n->app->workspace.repo_count == 1 ? rt_workspace_repo_at(0, &repo)
	                                                     : rt_workspace_repo_of(n->path, &repo);
	if (!found) return false;
	rt_cmake_project project;
	memset(&project, 0, sizeof project);
	if (rt_cmake_read(repo.path, n->scratch, &project) != DD_OK || !project.valid) return false;
	const rt_cmake_configure* cfg = rt_cmake_default_configure(&project);
	if (cfg == NULL || cfg->binary_dir.len == 0) return false;
	if (rt_cmake_read_includes(cfg->binary_dir, n->scratch, dirs, count) != DD_OK || *count == 0)
	{
		*dirs = NULL;
		*count = 0;
		return false;
	}
	return true;
}

// The document's text, joined with LF (cpp's doc()->str()).
static dd_string document_text(const nav_ctx* n)
{
	dd_string text = nav_empty();
	(void)nav_document_text(rt_doc_buffer(n->doc), n->scratch, &text);
	return text;
}

// Indexes every #include of source_text that reaches a header the index does not hold (cpp's index_included_external_headers).
// True when one was added.
static bool index_external_headers(nav_ctx* n, const dd_string source_path, const dd_string source_text)
{
	if (newest_index(n->app) == NULL) return false;
	size_t count = 0;
	const dd_string* dirs = NULL;
	if (!active_include_dirs(n, &dirs, &count)) return false;
	bool indexed_any = false;
	size_t pos = 0;
	while (pos < source_text.len)
	{
		size_t end = pos;
		while (end < source_text.len && source_text.p[end] != '\n') ++end;
		const dd_string line = ld_string_sub(source_text, pos, end - pos);
		pos = end + 1;
		dd_string name = nav_empty();
		bool angled = false;
		if (!rt_cmake_include_directive(line, &name, &angled)) continue;
		dd_string resolved = nav_empty();
		if (rt_cmake_resolve_include(source_path, name, angled, dirs, count, n->scratch, &resolved) != DD_OK ||
		    resolved.len == 0)
			continue;
		rt_resolve_external* ext = &n->st->external;
		if (ext_seen(ext, resolved)) continue;
		uint32_t known = 0;
		if (ix_find_file(n, resolved, &known)) continue;
		if (!ext_push_seen(ext, resolved)) continue;
		dd_string header = nav_empty();
		if (!header_text(n, resolved, &header) || header.len > RT_INDEXED_SOURCE_MAX) continue;
		if (ext_add(n, resolved, header) == DD_OK) indexed_any = true;
	}
	return indexed_any;
}

// ---- The caret: the #include under it, and the name ----------------------------------------------------------------------------

// The #include under the caret, opened (cpp's try_open_include_at_caret): the file it names, or a message that it is missing.
static dd_status resolve_include_name(nav_ctx* n, dd_string name, bool angled, dd_string* out)
{
	size_t count = 0;
	const dd_string* dirs = NULL;
	(void)active_include_dirs(n, &dirs, &count);
	return rt_cmake_resolve_include(n->path, name, angled, dirs, count, n->scratch, out);
}

static nav_include open_include_at_caret(nav_ctx* n)
{
	txt_buffer* buf = rt_doc_buffer(n->doc);
	const txt_location pos = txt_buffer_cursor(buf);
	if (txt_buffer_is_empty(buf) || pos.y < 0 || (size_t)pos.y >= txt_buffer_line_count(buf)) return NAV_INCLUDE_NONE;
	const dd_string line = txt_buffer_line(buf, (size_t)pos.y);
	dd_string name = nav_empty();
	bool angled = false;
	if (!rt_cmake_include_directive(line, &name, &angled)) return NAV_INCLUDE_NONE;
	dd_string resolved = nav_empty();
	if (resolve_include_name(n, name, angled, &resolved) != DD_OK || resolved.len == 0)
	{
		rt_chrome_set_message(nav_cat(n->scratch, 3, dd_string_cstr("Include '"), name,
		                              dd_string_cstr("' was not found in project or compile_commands.json.")));
		return NAV_INCLUDE_MISSING;
	}
	rt_flow_record();
	if (path_exists(resolved))
	{
		rt_flow_set_focus(RT_FOCUS_TEXT);
		(void)rt_flow_open_range(resolved, 0, 0, 0);
	}
	rt_chrome_set_message(nav_cat(n->scratch, 2, dd_string_cstr("Opened include "), rt_path_leaf(resolved)));
	return NAV_INCLUDE_OPENED;
}

// The name under the caret (cpp's name_at_caret): a word of the line that starts like a name, with the qualifier written before it.
static bool caret_name(nav_ctx* n, nav_name* out)
{
	txt_buffer* buf = rt_doc_buffer(n->doc);
	const size_t lines = txt_buffer_line_count(buf);
	const txt_location pos = txt_buffer_cursor(buf);
	if (lines == 0 || pos.y < 0 || (size_t)pos.y >= lines) return false;
	const txt_selection sel = txt_buffer_word_selection(buf, pos, false);
	if (sel.start.y != sel.end.y || sel.end.x <= sel.start.x) return false;
	const dd_string line = txt_buffer_line(buf, (size_t)pos.y);
	if (sel.end.x > (int32_t)line.len) return false;
	const dd_string word = ld_string_sub(line, (size_t)sel.start.x, (size_t)(sel.end.x - sel.start.x));
	const uint8_t first = word.p[0];
	if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_' || first >= 0x80))
		return false;
	out->word = word;
	return rt_qualifier_before(line, (size_t)sel.start.x, &out->member, n->scratch, &out->qualifier) == DD_OK;
}

// ---- Where a name leads: the resolver, then the folder ------------------------------------------------------------------------

bool rt_resolve_indexed_link(const rt_resolve_env* env, dd_string path, uint32_t line, uint32_t column, dd_string word,
                             rt_resolution* out)
{
	const rt_language lang = rt_code_language_of(path);
	const rt_resolve_index* index = &env->index;
	rt_symbol_view symbols = {0};
	if (lang == RT_LANG_NONE || lang == RT_LANG_CPP || index->find(index->ctx, word, env->scratch, &symbols) != DD_OK)
		return false;
	const rt_symbol* target = NULL;
	for (size_t i = 0; i < symbols.len; ++i)
	{
		const rt_symbol* s = &symbols.p[i];
		if ((s->flags & RT_SYMBOL_DEFINITION) == 0 || index->language(index->ctx, s->file) != lang) continue;
		if (target != NULL) return false;
		if (s->line == line && s->column == column && rt_path_compare(path, index->file_path(index->ctx, s->file)) == 0)
			return false;
		target = s;
	}
	if (target == NULL) return false;
	const rt_symbol_kind kind = (rt_symbol_kind)target->kind;
	if (kind != RT_SYM_FUNCTION && kind != RT_SYM_CLASS && kind != RT_SYM_STRUCT && kind != RT_SYM_UNION &&
	    kind != RT_SYM_ENUM && kind != RT_SYM_TRAIT && kind != RT_SYM_INTERFACE && kind != RT_SYM_TYPE_ALIAS &&
	    kind != RT_SYM_DELEGATE)
		return false;
	*out = (rt_resolution){.found = RT_RESOLVE_VISIBLE, .candidates = {target, 1}};
	return true;
}

static bool resolve_at(nav_ctx* n, const uint32_t line, const uint32_t column, dd_string word, rt_resolution* res)
{
	if (newest_index(n->app) == NULL) return false;
	if (rt_code_language_of(n->path) != RT_LANG_CPP)
		return rt_resolve_indexed_link(&n->env, n->path, line, column, word, res);
	uint32_t file = 0;
	if (!ix_find_file(n, n->path, &file)) return false;
	return rt_resolve_at(&n->env, file, line, column, res) == DD_OK;
}

// The score of a candidate for the document it was asked from (cpp's rank_candidates).
static int32_t score_of(const nav_ctx* n, const rt_symbol* s, const bool has_current, const uint32_t current,
                        const rt_language lang, const bool has_repo, const dd_string repo)
{
	int32_t value = 0;
	if (lang != RT_LANG_NONE && ix_language(n, s->file) == lang) value += 16;
	if (has_repo && rt_path_contains(repo, ix_file_path(n, s->file))) value += 6;
	if ((s->flags & RT_SYMBOL_DEFINITION) != 0) value += 8;
	if (has_current && s->file == current) value += 4;
	if ((s->flags & RT_SYMBOL_ALTERNATIVE_BRANCH) != 0) value -= 2;
	if (s->kind == RT_SYM_VARIABLE) value -= 1;
	return value;
}

// Score first (higher first), then the file's path, its line and its column.
static bool scored_before(const nav_ctx* n, const nav_scored* a, const nav_scored* b)
{
	if (a->score != b->score) return a->score > b->score;
	const int32_t order = nav_icmp(ix_file_path(n, a->sym.file), ix_file_path(n, b->sym.file));
	if (order != 0) return order < 0;
	if (a->sym.line != b->sym.line) return a->sym.line < b->sym.line;
	return a->sym.column < b->sym.column;
}

// A stable merge sort: candidates that compare equal keep the order the index gave them (cpp's stable_sort).
static void sort_scored(const nav_ctx* n, nav_scored* items, nav_scored* tmp, const size_t count)
{
	for (size_t width = 1; width < count; width *= 2)
	{
		for (size_t lo = 0; lo < count; lo += 2 * width)
		{
			const size_t mid = lo + width < count ? lo + width : count;
			const size_t hi = lo + 2 * width < count ? lo + 2 * width : count;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi)
			{
				if (scored_before(n, &items[j], &items[i])) tmp[k++] = items[j++];
				else tmp[k++] = items[i++];
			}
			while (i < mid) tmp[k++] = items[i++];
			while (j < hi) tmp[k++] = items[j++];
		}
		memcpy(items, tmp, count * sizeof *items);
	}
}

// Ranks the candidates for the document the go-to started in (cpp's rank_candidates).
static void rank_symbols(const nav_ctx* n, rt_symbol* syms, const size_t count, dd_arena* scratch)
{
	if (count < 2) return;
	uint32_t current = 0;
	const bool has_current = ix_find_file(n, n->path, &current);
	const rt_language lang = rt_code_language_of(n->path);
	rt_repo repo;
	memset(&repo, 0, sizeof repo);
	const bool has_repo = rt_workspace_repo_of(n->path, &repo);
	nav_scored* items = dd_arena_array(scratch, count * 2, sizeof(nav_scored), _Alignof(nav_scored));
	if (items == NULL) return;
	nav_scored* tmp = items + count;
	for (size_t i = 0; i < count; ++i)
	{
		items[i].sym = syms[i];
		items[i].score = score_of(n, &syms[i], has_current, current, lang, has_repo, repo.path);
	}
	sort_scored(n, items, tmp, count);
	for (size_t i = 0; i < count; ++i) syms[i] = items[i].sym;
}

// Keeps the candidates the qualifier names, or the class members when the name follows . or -> and the folder has any (cpp's
// filter_candidates). Returns how many are kept, in place.
static size_t filter_symbols(const nav_ctx* n, rt_symbol* syms, const size_t count, const nav_name* name)
{
	if (newest_index(n->app) == NULL) return count;
	size_t kept = 0;
	if (name->qualifier.len != 0)
	{
		for (size_t i = 0; i < count; ++i)
			if (rt_scope_matches(ix_name(n, syms[i].scope), name->qualifier)) syms[kept++] = syms[i];
		return kept;
	}
	if (name->member)
	{
		bool any = false;
		for (size_t i = 0; i < count && !any; ++i) any = rt_resolve_class_scope(&n->env, ix_name(n, syms[i].scope));
		if (any)
		{
			for (size_t i = 0; i < count; ++i)
				if (rt_resolve_class_scope(&n->env, ix_name(n, syms[i].scope))) syms[kept++] = syms[i];
			return kept;
		}
	}
	return count;
}

// The declarations of the name anywhere in the folder, filtered and ranked, in scratch.
static dd_status collect(nav_ctx* n, const nav_name* name, rt_symbol** out, size_t* count)
{
	rt_symbol_view all = {NULL, 0};
	const dd_status status = ix_find(n, name->word, n->scratch, &all);
	if (status != DD_OK) return status;
	rt_symbol* syms = dd_arena_array(n->scratch, all.len == 0 ? 1 : all.len, sizeof(rt_symbol), _Alignof(rt_symbol));
	if (syms == NULL) return DD_NO_MEMORY;
	const rt_language lang = rt_code_language_of(n->path);
	size_t matching = 0;
	for (size_t i = 0; i < all.len; ++i)
		if (lang == RT_LANG_CPP || ix_language(n, all.p[i].file) == lang) syms[matching++] = all.p[i];
	const size_t kept = filter_symbols(n, syms, matching, name);
	rank_symbols(n, syms, kept, n->scratch);
	*out = syms;
	*count = kept;
	return DD_OK;
}

// ---- The cycle of a repeat press -----------------------------------------------------------------------------------------------

// Starts a new cycle: the word and the candidates are copied into the jump arena, which the last cycle's text gives way to.
static void cycle_store(nav_ctx* n, const dd_string word, const rt_symbol* found, const size_t count,
                        const rt_resolve_basis basis)
{
	rt_resolve_state* st = n->st;
	dd_arena_restore(&st->jump_arena, st->jump_base);
	memset(&st->jump, 0, sizeof st->jump);
	st->jump.word = nav_copy(&st->jump_arena, word);
	rt_symbol* copy = dd_arena_array(&st->jump_arena, count, sizeof(rt_symbol), _Alignof(rt_symbol));
	if (copy != NULL && count != 0) memcpy(copy, found, count * sizeof *copy);
	st->jump.found = copy;
	st->jump.count = copy != NULL ? count : 0;
	st->jump.basis = basis;
	st->jump.next = 0;
}

// The key that shows the next candidate: the Go to Definition command's first key, or the words without one (cpp's go_to_candidate).
static dd_string next_key_text(nav_ctx* n)
{
	size_t count = 0;
	const ui_command* table = rt_cmd_table(&count);
	dd_string keys = nav_empty();
	if (table != NULL && (size_t)RT_CMD_NAV_GO_TO_DEFINITION < count)
	{
		uint8_t storage[128];
		keys = nav_copy(n->scratch, ui_command_keys_text(&table[RT_CMD_NAV_GO_TO_DEFINITION],
		                                                 ld_slice_u8_make(storage, sizeof storage)));
	}
	if (keys.len == 0) return dd_string_cstr("Go to Definition again for the next");
	return nav_cat(n->scratch, 3, dd_string_cstr("press "), keys, dd_string_cstr(" for the next"));
}

// "kind qualified name — file(line)", as cpp's describe_symbol.
static dd_string describe(nav_ctx* n, const rt_symbol* s)
{
	return nav_cat(n->scratch, 8, rt_index_kind_name((uint8_t)s->kind), dd_string_cstr(" "),
	               rt_resolve_qualified(&n->env, s), dd_string_cstr(" " NAV_EM_DASH " "),
	               rt_path_leaf(ix_file_path(n, s->file)), dd_string_cstr("("),
	               nav_num(n->scratch, (uint64_t)s->line + 1u), dd_string_cstr(")"));
}

// Opens the declaration and selects the name (cpp's go_to_symbol): the file must exist, and the message is set once it is open.
static void go_to_symbol(nav_ctx* n, const rt_symbol* s, const dd_string message)
{
	const dd_string path = ix_file_path(n, s->file);
	if (path.len == 0 || !path_exists(path)) return;
	const dd_string name = ix_name(n, s->name);
	(void)rt_flow_open_range(path, (int32_t)s->line, (int32_t)s->column, (int32_t)name.len);
	rt_chrome_set_message(message);
}

// Goes to candidate which of the cycle (cpp's go_to_candidate): the cycle moves on, the place is recorded, the name is selected.
static dd_status go_to_candidate(nav_ctx* n, const size_t which, const bool guessed)
{
	rt_resolve_state* st = n->st;
	rt_resolve_jump* jump = &st->jump;
	if (which >= jump->count) return DD_NOT_FOUND;
	jump->next = which + 1;
	const rt_symbol* target = &jump->found[which];
	const dd_string name = ix_name(n, target->name);
	jump->path = nav_copy(&st->jump_arena, ix_file_path(n, target->file));
	jump->line = target->line;
	jump->column = target->column + (uint32_t)name.len;
	rt_flow_record();
	dd_string message = describe(n, target);
	if (jump->count > 1)
	{
		message = nav_cat(n->scratch, 7, nav_num(n->scratch, (uint64_t)which + 1u), dd_string_cstr(" of "),
		                  nav_num(n->scratch, (uint64_t)jump->count), dd_string_cstr(": "), message,
		                  dd_string_cstr(" " NAV_EM_DASH " "), next_key_text(n));
	}
	if (guessed)
	{
		message = nav_cat(n->scratch, 2, message,
		                  dd_string_cstr(" " NAV_MIDDLE_DOT " a guess: nothing this file includes declares it"));
	}
	go_to_symbol(n, target, message);
	return DD_OK;
}

// ---- The go-to ----------------------------------------------------------------------------------------------------------------

// What the resolver's answer says (cpp's go_to_resolution): a local is selected in its function, a declaration with no other
// candidate lists its references, and a name the file cannot see is a message.
static dd_status by_resolution(nav_ctx* n, const dd_string word, const rt_resolution* res, const dd_string qualifier)
{
	if (res->found == RT_RESOLVE_LOCAL)
	{
		if (res->at_declaration)
		{
			rt_chrome_set_message(nav_cat(n->scratch, 3, dd_string_cstr("'"), word,
			                              dd_string_cstr("' is declared here, in the function it belongs to.")));
			return DD_NOT_FOUND;
		}
		rt_flow_record();
		const dd_status status = rt_flow_open_range(n->path, (int32_t)res->local_line, (int32_t)res->local_column,
		                                            (int32_t)word.len);
		rt_chrome_set_message(
			nav_cat(n->scratch, 5, dd_string_cstr("'"), word, dd_string_cstr("' is declared here, on line "),
		            nav_num(n->scratch, (uint64_t)res->local_line + 1u), dd_string_cstr(" of its function.")));
		return status;
	}
	if (res->candidates.len == 0)
	{
		if (res->at_declaration)
		{
			rt_searchview_show(word, RT_SEARCH_REFS, false);
			rt_chrome_set_message(
				nav_cat(n->scratch, 3, dd_string_cstr("Finding references to '"), word, dd_string_cstr("'...")));
			return DD_OK;
		}
		rt_searchview_show(word, RT_SEARCH_WORD, false);
		if (nav_is_std(qualifier))
			rt_chrome_set_message(nav_cat(n->scratch, 4, qualifier, dd_string_cstr("::"), word,
			                              dd_string_cstr(" is in the C++ standard library — searching files.")));
		else
			rt_chrome_set_message(nav_cat(n->scratch, 3, dd_string_cstr("No declaration of '"), word,
			                              dd_string_cstr("' — searching files.")));
		return DD_OK;
	}
	cycle_store(n, word, res->candidates.p, res->candidates.len, res->found);
	return go_to_candidate(n, 0, res->found == RT_RESOLVE_GUESSED);
}

// The folder's declarations of the name, when the resolver answers nothing (cpp's fallback in go_to_definition).
static dd_status fallback(nav_ctx* n, const nav_name* name)
{
	n->st->jump.count = 0;
	const dd_string spelled = name->qualifier.len == 0
	                              ? name->word
	                              : nav_cat(n->scratch, 3, name->qualifier, dd_string_cstr("::"), name->word);
	rt_symbol* found = NULL;
	size_t count = 0;
	dd_status status = collect(n, name, &found, &count);
	if (status == DD_OK && count == 0 && rt_code_language_of(n->path) == RT_LANG_CPP &&
	    index_external_headers(n, n->path, document_text(n)))
		status = collect(n, name, &found, &count);
	if (status != DD_OK) return status;
	if (count == 0)
	{
		rt_searchview_show(name->word, RT_SEARCH_WORD, false);
		if (nav_is_std(name->qualifier))
			rt_chrome_set_message(
				nav_cat(n->scratch, 2, spelled, dd_string_cstr(" is in the C++ standard library — searching files.")));
		else
			rt_chrome_set_message(nav_cat(n->scratch, 3, dd_string_cstr("No declaration of '"), spelled,
			                              dd_string_cstr("' — searching files.")));
		return DD_OK;
	}
	cycle_store(n, name->word, found, count, RT_RESOLVE_VISIBLE);
	return go_to_candidate(n, 0, false);
}

// cpp's go_to_definition from the caret: an #include opens, a name is resolved where it is written, and a name the resolver does not
// know is looked for in the folder or searched in files. A repeat press where the last go-to landed takes the next of its candidates.
static dd_status go_to(nav_ctx* n, bool link_only)
{
	rt_resolve_state* st = n->st;
	const nav_include include = rt_code_language_of(n->path) == RT_LANG_CPP ? open_include_at_caret(n)
	                                                                        : NAV_INCLUDE_NONE;
	if (include == NAV_INCLUDE_OPENED) return DD_OK;
	if (include == NAV_INCLUDE_MISSING) return DD_NOT_FOUND;
	nav_name name;
	memset(&name, 0, sizeof name);
	if (!caret_name(n, &name))
	{
		rt_chrome_set_message(dd_string_cstr("Put the caret on a name first."));
		return DD_NOT_FOUND;
	}
	if (newest_index(n->app) == NULL)
	{
		rt_searchview_show(name.word, RT_SEARCH_WORD, false);
		rt_chrome_set_message(
			nav_cat(n->scratch, 3, dd_string_cstr("Searching files for '"), name.word, dd_string_cstr("'...")));
		return DD_OK;
	}
	ext_reset(st, rt_flow_root());
	(void)rt_cparse_request();
	env_build(n, tables_of(st, newest_index(n->app)), home_of(n));
	txt_buffer* buf = rt_doc_buffer(n->doc);
	const txt_location pos = txt_buffer_cursor(buf);
	const rt_resolve_jump* jump = &st->jump;
	if (!link_only && jump->count > 1 && dd_string_eq(name.word, jump->word) && dd_string_eq(n->path, jump->path) &&
	    pos.x == (int32_t)jump->column && pos.y == (int32_t)jump->line)
		return go_to_candidate(n, jump->next % jump->count, jump->basis == RT_RESOLVE_GUESSED);
	st->jump.next = 0;
	const txt_selection sel = txt_buffer_word_selection(buf, pos, false);
	rt_resolution res;
	memset(&res, 0, sizeof res);
	if (resolve_at(n, (uint32_t)pos.y, (uint32_t)sel.start.x, name.word, &res))
	{
		// Not in the folder, perhaps in a header compile_commands.json reaches: indexed as it is asked for, and resolved again
		if (!link_only && res.found != RT_RESOLVE_LOCAL && res.candidates.len == 0 && !res.at_declaration &&
		    index_external_headers(n, n->path, document_text(n)))
		{
			memset(&res, 0, sizeof res);
			if (!resolve_at(n, (uint32_t)pos.y, (uint32_t)sel.start.x, name.word, &res)) return DD_NOT_FOUND;
		}
		return by_resolution(n, name.word, &res, name.qualifier);
	}
	if (link_only)
	{
		rt_searchview_show(name.word, RT_SEARCH_WORD, false);
		rt_chrome_set_message(
			nav_cat(n->scratch, 3, dd_string_cstr("Searching files for '"), name.word, dd_string_cstr("'...")));
		return DD_OK;
	}
	return fallback(n, &name);
}

// The F12 flow's state: the arenas are made on the first go-to and kept for the program's life.
static void state_ready(rt_resolve_state* st)
{
	if (st->ready) return;
	dd_arena_init_growable(&st->scratch, rt_alloc(), 64 * 1024);
	dd_arena_init_growable(&st->jump_arena, rt_alloc(), 16 * 1024);
	st->jump_base = dd_arena_save(&st->jump_arena);
	st->ready = true;
}

static dd_string link_description(nav_ctx* n, const rt_resolution* r, dd_string name)
{
	if (r->found == RT_RESOLVE_LOCAL)
	{
		return nav_cat(n->scratch, 4, dd_string_cstr("Go to local "), name, dd_string_cstr(" " NAV_MIDDLE_DOT " line "),
		               nav_num(n->scratch, (uint64_t)r->local_line + 1));
	}
	if (r->candidates.len == 0)
	{
		return nav_cat(n->scratch, 2, dd_string_cstr("Find references to "), name);
	}
	const rt_symbol* symbol = &r->candidates.p[0];
	const char* prefix = !r->at_declaration                            ? "Go to "
	                     : (symbol->flags & RT_SYMBOL_DEFINITION) != 0 ? "Go to its definition, "
	                                                                   : "Go to its declaration, ";
	dd_string text = nav_cat(n->scratch, 8, dd_string_cstr(prefix), rt_index_kind_name((uint8_t)symbol->kind),
	                         dd_string_cstr(" "), rt_resolve_qualified(&n->env, symbol),
	                         dd_string_cstr(" " NAV_MIDDLE_DOT " "), rt_path_leaf(ix_file_path(n, symbol->file)),
	                         dd_string_cstr(":"), nav_num(n->scratch, (uint64_t)symbol->line + 1));
	if (r->candidates.len > 1)
	{
		text = nav_cat(n->scratch, 4, text, dd_string_cstr(" (1 of "), nav_num(n->scratch, (uint64_t)r->candidates.len),
		               dd_string_cstr(")"));
	}
	if (r->found == RT_RESOLVE_GUESSED)
	{
		text = nav_cat(n->scratch, 2, text,
		               dd_string_cstr(" " NAV_MIDDLE_DOT " a guess: nothing this file includes declares it"));
	}
	return text;
}

static bool link_in_line(nav_ctx* n, const txt_buffer* buffer, dd_string line, txt_location at, txt_selection* range,
                         bool* passive, dd_string* description)
{
	*passive = false;
	dd_string include;
	bool angled;
	const bool cpp = rt_code_language_of(n->path) == RT_LANG_CPP;
	if (cpp && rt_cmake_include_directive(line, &include, &angled))
	{
		const size_t start = (size_t)(include.p - line.p);
		const size_t end = start + include.len;
		if ((size_t)at.x >= start && (size_t)at.x < end)
		{
			*range = (txt_selection){{(int32_t)start, at.y}, {(int32_t)end, at.y}};
			dd_string target = {0};
			if (resolve_include_name(n, include, angled, &target) != DD_OK || target.len == 0)
			{
				return false;
			}
			*description = nav_cat(n->scratch, 2, dd_string_cstr("Open "), rt_path_leaf(target));
			return true;
		}
	}

	const txt_selection word = txt_buffer_word_selection(buffer, at, false);
	if (word.start.y != at.y || word.end.y != at.y || word.start.x < 0 || word.start.x > at.x || word.end.x <= at.x ||
	    (size_t)word.end.x > line.len)
	{
		return false;
	}
	*range = word;
	const dd_string name = ld_string_sub(line, (size_t)word.start.x, (size_t)(word.end.x - word.start.x));
	const uint8_t first = name.p[0];
	if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_' || first >= 0x80))
	{
		return false;
	}
	if (cpp)
	{
		rt_lexer lexer;
		rt_lex_init(&lexer, line);
		rt_token token;
		while (rt_lex_next(&lexer, &token) && token.offset <= (uint32_t)at.x)
		{
			if ((uint32_t)at.x - token.offset < token.length && token.kind != RT_TOK_IDENTIFIER)
			{
				return false;
			}
		}
	}
	const dd_block* index = newest_index(n->app);
	if (index != NULL)
	{
		env_build(n, tables_of(n->st, index), home_of(n));
		rt_resolution resolved = {0};
		const bool has = resolve_at(n, (uint32_t)at.y, (uint32_t)word.start.x, name, &resolved);
		if (has && resolved.found == RT_RESOLVE_LOCAL && resolved.at_declaration)
		{
			return false;
		}
		const bool found = has && !resolved.ambiguous && resolved.found != RT_RESOLVE_NONE &&
		                   (resolved.found == RT_RESOLVE_LOCAL
		                        ? !resolved.at_declaration
		                        : resolved.at_declaration || resolved.candidates.len != 0);
		if (found)
		{
			*description = link_description(n, &resolved, name);
			return true;
		}
	}
	*passive = true;
	*description = nav_cat(n->scratch, 3, dd_string_cstr("Search files for '"), name, dd_string_cstr("'"));
	return true;
}

static bool link_cache_current(const rt_app* app, const rt_resolve_link_cache* cache, const txt_buffer* buffer)
{
	return cache->buffer == buffer && cache->index == newest_index(app) && cache->document_clock == app->docs.clock &&
	       cache->revision == txt_buffer_revision(buffer) && cache->overlay == app->symbols.symbols &&
	       cache->index_generation == app->index.generation && cache->symbols_generation == app->symbols.generation;
}

bool rt_resolve_link_at(const txt_buffer* buffer, txt_location at, txt_selection* range, bool* passive)
{
	if (passive != NULL) *passive = false;
	rt_app* app = rt_state();
	rt_doc* doc = rt_docs_active(&app->docs);
	const dd_block* index = newest_index(app);
	if (doc == NULL || buffer != rt_doc_buffer(doc) || at.y < 0 || (size_t)at.y >= txt_buffer_line_count(buffer) ||
	    at.x < 0)
	{
		return false;
	}
	const dd_string path = rt_doc_path(doc);
	const dd_string line = txt_buffer_line(buffer, (size_t)at.y);
	if ((size_t)at.x >= line.len || rt_code_language_of(path) == RT_LANG_NONE)
	{
		return false;
	}
	rt_resolve_state* st = &app->resolve;
	rt_resolve_link_cache* cache = &st->link;
	const uint64_t key = rt_path_key(path);
	const uint64_t revision = txt_buffer_revision(buffer);
	if (cache->path_key == key && link_cache_current(app, cache, buffer) && cache->range.start.y == at.y &&
	    at.x >= cache->range.start.x && at.x < cache->range.end.x)
	{
		*range = cache->range;
		if (passive != NULL) *passive = cache->passive;
		return cache->found;
	}

	state_ready(st);
	const dd_arena_mark mark = dd_arena_save(&st->scratch);
	nav_ctx n = {.app = app, .st = st, .scratch = &st->scratch, .doc = doc, .path = path};
	txt_selection tested = {at, {at.x + 1, at.y}};
	bool is_passive = false;
	dd_string description = {0};
	const bool found = link_in_line(&n, buffer, line, at, &tested, &is_passive, &description);
	*cache = (rt_resolve_link_cache){.buffer = buffer,
	                                 .path_key = key,
	                                 .document_clock = app->docs.clock,
	                                 .revision = revision,
	                                 .index = index,
	                                 .overlay = app->symbols.symbols,
	                                 .index_generation = app->index.generation,
	                                 .symbols_generation = app->symbols.generation,
	                                 .range = tested,
	                                 .found = found,
	                                 .passive = is_passive};
	const size_t max = description.len < sizeof cache->description ? description.len : sizeof cache->description;
	size_t len = max;
	while (len != 0 && len < description.len && txt_utf8_is_continuation(description.p[len])) --len;
	if (len != 0)
	{
		memcpy(cache->description, description.p, len);
		cache->description_len = len;
	}
	dd_arena_restore(&st->scratch, mark);
	*range = tested;
	if (passive != NULL) *passive = is_passive;
	return found;
}

dd_string rt_resolve_link_description(const txt_buffer* buffer)
{
	const rt_app* app = rt_state();
	const rt_resolve_link_cache* cache = &app->resolve.link;
	return link_cache_current(app, cache, buffer) ? ld_string_make(cache->description, cache->description_len)
	                                              : (dd_string){0};
}

static dd_status navigate_at_caret(bool link_only)
{
	rt_app* app = rt_state();
	rt_resolve_state* st = &app->resolve;
	rt_doc* doc = rt_docs_active(&app->docs);
	if (doc == NULL) return DD_NOT_FOUND;
	const dd_string path = rt_doc_path(doc);
	// cpp's can_navigate_cpp: the text has the keyboard in the editor, the document is text, and its file is a source
	if (app->flow.focus != RT_FOCUS_TEXT || app->flow.mode.content != RT_VIEW_EDIT_TEXT ||
	    rt_doc_encoding(doc) == RT_ENC_BINARY || rt_code_language_of(path) == RT_LANG_NONE)
		return DD_NOT_FOUND;
	state_ready(st);
	nav_ctx n;
	memset(&n, 0, sizeof n);
	n.app = app;
	n.st = st;
	n.scratch = &st->scratch;
	n.doc = doc;
	n.path = path;
	const dd_arena_mark mark = dd_arena_save(&st->scratch);
	const dd_status status = go_to(&n, link_only);
	dd_arena_restore(&st->scratch, mark);
	return status;
}

dd_status rt_resolve_definition_at_caret(void)
{
	return navigate_at_caret(false);
}

dd_status rt_resolve_follow_link(void)
{
	return navigate_at_caret(true);
}

void rt_resolve_stop(void)
{
	rt_resolve_state* st = &rt_state()->resolve;
	if (st->ready)
	{
		dd_arena_free(&st->scratch);
		dd_arena_free(&st->jump_arena);
	}
	if (st->external.ready) dd_arena_free(&st->external.arena);
	memset(st, 0, sizeof *st);
}
