// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The text, the scanner and the line changes of the review signals (review_signals.cpp's scan, compare_lines
// and their helpers). Each text is scanned once into its lines, its code without comments and string contents, and its
// comments and string contents.

#include "rt_sig_internal.h"

#include "libdesktop/text/compare.h"
#include "rt_diff.h"
#include "rt_index.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

void rt_sig_array_init(rt_sig_array* a, size_t elem, size_t align)
{
	a->items = NULL;
	a->len = 0;
	a->cap = 0;
	a->elem = elem;
	a->align = align;
}

bool rt_sig_array_reserve(dd_arena* arena, rt_sig_array* a, size_t count)
{
	if (count <= a->cap)
	{
		return true;
	}
	size_t cap = a->cap == 0 ? 16 : a->cap;
	while (cap < count)
	{
		cap *= 2;
	}
	size_t old_bytes = 0;
	size_t new_bytes = 0;
	if (!dd_mul_size(a->cap, a->elem, &old_bytes) || !dd_mul_size(cap, a->elem, &new_bytes))
	{
		return false;
	}
	void* items = dd_arena_grow(arena, a->items, old_bytes, new_bytes, a->align);
	if (items == NULL)
	{
		return false;
	}
	a->items = items;
	a->cap = cap;
	return true;
}

bool rt_sig_array_append(dd_arena* arena, rt_sig_array* a, const void* items, size_t count)
{
	size_t need = 0;
	size_t bytes = 0;
	if (!dd_add_size(a->len, count, &need) || !dd_mul_size(count, a->elem, &bytes))
	{
		return false;
	}
	if (!rt_sig_array_reserve(arena, a, need))
	{
		return false;
	}
	if (bytes != 0)
	{
		memcpy((uint8_t*)a->items + a->len * a->elem, items, bytes);
	}
	a->len = need;
	return true;
}

bool rt_sig_array_push(dd_arena* arena, rt_sig_array* a, const void* item)
{
	return rt_sig_array_append(arena, a, item, 1);
}

dd_view_u8 rt_sig_array_view(const rt_sig_array* a)
{
	dd_view_u8 v;
	v.p = (const uint8_t*)a->items;
	v.len = a->len * a->elem;
	return v;
}

void rt_sig_text_begin(rt_sig_text* t, dd_arena* arena)
{
	t->arena = arena;
	t->failed = false;
	rt_sig_array_init(&t->bytes, 1, 1);
}

void rt_sig_text_add(rt_sig_text* t, dd_string s)
{
	if (s.len != 0 && !rt_sig_array_append(t->arena, &t->bytes, s.p, s.len))
	{
		t->failed = true;
	}
}

void rt_sig_text_int(rt_sig_text* t, int64_t value)
{
	char buf[32];
	const int32_t n = snprintf(buf, sizeof buf, "%" PRId64, value);
	if (n > 0)
	{
		rt_sig_text_add(t, ld_string_make((const uint8_t*)buf, (size_t)n));
	}
}

void rt_sig_text_counted(rt_sig_text* t, size_t n, dd_string noun)
{
	rt_sig_text_int(t, (int64_t)n);
	rt_sig_text_add(t, dd_string_cstr(" "));
	rt_sig_text_add(t, noun);
	if (n != 1)
	{
		rt_sig_text_add(t, dd_string_cstr("s"));
	}
}

dd_string rt_sig_text_end(const rt_sig_text* t)
{
	return ld_string_make((const uint8_t*)t->bytes.items, t->bytes.len);
}

dd_string rt_sig_trim(dd_string s)
{
	size_t b = 0;
	size_t e = s.len;
	while (b < e && rt_sig_is_space(s.p[b]))
	{
		++b;
	}
	while (e > b && rt_sig_is_space(s.p[e - 1]))
	{
		--e;
	}
	return rt_sig_sub(s, b, e);
}

dd_string rt_sig_sub(dd_string s, size_t from, size_t to)
{
	if (from > s.len)
	{
		from = s.len;
	}
	if (to > s.len)
	{
		to = s.len;
	}
	if (to <= from)
	{
		return (dd_string){0};
	}
	return ld_string_sub(s, from, to - from);
}

size_t rt_sig_ifind(dd_string text, dd_string needle, size_t from)
{
	if (needle.len == 0 || text.len < needle.len)
	{
		return SIZE_MAX;
	}
	for (size_t i = from; i + needle.len <= text.len; ++i)
	{
		size_t k = 0;
		while (k < needle.len && rt_sig_lower_of(text.p[i + k]) == needle.p[k])
		{
			++k;
		}
		if (k == needle.len)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

bool rt_sig_istarts_with(dd_string text, dd_string lower_prefix)
{
	return text.len >= lower_prefix.len && rt_sig_ifind(rt_sig_sub(text, 0, lower_prefix.len), lower_prefix, 0) == 0;
}

bool rt_sig_iends_with(dd_string text, dd_string lower_suffix)
{
	return text.len >= lower_suffix.len &&
	       rt_sig_ifind(rt_sig_sub(text, text.len - lower_suffix.len, text.len), lower_suffix, 0) == 0;
}

bool rt_sig_starts_with(dd_string text, dd_string prefix)
{
	return prefix.len <= text.len && (prefix.len == 0 || memcmp(text.p, prefix.p, prefix.len) == 0);
}

bool rt_sig_ends_with(dd_string text, dd_string suffix)
{
	return suffix.len <= text.len &&
	       (suffix.len == 0 || memcmp(text.p + (text.len - suffix.len), suffix.p, suffix.len) == 0);
}

bool rt_sig_equal(dd_string a, dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

bool rt_sig_iequal(dd_string a, dd_string b)
{
	return txt_icmp(a, b) == 0;
}

size_t rt_sig_find(dd_string text, dd_string pattern, size_t from)
{
	if (pattern.len == 0)
	{
		return from <= text.len ? from : SIZE_MAX;
	}
	if (text.len < pattern.len)
	{
		return SIZE_MAX;
	}
	for (size_t i = from; i + pattern.len <= text.len; ++i)
	{
		if (text.p[i] == pattern.p[0] && memcmp(text.p + i, pattern.p, pattern.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

size_t rt_sig_find_byte(dd_string text, uint8_t c, size_t from)
{
	for (size_t i = from; i < text.len; ++i)
	{
		if (text.p[i] == c)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

size_t rt_sig_rfind_byte(dd_string text, uint8_t c)
{
	for (size_t i = text.len; i-- > 0;)
	{
		if (text.p[i] == c)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

size_t rt_sig_find_token(dd_string text, dd_string pattern, size_t from)
{
	for (size_t at = rt_sig_find(text, pattern, from); at != SIZE_MAX; at = rt_sig_find(text, pattern, at + 1))
	{
		if (!rt_sig_is_ident(pattern.p[0]) || at == 0 || !rt_sig_is_ident(text.p[at - 1]))
		{
			return at;
		}
	}
	return SIZE_MAX;
}

size_t rt_sig_find_word(dd_string text, dd_string word, size_t from)
{
	for (size_t at = rt_sig_find_token(text, word, from); at != SIZE_MAX; at = rt_sig_find_token(text, word, at + 1))
	{
		if (at + word.len >= text.len || !rt_sig_is_ident(text.p[at + word.len]))
		{
			return at;
		}
	}
	return SIZE_MAX;
}

bool rt_sig_ends_with_word(dd_string text, dd_string word)
{
	return rt_sig_ends_with(text, word) && (text.len == word.len || !rt_sig_is_ident(text.p[text.len - word.len - 1]));
}

int32_t rt_sig_count_tokens(dd_string code, dd_view_string patterns, bool whole_word)
{
	int32_t count = 0;
	for (size_t pi = 0; pi < patterns.len; ++pi)
	{
		const dd_string p = patterns.p[pi];
		for (size_t at = rt_sig_find_token(code, p, 0); at != SIZE_MAX; at = rt_sig_find_token(code, p, at + p.len))
		{
			const size_t end = at + p.len;
			if (whole_word && rt_sig_is_alnum(p.p[p.len - 1]) && end < code.len && rt_sig_is_alpha(code.p[end]))
			{
				continue;
			}
			++count;
		}
	}
	return count;
}

dd_string rt_sig_first_token(dd_string code, dd_view_string patterns)
{
	for (size_t pi = 0; pi < patterns.len; ++pi)
	{
		const dd_string p = patterns.p[pi];
		if (rt_sig_find_token(code, p, 0) != SIZE_MAX)
		{
			return p;
		}
	}
	return (dd_string){0};
}

bool rt_sig_one_of(dd_string word, dd_view_string words)
{
	for (size_t i = 0; i < words.len; ++i)
	{
		if (rt_sig_iequal(word, words.p[i]))
		{
			return true;
		}
	}
	return false;
}

static size_t sig_last_separator(dd_string path)
{
	for (size_t i = path.len; i-- > 0;)
	{
		if (path.p[i] == '/' || path.p[i] == '\\')
		{
			return i;
		}
	}
	return SIZE_MAX;
}

dd_string rt_sig_file_name_of(dd_string path)
{
	const size_t sep = sig_last_separator(path);
	return sep == SIZE_MAX ? path : rt_sig_sub(path, sep + 1, path.len);
}

dd_string rt_sig_folder_of(dd_string path)
{
	const size_t sep = sig_last_separator(path);
	return sep == SIZE_MAX ? (dd_string){0} : rt_sig_sub(path, 0, sep);
}

dd_string rt_sig_extension_of(dd_string name)
{
	const size_t dot = rt_sig_rfind_byte(name, '.');
	return dot == SIZE_MAX ? (dd_string){0} : rt_sig_sub(name, dot + 1, name.len);
}

bool rt_sig_looks_like_test(dd_string path)
{
	const dd_string name = rt_sig_file_name_of(path);
	return rt_sig_ifind(name, dd_string_cstr("test"), 0) != SIZE_MAX ||
	       rt_sig_ifind(path, dd_string_cstr("/tests/"), 0) != SIZE_MAX ||
	       rt_sig_ifind(path, dd_string_cstr("/test/"), 0) != SIZE_MAX ||
	       rt_sig_istarts_with(path, dd_string_cstr("tests/")) || rt_sig_istarts_with(path, dd_string_cstr("test/")) ||
	       rt_sig_ifind(name, dd_string_cstr("_spec."), 0) != SIZE_MAX ||
	       rt_sig_ifind(name, dd_string_cstr(".spec."), 0) != SIZE_MAX;
}

size_t rt_sig_skip_space(dd_string code, size_t k)
{
	while (k < code.len && rt_sig_is_space(code.p[k]))
	{
		++k;
	}
	return k;
}

size_t rt_sig_match_bracket(dd_string code, size_t open, size_t limit)
{
	const uint8_t o = code.p[open];
	const uint8_t c = o == '(' ? ')' : o == '[' ? ']' : '}';
	int32_t depth = 0;
	const size_t end = limit < code.len ? limit : code.len;
	for (size_t k = open; k < end; ++k)
	{
		if (code.p[k] == o)
		{
			++depth;
		}
		else if (code.p[k] == c && --depth == 0)
		{
			return k;
		}
	}
	return SIZE_MAX;
}

size_t rt_sig_match_open(dd_string code, size_t close, size_t floor)
{
	const uint8_t c = code.p[close];
	const uint8_t o = c == ')' ? '(' : c == ']' ? '[' : '{';
	int32_t depth = 0;
	for (size_t k = close + 1; k-- > floor;)
	{
		if (code.p[k] == c)
		{
			++depth;
		}
		else if (code.p[k] == o && --depth == 0)
		{
			return k;
		}
	}
	return SIZE_MAX;
}

int32_t rt_sig_indent_of(dd_string line)
{
	int32_t indent = 0;
	for (size_t i = 0; i < line.len; ++i)
	{
		if (line.p[i] == ' ')
		{
			++indent;
		}
		else if (line.p[i] == '\t')
		{
			indent += 4;
		}
		else
		{
			break;
		}
	}
	return indent;
}

uint64_t rt_sig_normal_hash(dd_string t)
{
	uint64_t h = UINT64_C(1469598103934665603);
	bool space = false;
	for (size_t i = 0; i < t.len; ++i)
	{
		const uint8_t c = t.p[i];
		if (rt_sig_is_space(c))
		{
			space = true;
			continue;
		}
		if (space)
		{
			h = (h ^ (uint8_t)' ') * UINT64_C(1099511628211);
		}
		space = false;
		h = (h ^ c) * UINT64_C(1099511628211);
	}
	return h;
}

bool rt_sig_normal_equal(dd_string a, dd_string b)
{
	size_t i = 0;
	size_t j = 0;
	while (i < a.len && j < b.len)
	{
		const bool space = rt_sig_is_space(a.p[i]);
		if (space != rt_sig_is_space(b.p[j]))
		{
			return false;
		}
		if (space)
		{
			while (i < a.len && rt_sig_is_space(a.p[i]))
			{
				++i;
			}
			while (j < b.len && rt_sig_is_space(b.p[j]))
			{
				++j;
			}
			continue;
		}
		if (a.p[i++] != b.p[j++])
		{
			return false;
		}
	}
	return i == a.len && j == b.len;
}

dd_string rt_sig_clip(dd_arena* arena, dd_string text, size_t max_bytes)
{
	rt_sig_text t;
	rt_sig_text_begin(&t, arena);
	const dd_string tr = rt_sig_trim(text);
	bool space = false;
	size_t i = 0;
	while (i < tr.len)
	{
		if (rt_sig_is_space(tr.p[i]))
		{
			space = true;
			++i;
			continue;
		}
		size_t e = i;
		while (e < tr.len && !rt_sig_is_space(tr.p[e]))
		{
			++e;
		}
		if (space)
		{
			rt_sig_text_add(&t, dd_string_cstr(" "));
		}
		space = false;
		rt_sig_text_add(&t, rt_sig_sub(tr, i, e));
		i = e;
	}
	dd_string out = rt_sig_text_end(&t);
	if (out.len > max_bytes)
	{
		size_t cut = max_bytes;
		while (cut > 0 && (out.p[cut] & 0xC0) == 0x80)
		{
			--cut;
		}
		out.len = cut;
	}
	return out;
}

rt_sig_kind rt_sig_kind_of(dd_string path)
{
	static const dd_string c_code[] = {DD_STR("go"),     DD_STR("java"),  DD_STR("kt"),   DD_STR("kts"),
	                                   DD_STR("swift"),  DD_STR("scala"), DD_STR("dart"), DD_STR("groovy"),
	                                   DD_STR("gradle"), DD_STR("php"),   DD_STR("zig"),  DD_STR("hlsl"),
	                                   DD_STR("hlsli"),  DD_STR("glsl"),  DD_STR("vert"), DD_STR("frag")};
	static const dd_string c_data[] = {DD_STR("css"),   DD_STR("scss"),  DD_STR("less"),
	                                   DD_STR("proto"), DD_STR("jsonc"), DD_STR("json5")};
	static const dd_string hash_code[] = {DD_STR("sh"),  DD_STR("bash"), DD_STR("zsh"), DD_STR("fish"),
	                                      DD_STR("ps1"), DD_STR("psm1"), DD_STR("rb"),  DD_STR("pl")};
	static const dd_string hash_data[] = {DD_STR("psd1"),          DD_STR("yaml"),        DD_STR("yml"),
	                                      DD_STR("toml"),          DD_STR("cmake"),       DD_STR("conf"),
	                                      DD_STR("cfg"),           DD_STR("ini"),         DD_STR("properties"),
	                                      DD_STR("env"),           DD_STR("mk"),          DD_STR("tf"),
	                                      DD_STR("nix"),           DD_STR("dockerfile"),  DD_STR("gitignore"),
	                                      DD_STR("gitattributes"), DD_STR("editorconfig")};

	rt_sig_kind k;
	k.lang = rt_code_language_of(path);
	k.dia = RT_SIG_DIA_PLAIN;
	k.code = true;
	if (k.lang == RT_LANG_CPP)
	{
		k.dia = RT_SIG_DIA_CPP;
		return k;
	}
	if (k.lang == RT_LANG_RUST)
	{
		k.dia = RT_SIG_DIA_RUST;
		return k;
	}
	if (k.lang == RT_LANG_CSHARP)
	{
		k.dia = RT_SIG_DIA_CSHARP;
		return k;
	}
	if (k.lang == RT_LANG_TYPESCRIPT)
	{
		k.dia = RT_SIG_DIA_JS;
		return k;
	}
	if (k.lang == RT_LANG_PYTHON)
	{
		k.dia = RT_SIG_DIA_PYTHON;
		return k;
	}

	const dd_string name = rt_sig_file_name_of(path);
	const dd_string ext = rt_sig_extension_of(name);
	const dd_view_string c_code_v = ld_view_string_make(c_code, sizeof c_code / sizeof c_code[0]);
	const dd_view_string c_data_v = ld_view_string_make(c_data, sizeof c_data / sizeof c_data[0]);
	const dd_view_string hash_code_v = ld_view_string_make(hash_code, sizeof hash_code / sizeof hash_code[0]);
	const dd_view_string hash_data_v = ld_view_string_make(hash_data, sizeof hash_data / sizeof hash_data[0]);
	const dd_view_string ext_list_c = c_code_v;
	const dd_view_string ext_list_data = c_data_v;
	const dd_view_string ext_list_hash_code = hash_code_v;
	const dd_view_string ext_list_hash_data = hash_data_v;
	k.code = rt_code_is_code_category(rt_code_category_of(path));
	if (rt_sig_one_of(ext, ext_list_c))
	{
		k.dia = RT_SIG_DIA_C_LIKE;
		k.code = true;
	}
	else if (rt_sig_one_of(ext, ext_list_data))
	{
		k.dia = RT_SIG_DIA_C_LIKE;
	}
	else if (rt_sig_one_of(ext, ext_list_hash_code))
	{
		k.dia = RT_SIG_DIA_HASH;
		k.code = true;
	}
	else if (rt_sig_one_of(ext, ext_list_hash_data) || rt_sig_iequal(name, dd_string_cstr("CMakeLists.txt")) ||
	         rt_sig_iequal(name, dd_string_cstr("Makefile")) || rt_sig_iequal(name, dd_string_cstr("Dockerfile")) ||
	         rt_sig_starts_with(name, dd_string_cstr(".env")))
	{
		k.dia = RT_SIG_DIA_HASH;
	}
	return k;
}

typedef enum rt_sig_quote
{
	RT_SIG_QUOTE_PLAIN = 0, // backslash escapes; ends with its line unless the language lets it run on
	RT_SIG_QUOTE_VERBATIM,  // C#'s @"...", where "" is a quote
	RT_SIG_QUOTE_RAW_CPP,   // R"delim(...)delim"
	RT_SIG_QUOTE_RAW_RUST,  // r#"..."#
	RT_SIG_QUOTE_TRIPLE,    // """...""" and '''...''', of count quotes
	RT_SIG_QUOTE_BACKTICK,  // JavaScript's template literals and Go's raw strings
} rt_sig_quote;

typedef struct rt_sig_scan_state
{
	bool in_comment;
	bool in_string;
	bool doc;
	rt_sig_quote kind;
	uint8_t quote;
	int32_t count;
	dd_string delim;
} rt_sig_scan_state;

typedef struct rt_sig_string_end
{
	size_t end;     // SIZE_MAX when the literal runs on past its line
	size_t closing; // the closing delimiter's length
} rt_sig_string_end;

typedef struct rt_sig_scanner
{
	dd_arena* arena;
	dd_slice_u8 code;
	rt_sig_array comments;
	rt_sig_array strings;
	rt_sig_scan_state st;
	bool failed;
} rt_sig_scanner;

typedef struct rt_sig_line_scan
{
	rt_sig_scanner* sc;
	dd_string line;
	uint32_t li;
	size_t base;
	size_t n;
	rt_sig_dialect d;
	uint8_t flags;
} rt_sig_line_scan;

static bool sig_slash_comments(rt_sig_dialect d)
{
	return d == RT_SIG_DIA_C_LIKE || d == RT_SIG_DIA_CPP || d == RT_SIG_DIA_CSHARP || d == RT_SIG_DIA_RUST ||
	       d == RT_SIG_DIA_JS;
}

static void sig_blank(rt_sig_scanner* sc, size_t from, size_t to)
{
	for (size_t k = from; k < to; ++k)
	{
		sc->code.p[k] = ' ';
	}
}

static void sig_piece(rt_sig_scanner* sc, rt_sig_array* list, uint32_t line, size_t begin, size_t length)
{
	rt_sig_piece p;
	p.line = line;
	p.begin = (uint32_t)begin;
	p.length = (uint32_t)length;
	if (!rt_sig_array_push(sc->arena, list, &p))
	{
		sc->failed = true;
	}
}

static void sig_add_comment(rt_sig_line_scan* ls, size_t from, size_t to)
{
	if (to <= from)
	{
		return;
	}
	sig_piece(ls->sc, &ls->sc->comments, ls->li, ls->base + from, to - from);
	sig_blank(ls->sc, ls->base + from, ls->base + to);
	ls->flags = (uint8_t)(ls->flags | RT_SIG_LINE_COMMENT | (ls->sc->st.doc ? RT_SIG_LINE_DOC : 0));
}

static void sig_add_content(rt_sig_line_scan* ls, size_t from, size_t to)
{
	if (to <= from)
	{
		return;
	}
	sig_piece(ls->sc, &ls->sc->strings, ls->li, ls->base + from, to - from);
	sig_blank(ls->sc, ls->base + from, ls->base + to);
}

static size_t sig_run_comment(rt_sig_line_scan* ls, size_t from, size_t k)
{
	rt_sig_scan_state* st = &ls->sc->st;
	while (k < ls->n)
	{
		if (ls->d == RT_SIG_DIA_RUST && ls->line.p[k] == '/' && k + 1 < ls->n && ls->line.p[k + 1] == '*')
		{
			++st->count;
			k += 2;
		}
		else if (ls->line.p[k] == '*' && k + 1 < ls->n && ls->line.p[k + 1] == '/')
		{
			k += 2;
			if (--st->count == 0)
			{
				st->in_comment = false;
				break;
			}
		}
		else
		{
			++k;
		}
	}
	sig_add_comment(ls, from, k);
	if (!st->in_comment)
	{
		st->doc = false;
	}
	return k;
}

// Where the literal st describes closes on line, from k: the closing delimiter and its length.
static rt_sig_string_end sig_string_end(dd_string line, size_t k, const rt_sig_scan_state* st, rt_sig_dialect d)
{
	const size_t n = line.len;
	rt_sig_string_end found;
	found.end = SIZE_MAX;
	found.closing = 0;
	switch (st->kind)
	{
	case RT_SIG_QUOTE_PLAIN:
	case RT_SIG_QUOTE_BACKTICK:
	{
		const uint8_t q = st->kind == RT_SIG_QUOTE_BACKTICK ? (uint8_t)'`' : st->quote;
		while (k < n)
		{
			if (line.p[k] == '\\')
			{
				k += 2;
			}
			else if (line.p[k] == q)
			{
				found.end = k;
				found.closing = 1;
				return found;
			}
			else
			{
				++k;
			}
		}
		return found;
	}
	case RT_SIG_QUOTE_VERBATIM:
		while (k < n)
		{
			if (line.p[k] != '"')
			{
				++k;
			}
			else if (k + 1 < n && line.p[k + 1] == '"')
			{
				k += 2;
			}
			else
			{
				found.end = k;
				found.closing = 1;
				return found;
			}
		}
		return found;
	case RT_SIG_QUOTE_RAW_CPP:
	{
		size_t p = rt_sig_find_byte(line, ')', k);
		while (p != SIZE_MAX)
		{
			const size_t after = p + 1 + st->delim.len;
			if (after < n && line.p[after] == '"' && rt_sig_equal(rt_sig_sub(line, p + 1, after), st->delim))
			{
				found.end = p;
				found.closing = st->delim.len + 2;
				return found;
			}
			p = rt_sig_find_byte(line, ')', p + 1);
		}
		return found;
	}
	case RT_SIG_QUOTE_RAW_RUST:
	{
		const size_t want = (size_t)st->count;
		size_t p = rt_sig_find_byte(line, '"', k);
		while (p != SIZE_MAX)
		{
			size_t hashes = 0;
			while (hashes < want && p + 1 + hashes < n && line.p[p + 1 + hashes] == '#')
			{
				++hashes;
			}
			if (hashes == want)
			{
				found.end = p;
				found.closing = hashes + 1;
				return found;
			}
			p = rt_sig_find_byte(line, '"', p + 1);
		}
		return found;
	}
	case RT_SIG_QUOTE_TRIPLE:
	{
		const size_t len = (size_t)st->count;
		while (k < n)
		{
			if (d == RT_SIG_DIA_PYTHON && line.p[k] == '\\')
			{
				k += 2;
				continue;
			}
			if (line.p[k] != st->quote)
			{
				++k;
				continue;
			}
			size_t run = 0;
			while (k + run < n && line.p[k + run] == st->quote)
			{
				++run;
			}
			if (run >= len)
			{
				found.end = k + run - len;
				found.closing = len;
				return found;
			}
			k += run;
		}
		return found;
	}
	}
	return found;
}

// The bytes that open a string literal at j, 0 where none does; st then describes what will close it.
static size_t sig_open_string(dd_string line, size_t j, rt_sig_dialect d, rt_sig_scan_state* st)
{
	const uint8_t c = line.p[j];
	size_t run = 0;
	while (j + run < line.len && line.p[j + run] == c)
	{
		++run;
	}
	st->kind = RT_SIG_QUOTE_PLAIN;
	st->quote = c;
	switch (d)
	{
	case RT_SIG_DIA_CPP:
		if (c == '"')
		{
			size_t k = j;
			while (k > 0 && rt_sig_is_ident(line.p[k - 1]))
			{
				--k;
			}
			const dd_string prefix = rt_sig_sub(line, k, j);
			if (rt_sig_equal(prefix, dd_string_cstr("R")) || rt_sig_equal(prefix, dd_string_cstr("u8R")) ||
			    rt_sig_equal(prefix, dd_string_cstr("uR")) || rt_sig_equal(prefix, dd_string_cstr("UR")) ||
			    rt_sig_equal(prefix, dd_string_cstr("LR")))
			{
				const size_t paren = rt_sig_find_byte(line, '(', j + 1);
				if (paren != SIZE_MAX && paren - j <= 17)
				{
					st->kind = RT_SIG_QUOTE_RAW_CPP;
					st->delim = rt_sig_sub(line, j + 1, paren);
					return paren - j + 1;
				}
			}
			return 1;
		}
		if (c == '\'')
		{
			size_t k = j;
			while (k > 0 && rt_sig_is_ident(line.p[k - 1]))
			{
				--k;
			}
			return k < j && rt_sig_is_digit(line.p[k]) ? 0 : 1;
		}
		return 0;
	case RT_SIG_DIA_CSHARP:
		if (c == '"')
		{
			if (run >= 3)
			{
				st->kind = RT_SIG_QUOTE_TRIPLE;
				st->count = (int32_t)run;
				return run;
			}
			if (j > 0 && (line.p[j - 1] == '@' || (line.p[j - 1] == '$' && j > 1 && line.p[j - 2] == '@')))
			{
				st->kind = RT_SIG_QUOTE_VERBATIM;
			}
			return 1;
		}
		return c == '\'' ? 1 : 0;
	case RT_SIG_DIA_RUST:
		if (c == '"')
		{
			size_t k = j;
			while (k > 0 && line.p[k - 1] == '#')
			{
				--k;
			}
			if (k > 0 && line.p[k - 1] == 'r' && (k == 1 || !rt_sig_is_ident(line.p[k - 2]) || line.p[k - 2] == 'b'))
			{
				st->kind = RT_SIG_QUOTE_RAW_RUST;
				st->count = (int32_t)(j - k);
			}
			return 1;
		}
		if (c == '\'')
		{
			if (j + 1 < line.len && line.p[j + 1] == '\\')
			{
				return 1;
			}
			size_t k = j + 2;
			while (k < line.len && (line.p[k] & 0xC0) == 0x80)
			{
				++k;
			}
			return k < line.len && line.p[k] == '\'' ? 1 : 0;
		}
		return 0;
	case RT_SIG_DIA_JS:
		if (c == '`')
		{
			st->kind = RT_SIG_QUOTE_BACKTICK;
			return 1;
		}
		return c == '"' || c == '\'' ? 1 : 0;
	case RT_SIG_DIA_PYTHON:
		if (c != '"' && c != '\'')
		{
			return 0;
		}
		if (run >= 3)
		{
			st->kind = RT_SIG_QUOTE_TRIPLE;
			st->count = 3;
			return 3;
		}
		return 1;
	case RT_SIG_DIA_C_LIKE:
		if (c == '`')
		{
			st->kind = RT_SIG_QUOTE_BACKTICK;
			return 1;
		}
		if (c == '"' && run >= 3)
		{
			st->kind = RT_SIG_QUOTE_TRIPLE;
			st->count = 3;
			return 3;
		}
		return c == '"' || c == '\'' ? 1 : 0;
	case RT_SIG_DIA_HASH: return c == '"' || c == '\'' ? 1 : 0;
	case RT_SIG_DIA_PLAIN: return c == '"' ? 1 : 0;
	}
	return 0;
}

static size_t sig_run_string(rt_sig_line_scan* ls, size_t k)
{
	rt_sig_scan_state* st = &ls->sc->st;
	const rt_sig_string_end se = sig_string_end(ls->line, k, st, ls->d);
	if (se.end == SIZE_MAX)
	{
		sig_add_content(ls, k, ls->n);
		if (st->kind == RT_SIG_QUOTE_PLAIN && ls->d != RT_SIG_DIA_RUST)
		{
			st->in_string = false;
		}
		return ls->n;
	}
	sig_add_content(ls, k, se.end);
	st->in_string = false;
	return se.end + se.closing;
}

static void sig_scan_line(rt_sig_scanner* sc, uint32_t li, dd_string line, size_t base, rt_sig_dialect d,
                          uint8_t* flags_out)
{
	rt_sig_line_scan ls;
	ls.sc = sc;
	ls.line = line;
	ls.li = li;
	ls.base = base;
	ls.n = line.len;
	ls.d = d;
	ls.flags = 0;
	const size_t n = line.len;

	size_t j = 0;
	if (sc->st.in_comment)
	{
		j = sig_run_comment(&ls, 0, 0);
	}
	else if (sc->st.in_string)
	{
		j = sig_run_string(&ls, 0);
	}
	while (j < n)
	{
		const uint8_t c = line.p[j];
		const bool slash = sig_slash_comments(d) && c == '/' && j + 1 < n;
		if (slash && line.p[j + 1] == '/')
		{
			sc->st.doc = j + 2 < n &&
			             (line.p[j + 2] == '!' || (line.p[j + 2] == '/' && (j + 3 >= n || line.p[j + 3] != '/')));
			sig_add_comment(&ls, j, n);
			sc->st.doc = false;
			break;
		}
		if (slash && line.p[j + 1] == '*')
		{
			sc->st.in_comment = true;
			sc->st.count = 1;
			sc->st.doc = j + 2 < n &&
			             (line.p[j + 2] == '!' || (line.p[j + 2] == '*' && (j + 3 >= n || line.p[j + 3] != '/')));
			j = sig_run_comment(&ls, j, j + 2);
			continue;
		}
		if (c == '#' && (d == RT_SIG_DIA_PYTHON ||
		                 (d == RT_SIG_DIA_HASH && (j == 0 || rt_sig_is_space(line.p[j - 1]) || line.p[j - 1] == ';'))))
		{
			sig_add_comment(&ls, j, n);
			break;
		}
		const size_t opening = sig_open_string(line, j, d, &sc->st);
		if (opening > 0)
		{
			sc->st.in_string = true;
			j = sig_run_string(&ls, j + opening);
			continue;
		}
		++j;
	}

	bool any_code = false;
	for (size_t k = base; k < base + n; ++k)
	{
		if (!rt_sig_is_space(sc->code.p[k]))
		{
			any_code = true;
			break;
		}
	}
	if (any_code)
	{
		ls.flags = (uint8_t)(ls.flags | RT_SIG_LINE_CODE);
	}
	*flags_out = ls.flags;
}

dd_status rt_sig_scan(dd_string text, rt_sig_dialect d, dd_arena* arena, rt_signal_work* work, rt_sig_scanned* out)
{
	size_t bound = 0;
	for (size_t k = 0; k < text.len; ++k)
	{
		if (text.p[k] == '\n')
		{
			++bound;
		}
	}
	if (text.len > 0)
	{
		++bound;
	}

	rt_sig_line* lines = NULL;
	if (bound > 0)
	{
		lines = (rt_sig_line*)dd_arena_array(arena, bound, sizeof(rt_sig_line), _Alignof(rt_sig_line));
		if (lines == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	size_t count = 0;
	size_t pos = text.len >= 3 && text.p[0] == 0xEF && text.p[1] == 0xBB && text.p[2] == 0xBF ? 3 : 0;
	while (pos < text.len)
	{
		const size_t nl = rt_sig_find_byte(text, '\n', pos);
		const size_t end = nl == SIZE_MAX ? text.len : nl;
		size_t length = end - pos;
		if (length > 0 && text.p[pos + length - 1] == '\r')
		{
			--length;
		}
		lines[count].begin = (uint32_t)pos;
		lines[count].length = (uint32_t)length;
		++count;
		if (nl == SIZE_MAX)
		{
			break;
		}
		pos = nl + 1;
	}

	uint8_t* code_bytes = NULL;
	if (text.len > 0)
	{
		code_bytes = (uint8_t*)dd_arena_alloc_uninit(arena, text.len, 1);
		if (code_bytes == NULL)
		{
			return DD_NO_MEMORY;
		}
		memcpy(code_bytes, text.p, text.len);
	}
	uint8_t* flags = NULL;
	if (count > 0)
	{
		flags = (uint8_t*)dd_arena_alloc(arena, count, 1);
		if (flags == NULL)
		{
			return DD_NO_MEMORY;
		}
	}

	rt_sig_scanner sc;
	sc.arena = arena;
	sc.code = ld_slice_u8_make(code_bytes, text.len);
	rt_sig_array_init(&sc.comments, sizeof(rt_sig_piece), _Alignof(rt_sig_piece));
	rt_sig_array_init(&sc.strings, sizeof(rt_sig_piece), _Alignof(rt_sig_piece));
	memset(&sc.st, 0, sizeof sc.st);
	sc.failed = false;
	for (size_t li = 0; li < count; ++li)
	{
		const size_t base = lines[li].begin;
		const dd_string line = rt_sig_sub(text, base, base + lines[li].length);
		sig_scan_line(&sc, (uint32_t)li, line, base, d, &flags[li]);
	}
	if (sc.failed)
	{
		return DD_NO_MEMORY;
	}

	out->text = text;
	out->lines.p = lines;
	out->lines.len = count;
	out->code = ld_string_make(sc.code.p, sc.code.len);
	out->flags = ld_view_u8_make(flags, count);
	out->comments.p = (const rt_sig_piece*)sc.comments.items;
	out->comments.len = sc.comments.len;
	out->strings.p = (const rt_sig_piece*)sc.strings.items;
	out->strings.len = sc.strings.len;
	if (work != NULL)
	{
		++work->scans;
	}
	return DD_OK;
}

dd_string rt_sig_line_text(const rt_sig_scanned* s, size_t line)
{
	const rt_sig_line* l = &s->lines.p[line];
	return rt_sig_sub(s->text, l->begin, (size_t)l->begin + l->length);
}

dd_string rt_sig_code_line(const rt_sig_scanned* s, size_t line)
{
	const rt_sig_line* l = &s->lines.p[line];
	return rt_sig_sub(s->code, l->begin, (size_t)l->begin + l->length);
}

bool rt_sig_has(const rt_sig_scanned* s, size_t line, uint8_t flag)
{
	return (s->flags.p[line] & flag) != 0;
}

size_t rt_sig_line_offset(const rt_sig_scanned* s, size_t line)
{
	return s->lines.p[line].begin;
}

int32_t rt_sig_line_at(const rt_sig_scanned* s, size_t offset)
{
	size_t lo = 0;
	size_t hi = s->lines.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (s->lines.p[mid].begin > offset)
		{
			hi = mid;
		}
		else
		{
			lo = mid + 1;
		}
	}
	return lo == 0 ? 0 : (int32_t)(lo - 1);
}

rt_sig_piece_view rt_sig_pieces_on(rt_sig_piece_view pieces, size_t line)
{
	rt_sig_piece_view v;
	v.p = NULL;
	v.len = 0;
	if (pieces.len == 0)
	{
		return v;
	}
	size_t lo = 0;
	size_t hi = pieces.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if ((size_t)pieces.p[mid].line < line)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	size_t end = lo;
	while (end < pieces.len && (size_t)pieces.p[end].line == line)
	{
		++end;
	}
	v.p = pieces.p + lo;
	v.len = end - lo;
	return v;
}

dd_string rt_sig_piece_text(const rt_sig_scanned* s, const rt_sig_piece* piece)
{
	return rt_sig_sub(s->text, piece->begin, (size_t)piece->begin + piece->length);
}

dd_status rt_sig_compare_lines(const rt_sig_scanned* base, const rt_sig_scanned* cur, dd_arena* arena,
                               rt_sig_changes* out)
{
	const size_t nb = base->lines.len;
	const size_t nc = cur->lines.len;
	rt_sig_array_init(&out->hunks, sizeof(rt_sig_hunk), _Alignof(rt_sig_hunk));
	out->added_count = 0;
	out->removed_count = 0;
	out->added = ld_slice_u8_make(NULL, 0);
	out->removed = ld_slice_u8_make(NULL, 0);
	out->to_current = ld_slice_i32_make(NULL, 0);
	if (nc > 0)
	{
		out->added = ld_slice_u8_make((uint8_t*)dd_arena_alloc(arena, nc, 1), nc);
	}
	if (nb > 0)
	{
		out->removed = ld_slice_u8_make((uint8_t*)dd_arena_alloc(arena, nb, 1), nb);
		out->to_current = ld_slice_i32_make((int32_t*)dd_arena_array(arena, nb, sizeof(int32_t), _Alignof(int32_t)),
		                                    nb);
	}
	if ((nc > 0 && out->added.p == NULL) || (nb > 0 && (out->removed.p == NULL || out->to_current.p == NULL)))
	{
		return DD_NO_MEMORY;
	}

	if (nb == 0 || nc == 0)
	{
		for (size_t i = 0; i < nc; ++i)
		{
			out->added.p[i] = 1;
		}
		for (size_t i = 0; i < nb; ++i)
		{
			out->removed.p[i] = 1;
		}
		out->added_count = (int32_t)nc;
		out->removed_count = (int32_t)nb;
		if (nb != 0 || nc != 0)
		{
			const rt_sig_hunk h = {0, (int32_t)nb - 1, 0, (int32_t)nc - 1};
			if (!rt_sig_array_push(arena, &out->hunks, &h))
			{
				return DD_NO_MEMORY;
			}
		}
		return DD_OK;
	}

	dd_slice_u32 kb = {0};
	dd_slice_u32 kc = {0};
	kb.p = (uint32_t*)dd_arena_array(arena, nb, sizeof(uint32_t), _Alignof(uint32_t));
	kc.p = (uint32_t*)dd_arena_array(arena, nc, sizeof(uint32_t), _Alignof(uint32_t));
	kb.len = nb;
	kc.len = nc;
	if (kb.p == NULL || kc.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	rt_names names;
	if (rt_names_init(&names, arena) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < nb; ++i)
	{
		kb.p[i] = rt_names_id(&names, rt_sig_line_text(base, i));
	}
	for (size_t i = 0; i < nc; ++i)
	{
		kc.p[i] = rt_names_id(&names, rt_sig_line_text(cur, i));
	}
	if (names.failed)
	{
		return DD_NO_MEMORY;
	}

	rt_diff_rows rows;
	rows.p = NULL;
	rows.len = 0;
	if (rt_diff_side_by_side_keys(arena, ld_slice_u32_view(kb), ld_slice_u32_view(kc), &rows) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	bool open = false;
	rt_sig_hunk h = {0, -1, 0, -1};
	for (size_t r = 0; r < rows.len; ++r)
	{
		const rt_diff_row* row = &rows.p[r];
		if (row->kind == RT_DIFF_SAME)
		{
			if (open && !rt_sig_array_push(arena, &out->hunks, &h))
			{
				return DD_NO_MEMORY;
			}
			open = false;
			continue;
		}
		if (!open)
		{
			h.base_first = 0;
			h.base_last = -1;
			h.cur_first = 0;
			h.cur_last = -1;
		}
		open = true;
		if (row->left >= 0)
		{
			out->removed.p[row->left] = 1;
			++out->removed_count;
			if (h.base_last < 0)
			{
				h.base_first = row->left;
			}
			h.base_last = row->left;
		}
		if (row->right >= 0)
		{
			out->added.p[row->right] = 1;
			++out->added_count;
			if (h.cur_last < 0)
			{
				h.cur_first = row->right;
			}
			h.cur_last = row->right;
		}
	}
	if (open && !rt_sig_array_push(arena, &out->hunks, &h))
	{
		return DD_NO_MEMORY;
	}

	int32_t next = (int32_t)nc - 1;
	for (size_t r = rows.len; r-- > 0;)
	{
		const rt_diff_row* row = &rows.p[r];
		if (row->right >= 0)
		{
			next = row->right;
		}
		if (row->left >= 0)
		{
			out->to_current.p[row->left] = next;
		}
	}
	return DD_OK;
}

dd_status rt_sig_runs_of(dd_arena* arena, dd_view_u8 mask, rt_sig_array* out)
{
	rt_sig_array_init(out, sizeof(rt_line_range), _Alignof(rt_line_range));
	for (size_t i = 0; i < mask.len; ++i)
	{
		if (mask.p[i] == 0)
		{
			continue;
		}
		const size_t first = i;
		while (i + 1 < mask.len && mask.p[i + 1] != 0)
		{
			++i;
		}
		rt_line_range r;
		r.first = (int32_t)first;
		r.last = (int32_t)i;
		if (!rt_sig_array_push(arena, out, &r))
		{
			return DD_NO_MEMORY;
		}
	}
	return DD_OK;
}

dd_status rt_sig_mask_of(dd_arena* arena, rt_range_view runs, size_t size, dd_slice_u8* out)
{
	*out = ld_slice_u8_make(NULL, 0);
	if (size == 0)
	{
		return DD_OK;
	}
	uint8_t* mask = (uint8_t*)dd_arena_alloc(arena, size, 1);
	if (mask == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t r = 0; r < runs.len; ++r)
	{
		const int32_t first = runs.p[r].first < 0 ? 0 : runs.p[r].first;
		for (int32_t i = first; i <= runs.p[r].last && (size_t)i < size; ++i)
		{
			mask[(size_t)i] = 1;
		}
	}
	*out = ld_slice_u8_make(mask, size);
	return DD_OK;
}

dd_status rt_sig_gaps_of(dd_arena* arena, dd_view_u8 changed, dd_slice_i32* out)
{
	*out = ld_slice_i32_make(NULL, 0);
	if (changed.len == 0)
	{
		return DD_OK;
	}
	int32_t* gaps = (int32_t*)dd_arena_array(arena, changed.len, sizeof(int32_t), _Alignof(int32_t));
	if (gaps == NULL)
	{
		return DD_NO_MEMORY;
	}
	int32_t same = 0;
	for (size_t i = 0; i < changed.len; ++i)
	{
		gaps[i] = same;
		if (changed.p[i] == 0)
		{
			++same;
		}
	}
	*out = ld_slice_i32_make(gaps, changed.len);
	return DD_OK;
}

bool rt_sig_is_significant(const rt_sig_scanned* s, size_t line)
{
	static const dd_string imports[] = {DD_STR("#include"), DD_STR("#import"),  DD_STR("import "),
	                                    DD_STR("using "),   DD_STR("from "),    DD_STR("use "),
	                                    DD_STR("require("), DD_STR("package "), DD_STR("extern crate")};
	if (!rt_sig_has(s, line, RT_SIG_LINE_CODE))
	{
		return false;
	}
	const dd_string t = rt_sig_trim(rt_sig_line_text(s, line));
	if (t.len < 12)
	{
		return false;
	}
	bool alnum = false;
	for (size_t k = 0; k < t.len && !alnum; ++k)
	{
		alnum = rt_sig_is_alnum(t.p[k]);
	}
	if (!alnum)
	{
		return false;
	}
	for (size_t i = 0; i < sizeof imports / sizeof imports[0]; ++i)
	{
		if (rt_sig_starts_with(t, imports[i]))
		{
			return false;
		}
	}
	return rt_sig_find(t, dd_string_cstr("= require("), 0) == SIZE_MAX;
}

dd_status rt_sig_significant_lines(const rt_sig_scanned* s, dd_arena* arena, rt_sig_array* out)
{
	rt_sig_array_init(out, sizeof(rt_sig_sigline), _Alignof(rt_sig_sigline));
	for (size_t li = 0; li < s->lines.len; ++li)
	{
		if (!rt_sig_is_significant(s, li))
		{
			continue;
		}
		const dd_string t = rt_sig_trim(rt_sig_line_text(s, li));
		rt_sig_sigline sl;
		sl.line = (int32_t)li;
		sl.hash = rt_sig_normal_hash(t);
		sl.text = t;
		sl.rank = 0;
		if (!rt_sig_array_push(arena, out, &sl))
		{
			return DD_NO_MEMORY;
		}
	}
	return DD_OK;
}
