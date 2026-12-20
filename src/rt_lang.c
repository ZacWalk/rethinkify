// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8.
#include "rt_lang.h"

#include <string.h>

// ---------------------------------------------------------------------------------------------------------------------
// Words, characters and the growable lists of a parse
// ---------------------------------------------------------------------------------------------------------------------

#define LANG_COUNT(words) (sizeof(words) / sizeof((words)[0]))

static const size_t lang_npos = SIZE_MAX;

static bool is_id_start(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80;
}

static bool is_id_char(const uint8_t c)
{
	return is_id_start(c) || (c >= '0' && c <= '9');
}

static bool is_text(const dd_string s, const char* text)
{
	const size_t n = strlen(text);
	return s.len == n && (n == 0 || memcmp(s.p, text, n) == 0);
}

static bool starts_with(const dd_string s, const char* prefix)
{
	const size_t n = strlen(prefix);
	return s.len >= n && (n == 0 || memcmp(s.p, prefix, n) == 0);
}

static bool has_bom(const dd_string s)
{
	return s.len >= 3 && s.p[0] == 0xEF && s.p[1] == 0xBB && s.p[2] == 0xBF;
}

static const dd_string rust_keywords[] = {
	DD_STR("Self"),     DD_STR("as"),    DD_STR("async"),  DD_STR("await"), DD_STR("break"),  DD_STR("const"),
	DD_STR("continue"), DD_STR("crate"), DD_STR("dyn"),    DD_STR("else"),  DD_STR("enum"),   DD_STR("extern"),
	DD_STR("false"),    DD_STR("fn"),    DD_STR("for"),    DD_STR("if"),    DD_STR("impl"),   DD_STR("in"),
	DD_STR("let"),      DD_STR("loop"),  DD_STR("match"),  DD_STR("mod"),   DD_STR("move"),   DD_STR("mut"),
	DD_STR("pub"),      DD_STR("ref"),   DD_STR("return"), DD_STR("self"),  DD_STR("static"), DD_STR("struct"),
	DD_STR("super"),    DD_STR("trait"), DD_STR("true"),   DD_STR("type"),  DD_STR("union"),  DD_STR("unsafe"),
	DD_STR("use"),      DD_STR("where"), DD_STR("while"),
};

static const dd_string csharp_keywords[] = {
	DD_STR("abstract"),  DD_STR("as"),       DD_STR("async"),    DD_STR("await"),     DD_STR("base"),
	DD_STR("bool"),      DD_STR("break"),    DD_STR("byte"),     DD_STR("case"),      DD_STR("catch"),
	DD_STR("char"),      DD_STR("checked"),  DD_STR("class"),    DD_STR("const"),     DD_STR("continue"),
	DD_STR("decimal"),   DD_STR("default"),  DD_STR("delegate"), DD_STR("do"),        DD_STR("double"),
	DD_STR("else"),      DD_STR("enum"),     DD_STR("event"),    DD_STR("explicit"),  DD_STR("extern"),
	DD_STR("false"),     DD_STR("file"),     DD_STR("finally"),  DD_STR("fixed"),     DD_STR("float"),
	DD_STR("for"),       DD_STR("foreach"),  DD_STR("get"),      DD_STR("global"),    DD_STR("goto"),
	DD_STR("if"),        DD_STR("implicit"), DD_STR("in"),       DD_STR("init"),      DD_STR("int"),
	DD_STR("interface"), DD_STR("internal"), DD_STR("is"),       DD_STR("lock"),      DD_STR("long"),
	DD_STR("namespace"), DD_STR("new"),      DD_STR("null"),     DD_STR("object"),    DD_STR("operator"),
	DD_STR("out"),       DD_STR("override"), DD_STR("params"),   DD_STR("partial"),   DD_STR("private"),
	DD_STR("protected"), DD_STR("public"),   DD_STR("readonly"), DD_STR("record"),    DD_STR("ref"),
	DD_STR("required"),  DD_STR("return"),   DD_STR("sbyte"),    DD_STR("sealed"),    DD_STR("set"),
	DD_STR("short"),     DD_STR("sizeof"),   DD_STR("static"),   DD_STR("string"),    DD_STR("struct"),
	DD_STR("switch"),    DD_STR("this"),     DD_STR("throw"),    DD_STR("true"),      DD_STR("try"),
	DD_STR("typeof"),    DD_STR("uint"),     DD_STR("ulong"),    DD_STR("unchecked"), DD_STR("unsafe"),
	DD_STR("ushort"),    DD_STR("using"),    DD_STR("var"),      DD_STR("virtual"),   DD_STR("void"),
	DD_STR("volatile"),  DD_STR("when"),     DD_STR("where"),    DD_STR("while"),     DD_STR("with"),
	DD_STR("yield"),
};

static const dd_string typescript_keywords[] = {
	DD_STR("abstract"),   DD_STR("any"),       DD_STR("as"),         DD_STR("async"),    DD_STR("await"),
	DD_STR("boolean"),    DD_STR("break"),     DD_STR("case"),       DD_STR("catch"),    DD_STR("class"),
	DD_STR("const"),      DD_STR("continue"),  DD_STR("declare"),    DD_STR("default"),  DD_STR("delete"),
	DD_STR("do"),         DD_STR("else"),      DD_STR("enum"),       DD_STR("export"),   DD_STR("extends"),
	DD_STR("false"),      DD_STR("finally"),   DD_STR("for"),        DD_STR("from"),     DD_STR("function"),
	DD_STR("get"),        DD_STR("if"),        DD_STR("implements"), DD_STR("import"),   DD_STR("in"),
	DD_STR("instanceof"), DD_STR("interface"), DD_STR("let"),        DD_STR("module"),   DD_STR("namespace"),
	DD_STR("new"),        DD_STR("null"),      DD_STR("number"),     DD_STR("of"),       DD_STR("override"),
	DD_STR("private"),    DD_STR("protected"), DD_STR("public"),     DD_STR("readonly"), DD_STR("return"),
	DD_STR("set"),        DD_STR("static"),    DD_STR("string"),     DD_STR("super"),    DD_STR("switch"),
	DD_STR("this"),       DD_STR("throw"),     DD_STR("true"),       DD_STR("try"),      DD_STR("type"),
	DD_STR("typeof"),     DD_STR("undefined"), DD_STR("unknown"),    DD_STR("var"),      DD_STR("void"),
	DD_STR("while"),      DD_STR("yield"),
};

static const dd_string python_keywords[] = {
	DD_STR("False"),  DD_STR("None"),     DD_STR("True"),  DD_STR("and"),    DD_STR("as"),       DD_STR("assert"),
	DD_STR("async"),  DD_STR("await"),    DD_STR("break"), DD_STR("class"),  DD_STR("continue"), DD_STR("def"),
	DD_STR("del"),    DD_STR("elif"),     DD_STR("else"),  DD_STR("except"), DD_STR("finally"),  DD_STR("for"),
	DD_STR("from"),   DD_STR("global"),   DD_STR("if"),    DD_STR("import"), DD_STR("in"),       DD_STR("is"),
	DD_STR("lambda"), DD_STR("nonlocal"), DD_STR("not"),   DD_STR("or"),     DD_STR("pass"),     DD_STR("raise"),
	DD_STR("return"), DD_STR("try"),      DD_STR("while"), DD_STR("with"),   DD_STR("yield"),
};

static bool word_in(const dd_string word, const dd_string* words, const size_t count)
{
	for (size_t i = 0; i < count; ++i)
		if (dd_string_eq(word, words[i])) return true;
	return false;
}

static bool is_keyword(const rt_language lang, const dd_string word)
{
	switch (lang)
	{
	case RT_LANG_RUST: return word_in(word, rust_keywords, LANG_COUNT(rust_keywords));
	case RT_LANG_CSHARP: return word_in(word, csharp_keywords, LANG_COUNT(csharp_keywords));
	case RT_LANG_TYPESCRIPT: return word_in(word, typescript_keywords, LANG_COUNT(typescript_keywords));
	case RT_LANG_PYTHON: return word_in(word, python_keywords, LANG_COUNT(python_keywords));
	case RT_LANG_NONE:
	case RT_LANG_CPP:
	case RT_LANG_COUNT: return false;
	}
	return false;
}

// A growable list of bytes in an arena, with len and cap in bytes: the text of a name, or the records of a result. Growth
// doubles the capacity, so the cost is amortised and nothing is allocated per item.
typedef struct lang_list
{
	uint8_t* p;
	size_t len;
	size_t cap;
} lang_list;

static bool list_reserve(dd_arena* arena, lang_list* list, const size_t more)
{
	if (more <= list->cap - list->len) return true;
	size_t cap = list->cap != 0 ? list->cap * 2 : 1024;
	if (cap < list->len + more) cap = list->len + more;
	uint8_t* grown = dd_arena_grow(arena, list->p, list->cap, cap, 8);
	if (grown == NULL) return false;
	list->p = grown;
	list->cap = cap;
	return true;
}

static bool list_push(dd_arena* arena, lang_list* list, const size_t size, const void* item)
{
	if (!list_reserve(arena, list, size)) return false;
	memcpy(list->p + list->len, item, size);
	list->len += size;
	return true;
}

static bool list_append(dd_arena* arena, lang_list* list, const dd_string text)
{
	if (!list_reserve(arena, list, text.len)) return false;
	if (text.len != 0) memcpy(list->p + list->len, text.p, text.len);
	list->len += text.len;
	return true;
}

static dd_string list_text(const lang_list* list)
{
	return ld_string_make(list->p, list->len);
}

// ---------------------------------------------------------------------------------------------------------------------
// The byte scanner: tokens for the declaration parsers, and the body skipper with its metrics
// ---------------------------------------------------------------------------------------------------------------------

enum
{
	LT_END,
	LT_IDENT,
	LT_STRING,
	LT_PUNCT,
	LT_OTHER,
};

typedef struct lang_tok
{
	dd_string text;
	uint32_t offset;
	uint32_t line;
	uint32_t col;
	uint8_t kind;
} lang_tok;

typedef struct clike
{
	dd_string src;
	rt_language lang;
	size_t pos;
	size_t line_start;
	uint32_t line;
} clike;

static void clike_init(clike* s, const dd_string src, const rt_language lang)
{
	memset(s, 0, sizeof *s);
	s->src = src;
	s->lang = lang;
	if (has_bom(src)) s->pos = 3;
}

static lang_tok tok_of(const dd_string text, const uint32_t offset, const uint32_t line, const uint32_t col,
                       const uint8_t kind)
{
	lang_tok t;
	t.text = text;
	t.offset = offset;
	t.line = line;
	t.col = col;
	t.kind = kind;
	return t;
}

static void clike_line_comment(clike* s)
{
	const uint8_t* nl = memchr(s->src.p + s->pos, '\n', s->src.len - s->pos);
	s->pos = nl != NULL ? (size_t)(nl - s->src.p) : s->src.len;
}

static void clike_block_comment(clike* s, const bool nested)
{
	const uint8_t* d = s->src.p;
	const size_t n = s->src.len;
	int32_t depth = 1;
	s->pos += 2;
	while (s->pos < n && depth > 0)
	{
		if (d[s->pos] == '\n')
		{
			++s->pos;
			++s->line;
			s->line_start = s->pos;
		}
		else if (nested && d[s->pos] == '/' && s->pos + 1 < n && d[s->pos + 1] == '*')
		{
			++depth;
			s->pos += 2;
		}
		else if (d[s->pos] == '*' && s->pos + 1 < n && d[s->pos + 1] == '/')
		{
			--depth;
			s->pos += 2;
		}
		else ++s->pos;
	}
}

static void clike_quoted(clike* s, const uint8_t quote, const bool multiline)
{
	const uint8_t* d = s->src.p;
	const size_t n = s->src.len;
	++s->pos;
	while (s->pos < n)
	{
		const uint8_t c = d[s->pos];
		if (c == '\\' && s->pos + 1 < n)
		{
			if (d[s->pos + 1] == '\n')
			{
				++s->line;
				s->line_start = s->pos + 2;
			}
			s->pos += 2;
			continue;
		}
		if (c == quote)
		{
			++s->pos;
			return;
		}
		if (c == '\n')
		{
			if (!multiline) return;
			++s->line;
			s->line_start = s->pos + 1;
		}
		++s->pos;
	}
}

// Skips a string literal, a character or a template at pos, of the language's kinds; false when none starts there.
static bool clike_string(clike* s)
{
	const uint8_t* d = s->src.p;
	const size_t n = s->src.len;
	const uint8_t c = d[s->pos];

	if (s->lang == RT_LANG_RUST)
	{
		size_t p = s->pos;
		if (c == 'b' && p + 1 < n && d[p + 1] == 'r') ++p;
		if (p < n && d[p] == 'r')
		{
			size_t q = p + 1;
			size_t hashes = 0;
			while (q < n && d[q] == '#')
			{
				++hashes;
				++q;
			}
			if (q < n && d[q] == '"')
			{
				s->pos = q + 1;
				while (s->pos < n)
				{
					if (d[s->pos] == '\n')
					{
						++s->pos;
						++s->line;
						s->line_start = s->pos;
						continue;
					}
					if (d[s->pos] == '"')
					{
						size_t h = 0;
						while (s->pos + 1 + h < n && h < hashes && d[s->pos + 1 + h] == '#') ++h;
						if (h == hashes)
						{
							s->pos += 1 + hashes;
							return true;
						}
					}
					++s->pos;
				}
				return true;
			}
		}
		if (c == 'b' && s->pos + 1 < n && d[s->pos + 1] == '"')
		{
			++s->pos;
			clike_quoted(s, '"', true);
			return true;
		}
		if (c == '\'')
		{
			if (s->pos + 2 < n && d[s->pos + 1] == '\\')
			{
				clike_quoted(s, '\'', false);
				return true;
			}
			if (s->pos + 2 < n && d[s->pos + 2] == '\'')
			{
				s->pos += 3;
				return true;
			}
			return false;
		}
	}

	if (s->lang == RT_LANG_CSHARP)
	{
		if ((c == '@' && s->pos + 1 < n && d[s->pos + 1] == '"') ||
		    ((c == '$' || c == '@') && s->pos + 2 < n && (d[s->pos + 1] == '@' || d[s->pos + 1] == '$') &&
		     d[s->pos + 2] == '"'))
		{
			s->pos += d[s->pos + 1] == '"' ? 2 : 3;
			while (s->pos < n)
			{
				if (d[s->pos] == '\n')
				{
					++s->pos;
					++s->line;
					s->line_start = s->pos;
				}
				else if (d[s->pos] == '"')
				{
					if (s->pos + 1 < n && d[s->pos + 1] == '"') s->pos += 2;
					else
					{
						++s->pos;
						return true;
					}
				}
				else ++s->pos;
			}
			return true;
		}
		if (c == '"' && s->pos + 2 < n && d[s->pos + 1] == '"' && d[s->pos + 2] == '"')
		{
			s->pos += 3;
			while (s->pos < n)
			{
				if (d[s->pos] == '\n')
				{
					++s->pos;
					++s->line;
					s->line_start = s->pos;
				}
				else if (d[s->pos] == '"' && s->pos + 2 < n && d[s->pos + 1] == '"' && d[s->pos + 2] == '"')
				{
					s->pos += 3;
					return true;
				}
				else ++s->pos;
			}
			return true;
		}
		if (c == '$' && s->pos + 1 < n && d[s->pos + 1] == '"')
		{
			++s->pos;
			clike_quoted(s, '"', false);
			return true;
		}
	}

	if (s->lang == RT_LANG_TYPESCRIPT && c == '`')
	{
		clike_quoted(s, '`', true);
		return true;
	}

	if (c == '"' || c == '\'')
	{
		clike_quoted(s, c, s->lang == RT_LANG_RUST);
		return true;
	}
	return false;
}

static rt_block_metrics metrics_of(const uint32_t line, const uint32_t complexity, const uint32_t max_nesting)
{
	rt_block_metrics m;
	m.end_line = line;
	m.complexity = complexity > UINT16_MAX ? UINT16_MAX : (uint16_t)complexity;
	m.max_nesting = max_nesting > UINT8_MAX ? UINT8_MAX : (uint8_t)max_nesting;
	return m;
}

static lang_tok clike_next(clike* s)
{
	const uint8_t* d = s->src.p;
	const size_t n = s->src.len;
	while (s->pos < n)
	{
		const uint8_t c = d[s->pos];
		if (c == '\n')
		{
			++s->pos;
			++s->line;
			s->line_start = s->pos;
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f')
		{
			++s->pos;
			continue;
		}
		if (c == '/' && s->pos + 1 < n)
		{
			if (d[s->pos + 1] == '/')
			{
				clike_line_comment(s);
				continue;
			}
			if (d[s->pos + 1] == '*')
			{
				clike_block_comment(s, s->lang == RT_LANG_RUST);
				continue;
			}
		}
		if (s->lang == RT_LANG_CSHARP && c == '#' && s->pos == s->line_start)
		{
			clike_line_comment(s);
			continue;
		}

		const size_t off = s->pos;
		const uint32_t ln = s->line;
		const uint32_t col = (uint32_t)(s->pos - s->line_start);
		if (clike_string(s)) return tok_of(ld_string_make(d + off, s->pos - off), (uint32_t)off, ln, col, LT_STRING);
		if (is_id_start(c))
		{
			++s->pos;
			while (s->pos < n && is_id_char(d[s->pos])) ++s->pos;
			return tok_of(ld_string_make(d + off, s->pos - off), (uint32_t)off, ln, col, LT_IDENT);
		}
		if (c >= '0' && c <= '9')
		{
			++s->pos;
			while (s->pos < n && (is_id_char(d[s->pos]) || d[s->pos] == '.')) ++s->pos;
			return tok_of(ld_string_make(d + off, s->pos - off), (uint32_t)off, ln, col, LT_OTHER);
		}
		if (c == ':' && s->pos + 1 < n && d[s->pos + 1] == ':')
		{
			s->pos += 2;
			return tok_of(dd_string_cstr("::"), (uint32_t)off, ln, col, LT_PUNCT);
		}
		if (c == '=' && s->pos + 1 < n && d[s->pos + 1] == '>')
		{
			s->pos += 2;
			return tok_of(dd_string_cstr("=>"), (uint32_t)off, ln, col, LT_PUNCT);
		}
		if (c == '-' && s->pos + 1 < n && d[s->pos + 1] == '>')
		{
			s->pos += 2;
			return tok_of(dd_string_cstr("->"), (uint32_t)off, ln, col, LT_PUNCT);
		}
		++s->pos;
		return tok_of(ld_string_make(d + off, 1), (uint32_t)off, ln, col, LT_PUNCT);
	}
	return tok_of(ld_string_make(NULL, 0), (uint32_t)s->pos, s->line, (uint32_t)(s->pos - s->line_start), LT_END);
}

// Skips the braced body whose '{' has just been read, through its '}'. Each identifier of the body of two bytes or more goes to
// on_ident; the metrics are the body's closing line, its Cognitive Complexity and its deepest nesting.
static rt_block_metrics clike_skip_body(clike* s, const rt_ident_fn on_ident, void* ctx)
{
	const uint8_t* d = s->src.p;
	const size_t n = s->src.len;
	int32_t depth = 1;
	int32_t paren_depth = 0;
	uint32_t ctrl_depth = 0;
	uint64_t ctrl_mask = 0;
	bool expect_ctrl_brace = false;
	uint32_t complexity = 0;
	uint32_t max_nesting = 0;
	bool after_else = false;
	uint8_t last_logic_op = 0;

	while (s->pos < n)
	{
		const uint8_t c = d[s->pos];
		if (c == '\n')
		{
			++s->pos;
			++s->line;
			s->line_start = s->pos;
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r')
		{
			++s->pos;
			continue;
		}
		if (c == '{')
		{
			if (expect_ctrl_brace && depth < 64)
			{
				ctrl_mask |= UINT64_C(1) << depth;
				++ctrl_depth;
				if (ctrl_depth > max_nesting) max_nesting = ctrl_depth;
			}
			expect_ctrl_brace = false;
			++depth;
			after_else = false;
			last_logic_op = 0;
			++s->pos;
			continue;
		}
		if (c == '}')
		{
			expect_ctrl_brace = false;
			after_else = false;
			last_logic_op = 0;
			++s->pos;
			--depth;
			if (depth == 0) return metrics_of(s->line, complexity, max_nesting);
			if (depth > 0 && depth < 64 && (ctrl_mask & (UINT64_C(1) << depth)) != 0)
			{
				ctrl_mask &= ~(UINT64_C(1) << depth);
				if (ctrl_depth > 0) --ctrl_depth;
			}
			continue;
		}
		if (c == '/' && s->pos + 1 < n)
		{
			if (d[s->pos + 1] == '/')
			{
				clike_line_comment(s);
				continue;
			}
			if (d[s->pos + 1] == '*')
			{
				clike_block_comment(s, s->lang == RT_LANG_RUST);
				continue;
			}
		}
		if (clike_string(s)) continue;
		if ((c == '&' || c == '|') && s->pos + 1 < n && d[s->pos + 1] == c)
		{
			if (last_logic_op != c)
			{
				++complexity;
				last_logic_op = c;
			}
			s->pos += 2;
			continue;
		}
		if (c == '?' && s->lang != RT_LANG_RUST &&
		    !(s->pos + 1 < n && (d[s->pos + 1] == '.' || d[s->pos + 1] == '?' || d[s->pos + 1] == '[')))
		{
			complexity += 1u + ctrl_depth;
			if (ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
			last_logic_op = 0;
			++s->pos;
			continue;
		}
		if (c == '(')
		{
			++paren_depth;
			++s->pos;
			continue;
		}
		if (c == ';')
		{
			last_logic_op = 0;
			after_else = false;
			if (paren_depth == 0) expect_ctrl_brace = false;
			++s->pos;
			continue;
		}
		if (c == ')')
		{
			if (paren_depth > 0) --paren_depth;
			last_logic_op = 0;
			after_else = false;
			++s->pos;
			continue;
		}
		if (c == ',')
		{
			last_logic_op = 0;
			after_else = false;
			++s->pos;
			continue;
		}
		if (is_id_start(c))
		{
			const size_t s0 = s->pos++;
			while (s->pos < n && is_id_char(d[s->pos])) ++s->pos;
			const dd_string id = ld_string_make(d + s0, s->pos - s0);
			if (id.len >= 2 && id.len <= 7)
			{
				if (is_text(id, "if"))
				{
					complexity += after_else ? 1u : 1u + ctrl_depth;
					if (!after_else && ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
					after_else = false;
					expect_ctrl_brace = true;
					last_logic_op = 0;
					continue;
				}
				if (is_text(id, "else"))
				{
					after_else = true;
					expect_ctrl_brace = true;
					last_logic_op = 0;
					continue;
				}
				if (is_text(id, "for") || is_text(id, "foreach") || is_text(id, "while") || is_text(id, "loop") ||
				    is_text(id, "match") || is_text(id, "switch") || is_text(id, "catch"))
				{
					complexity += 1u + ctrl_depth;
					if (ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
					after_else = false;
					expect_ctrl_brace = true;
					last_logic_op = 0;
					continue;
				}
			}
			after_else = false;
			if (on_ident != NULL && id.len >= 2) on_ident(ctx, id);
			continue;
		}
		++s->pos;
	}
	return metrics_of(s->line, complexity, max_nesting);
}

// ---------------------------------------------------------------------------------------------------------------------
// The parse: its symbols, includes and scopes, and their names
// ---------------------------------------------------------------------------------------------------------------------

typedef struct lang_scope
{
	uint32_t name; // the scope's name, its offset in the context's pool
	uint32_t len;
	size_t sym;     // the symbol the scope declares, or lang_npos
	int32_t indent; // Python: the indentation of the line that opened it
} lang_scope;

typedef struct lang_ctx
{
	dd_arena* scratch;
	rt_names* names;
	uint32_t file;
	rt_ident_fn on_ident;
	void* ident_ctx;
	rt_language lang;
	lang_list symbols;  // rt_symbol
	lang_list includes; // rt_include
	lang_list scopes;   // lang_scope
	lang_list pool;     // the scopes' names
	lang_list joined;   // the scope a symbol is in, as it is interned
	bool failed;
} lang_ctx;

static rt_symbol* sym_at(lang_ctx* c, const size_t i)
{
	return (rt_symbol*)c->symbols.p + i;
}

static lang_scope* scope_at(lang_ctx* c, const size_t i)
{
	return (lang_scope*)c->scopes.p + i;
}

// The identifiers the caller wants: two bytes or more, and no keyword of the language.
static void ctx_feed(lang_ctx* c, const dd_string id)
{
	if (c->on_ident == NULL || id.len < 2 || is_keyword(c->lang, id)) return;
	c->on_ident(c->ident_ctx, id);
}

static void feed_cb(void* ctx, const dd_string id)
{
	ctx_feed((lang_ctx*)ctx, id);
}

static size_t emit(lang_ctx* c, const dd_string scope, const dd_string name, const rt_symbol_kind kind,
                   const lang_tok tok, const bool is_def)
{
	if (name.len == 0) return lang_npos;
	rt_symbol s;
	memset(&s, 0, sizeof s);
	s.name = rt_names_id(c->names, name);
	s.scope = rt_names_id(c->names, scope);
	s.file = c->file;
	s.offset = tok.offset;
	s.line = tok.line;
	s.end_line = tok.line;
	s.column = tok.col > UINT16_MAX ? UINT16_MAX : (uint16_t)tok.col;
	s.kind = (uint8_t)kind;
	s.flags = is_def ? (uint8_t)RT_SYMBOL_DEFINITION : 0;
	if (!list_push(c->scratch, &c->symbols, sizeof s, &s))
	{
		c->failed = true;
		return lang_npos;
	}
	return c->symbols.len / sizeof(rt_symbol) - 1;
}

// The scopes' names, from the outermost, each after the last with sep between; prefix comes first. The text lives in joined.
static dd_string join_scopes(lang_ctx* c, const dd_string prefix, const char* sep)
{
	const dd_string sep_text = dd_string_cstr(sep);
	c->joined.len = 0;
	if (!list_append(c->scratch, &c->joined, prefix)) c->failed = true;
	for (size_t i = 0; i < c->scopes.len / sizeof(lang_scope); ++i)
	{
		const lang_scope* s = scope_at(c, i);
		if (s->len == 0) continue;
		if (c->joined.len != 0 && !list_append(c->scratch, &c->joined, sep_text)) c->failed = true;
		if (!list_append(c->scratch, &c->joined, ld_string_make(c->pool.p + s->name, s->len))) c->failed = true;
	}
	return list_text(&c->joined);
}

static size_t emit_in(lang_ctx* c, const dd_string prefix, const char* sep, const dd_string name,
                      const rt_symbol_kind kind, const lang_tok tok, const bool is_def)
{
	const dd_string scope = join_scopes(c, prefix, sep);
	return emit(c, scope, name, kind, tok, is_def);
}

static void scope_push(lang_ctx* c, const dd_string name, const size_t sym, const int32_t indent)
{
	lang_scope s;
	s.name = (uint32_t)c->pool.len;
	s.len = (uint32_t)name.len;
	s.sym = sym;
	s.indent = indent;
	if (!list_append(c->scratch, &c->pool, name) || !list_push(c->scratch, &c->scopes, sizeof s, &s)) c->failed = true;
}

static void scope_pop(lang_ctx* c)
{
	if (c->scopes.len != 0) c->scopes.len -= sizeof(lang_scope);
}

static void include_push(lang_ctx* c, const dd_string name, const uint32_t line, const bool angled)
{
	rt_include inc;
	memset(&inc, 0, sizeof inc);
	inc.name = rt_names_id(c->names, name);
	inc.line = line;
	inc.angled = angled ? 1 : 0;
	if (!list_push(c->scratch, &c->includes, sizeof inc, &inc)) c->failed = true;
}

// A symbol's body: its closing line, and with metrics its complexity and nesting.
static void set_body(lang_ctx* c, const size_t idx, const rt_block_metrics bm, const bool metrics)
{
	if (idx >= c->symbols.len / sizeof(rt_symbol)) return;
	rt_symbol* s = sym_at(c, idx);
	s->end_line = s->line > bm.end_line ? s->line : bm.end_line;
	if (!metrics) return;
	s->complexity = bm.complexity;
	s->max_nesting = bm.max_nesting;
}

// A brace that closes a scope at line: the scope's symbol ends there.
static void close_brace(lang_ctx* c, const uint32_t line)
{
	if (c->scopes.len == 0) return;
	const size_t idx = scope_at(c, c->scopes.len / sizeof(lang_scope) - 1)->sym;
	if (idx < c->symbols.len / sizeof(rt_symbol))
	{
		rt_symbol* s = sym_at(c, idx);
		s->end_line = s->line > line ? s->line : line;
	}
	scope_pop(c);
}

// The scopes still open at the end of the text end where it does.
static void close_open(lang_ctx* c, const uint32_t eof_line)
{
	for (size_t i = 0; i < c->scopes.len / sizeof(lang_scope); ++i)
	{
		const size_t idx = scope_at(c, i)->sym;
		if (idx < c->symbols.len / sizeof(rt_symbol) && sym_at(c, idx)->end_line < eof_line)
			sym_at(c, idx)->end_line = eof_line;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Rust
// ---------------------------------------------------------------------------------------------------------------------

typedef struct rust_state
{
	clike sc;
	rt_symbol_kind pending;
	bool in_impl;
	bool in_use;
	bool expect_name;
	bool saw_for_in_impl;
	lang_tok name_tok;
	dd_string impl_target;
	lang_list use_path;
	uint32_t use_line;
	int32_t paren;
	int32_t bracket;
	int32_t angle;
} rust_state;

static void rust_reset(rust_state* s)
{
	s->pending = RT_SYM_UNKNOWN;
	s->in_impl = false;
	s->in_use = false;
	s->expect_name = false;
	s->saw_for_in_impl = false;
	memset(&s->name_tok, 0, sizeof s->name_tok);
	s->impl_target = ld_string_make(NULL, 0);
	s->use_path.len = 0;
	s->angle = 0;
}

static void rust_punct(lang_ctx* c, rust_state* s, const lang_tok t)
{
	const dd_string p = t.text;
	if (is_text(p, "("))
	{
		++s->paren;
		return;
	}
	if (is_text(p, ")"))
	{
		if (s->paren > 0) --s->paren;
		return;
	}
	if (is_text(p, "["))
	{
		++s->bracket;
		return;
	}
	if (is_text(p, "]"))
	{
		if (s->bracket > 0) --s->bracket;
		return;
	}
	if (s->paren > 0 || s->bracket > 0) return;
	if (is_text(p, "<") && (s->in_impl || s->pending != RT_SYM_UNKNOWN))
	{
		++s->angle;
		return;
	}
	if (is_text(p, ">") && s->angle > 0)
	{
		--s->angle;
		return;
	}
	if (s->angle > 0) return;
	if (is_text(p, "::"))
	{
		if (s->in_use && s->use_path.len != 0 && !list_append(c->scratch, &s->use_path, dd_string_cstr("::")))
			c->failed = true;
		return;
	}
	if (is_text(p, "!")) return;
	if (is_text(p, "{"))
	{
		if (s->in_use)
		{
			size_t len = s->use_path.len;
			if (len >= 2 && s->use_path.p[len - 1] == ':' && s->use_path.p[len - 2] == ':') len -= 2;
			if (len != 0) include_push(c, ld_string_make(s->use_path.p, len), s->use_line, false);
			(void)clike_skip_body(&s->sc, feed_cb, c);
			rust_reset(s);
			return;
		}
		if (s->in_impl)
		{
			scope_push(c, s->impl_target, lang_npos, 0);
			rust_reset(s);
			return;
		}
		if (s->pending == RT_SYM_FUNCTION)
		{
			const size_t idx = emit_in(c, ld_string_make(NULL, 0), "::", s->name_tok.text, RT_SYM_FUNCTION, s->name_tok,
			                           true);
			set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), true);
			rust_reset(s);
			return;
		}
		if (s->pending == RT_SYM_MODULE || s->pending == RT_SYM_STRUCT || s->pending == RT_SYM_ENUM ||
		    s->pending == RT_SYM_TRAIT || s->pending == RT_SYM_UNION)
		{
			const size_t idx = emit_in(c, ld_string_make(NULL, 0), "::", s->name_tok.text, s->pending, s->name_tok,
			                           true);
			if (s->pending == RT_SYM_MODULE || s->pending == RT_SYM_TRAIT) scope_push(c, s->name_tok.text, idx, 0);
			else set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), false);
			rust_reset(s);
			return;
		}
		if (s->pending == RT_SYM_MACRO)
		{
			const size_t idx = emit_in(c, ld_string_make(NULL, 0), "::", s->name_tok.text, RT_SYM_MACRO, s->name_tok,
			                           true);
			set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), false);
			rust_reset(s);
			return;
		}
		(void)clike_skip_body(&s->sc, feed_cb, c);
		rust_reset(s);
		return;
	}
	if (is_text(p, "}"))
	{
		close_brace(c, t.line);
		rust_reset(s);
		return;
	}
	if (is_text(p, ";"))
	{
		if (s->in_use && s->use_path.len != 0) include_push(c, list_text(&s->use_path), s->use_line, false);
		else if (s->pending == RT_SYM_MODULE && s->name_tok.text.len != 0)
		{
			emit_in(c, ld_string_make(NULL, 0), "::", s->name_tok.text, RT_SYM_MODULE, s->name_tok, false);
			include_push(c, s->name_tok.text, s->name_tok.line, true);
		}
		else if (s->pending != RT_SYM_UNKNOWN && s->name_tok.text.len != 0)
		{
			const bool is_def = s->pending == RT_SYM_STRUCT || s->pending == RT_SYM_TYPE_ALIAS ||
			                    s->pending == RT_SYM_VARIABLE;
			emit_in(c, ld_string_make(NULL, 0), "::", s->name_tok.text, s->pending, s->name_tok, is_def);
		}
		rust_reset(s);
	}
}

static void rust_word(lang_ctx* c, rust_state* s, const lang_tok t)
{
	if (s->in_use)
	{
		if (is_text(t.text, "as")) return;
		if (!list_append(c->scratch, &s->use_path, t.text)) c->failed = true;
		return;
	}
	if (s->in_impl)
	{
		if (is_text(t.text, "for"))
		{
			s->saw_for_in_impl = true;
			s->impl_target = ld_string_make(NULL, 0);
			return;
		}
		if (is_text(t.text, "where")) return;
		if (!is_keyword(RT_LANG_RUST, t.text)) s->impl_target = t.text;
		return;
	}
	if (s->expect_name)
	{
		s->name_tok = t;
		s->expect_name = false;
		return;
	}
	if (is_text(t.text, "fn"))
	{
		s->pending = RT_SYM_FUNCTION;
		s->expect_name = true;
	}
	else if (is_text(t.text, "struct"))
	{
		s->pending = RT_SYM_STRUCT;
		s->expect_name = true;
	}
	else if (is_text(t.text, "enum"))
	{
		s->pending = RT_SYM_ENUM;
		s->expect_name = true;
	}
	else if (is_text(t.text, "trait"))
	{
		s->pending = RT_SYM_TRAIT;
		s->expect_name = true;
	}
	else if (is_text(t.text, "union"))
	{
		s->pending = RT_SYM_UNION;
		s->expect_name = true;
	}
	else if (is_text(t.text, "mod"))
	{
		s->pending = RT_SYM_MODULE;
		s->expect_name = true;
	}
	else if (is_text(t.text, "type"))
	{
		s->pending = RT_SYM_TYPE_ALIAS;
		s->expect_name = true;
	}
	else if (is_text(t.text, "const") || is_text(t.text, "static"))
	{
		if (s->pending == RT_SYM_UNKNOWN)
		{
			s->pending = RT_SYM_VARIABLE;
			s->expect_name = true;
		}
	}
	else if (is_text(t.text, "impl"))
	{
		s->in_impl = true;
		s->saw_for_in_impl = false;
		s->impl_target = ld_string_make(NULL, 0);
	}
	else if (is_text(t.text, "use"))
	{
		s->in_use = true;
		s->use_path.len = 0;
		s->use_line = t.line;
	}
	else if (is_text(t.text, "macro_rules"))
	{
		s->pending = RT_SYM_MACRO;
		s->expect_name = true;
	}
}

static void parse_rust(lang_ctx* c, const dd_string text)
{
	rust_state s;
	memset(&s, 0, sizeof s);
	clike_init(&s.sc, text, RT_LANG_RUST);
	s.pending = RT_SYM_UNKNOWN;
	for (lang_tok t = clike_next(&s.sc); t.kind != LT_END && !c->failed; t = clike_next(&s.sc))
	{
		if (t.kind == LT_IDENT) ctx_feed(c, t.text);
		if (t.kind == LT_PUNCT)
		{
			rust_punct(c, &s, t);
			continue;
		}
		if (s.paren > 0 || s.bracket > 0 || s.angle > 0 || t.kind != LT_IDENT) continue;
		rust_word(c, &s, t);
	}
	close_open(c, s.sc.line);
}

// ---------------------------------------------------------------------------------------------------------------------
// C#
// ---------------------------------------------------------------------------------------------------------------------

typedef struct csharp_state
{
	clike sc;
	rt_symbol_kind tag_kind;
	bool expect_tag;
	bool in_using;
	bool in_base_or_where;
	bool saw_assign;
	bool saw_arrow;
	bool is_method;
	bool is_delegate;
	lang_tok tag_tok;
	lang_list ns_accum;
	lang_list using_accum;
	lang_list file_namespace;
	uint32_t using_line;
	lang_tok last_ident;
	lang_tok method_tok;
	int32_t paren;
	int32_t bracket;
	int32_t angle;
	int32_t ident_count;
} csharp_state;

static void csharp_reset(csharp_state* s)
{
	s->tag_kind = RT_SYM_UNKNOWN;
	s->expect_tag = false;
	s->in_using = false;
	s->in_base_or_where = false;
	s->saw_assign = false;
	s->saw_arrow = false;
	s->is_method = false;
	s->is_delegate = false;
	memset(&s->tag_tok, 0, sizeof s->tag_tok);
	s->ns_accum.len = 0;
	s->using_accum.len = 0;
	memset(&s->last_ident, 0, sizeof s->last_ident);
	memset(&s->method_tok, 0, sizeof s->method_tok);
	s->angle = 0;
	s->ident_count = 0;
}

static size_t csharp_emit(lang_ctx* c, const csharp_state* s, const dd_string name, const rt_symbol_kind kind,
                          const lang_tok tok, const bool is_def)
{
	return emit_in(c, list_text(&s->file_namespace), ".", name, kind, tok, is_def);
}

static void csharp_open(lang_ctx* c, csharp_state* s)
{
	if (s->tag_kind == RT_SYM_NAMESPACE)
	{
		const dd_string name = list_text(&s->ns_accum);
		const size_t idx = csharp_emit(c, s, name, RT_SYM_NAMESPACE, s->tag_tok, true);
		scope_push(c, name, idx, 0);
		csharp_reset(s);
		return;
	}
	if (s->tag_kind == RT_SYM_CLASS || s->tag_kind == RT_SYM_STRUCT || s->tag_kind == RT_SYM_INTERFACE ||
	    s->tag_kind == RT_SYM_ENUM)
	{
		const size_t idx = csharp_emit(c, s, s->tag_tok.text, s->tag_kind, s->tag_tok, true);
		if (s->tag_kind == RT_SYM_ENUM) set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), false);
		else scope_push(c, s->tag_tok.text, idx, 0);
		csharp_reset(s);
		return;
	}
	if (s->is_method && s->method_tok.text.len != 0)
	{
		const size_t idx = csharp_emit(c, s, s->method_tok.text, RT_SYM_FUNCTION, s->method_tok, true);
		set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), true);
		csharp_reset(s);
		return;
	}
	if (!s->saw_assign && !s->saw_arrow && s->last_ident.text.len != 0 && s->ident_count >= 1 && c->scopes.len != 0)
	{
		const size_t idx = csharp_emit(c, s, s->last_ident.text, RT_SYM_PROPERTY, s->last_ident, true);
		set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), true);
		csharp_reset(s);
		return;
	}
	(void)clike_skip_body(&s->sc, feed_cb, c);
	csharp_reset(s);
}

static void csharp_semicolon(lang_ctx* c, csharp_state* s)
{
	if (s->tag_kind == RT_SYM_NAMESPACE && s->ns_accum.len != 0)
	{
		csharp_emit(c, s, list_text(&s->ns_accum), RT_SYM_NAMESPACE, s->tag_tok, true);
		s->file_namespace.len = 0;
		if (!list_append(c->scratch, &s->file_namespace, list_text(&s->ns_accum))) c->failed = true;
	}
	else if (s->in_using && s->using_accum.len != 0) include_push(c, list_text(&s->using_accum), s->using_line, false);
	else if (s->tag_kind != RT_SYM_UNKNOWN && s->tag_tok.text.len != 0)
		csharp_emit(c, s, s->tag_tok.text, s->tag_kind, s->tag_tok, true);
	else if (s->is_delegate && s->method_tok.text.len != 0)
		csharp_emit(c, s, s->method_tok.text, RT_SYM_DELEGATE, s->method_tok, true);
	else if (s->is_method && s->method_tok.text.len != 0)
		csharp_emit(c, s, s->method_tok.text, RT_SYM_FUNCTION, s->method_tok, s->saw_arrow);
	else if (s->saw_arrow && s->last_ident.text.len != 0)
		csharp_emit(c, s, s->last_ident.text, RT_SYM_PROPERTY, s->last_ident, true);
	csharp_reset(s);
}

static void csharp_punct(lang_ctx* c, csharp_state* s, const lang_tok t)
{
	const dd_string p = t.text;
	if (is_text(p, "("))
	{
		if (s->paren == 0 && s->bracket == 0 && s->angle == 0 && !s->saw_assign && !s->saw_arrow &&
		    !s->in_base_or_where && s->tag_kind == RT_SYM_UNKNOWN && s->last_ident.text.len != 0)
		{
			s->is_method = true;
			s->method_tok = s->last_ident;
		}
		++s->paren;
		return;
	}
	if (is_text(p, ")"))
	{
		if (s->paren > 0) --s->paren;
		return;
	}
	if (is_text(p, "["))
	{
		++s->bracket;
		return;
	}
	if (is_text(p, "]"))
	{
		if (s->bracket > 0) --s->bracket;
		return;
	}
	if (s->paren > 0 || s->bracket > 0) return;
	if (is_text(p, "<") && !s->saw_assign && !s->saw_arrow)
	{
		++s->angle;
		return;
	}
	if (is_text(p, ">") && s->angle > 0)
	{
		--s->angle;
		return;
	}
	if (s->angle > 0) return;
	if (is_text(p, "."))
	{
		if (s->tag_kind == RT_SYM_NAMESPACE && s->ns_accum.len != 0)
		{
			if (!list_append(c->scratch, &s->ns_accum, dd_string_cstr("."))) c->failed = true;
		}
		else if (s->in_using && s->using_accum.len != 0)
		{
			if (!list_append(c->scratch, &s->using_accum, dd_string_cstr("."))) c->failed = true;
		}
		return;
	}
	if (is_text(p, "=>"))
	{
		s->saw_arrow = true;
		return;
	}
	if (is_text(p, "="))
	{
		s->saw_assign = true;
		return;
	}
	if (is_text(p, ":"))
	{
		s->in_base_or_where = true;
		return;
	}
	if (is_text(p, "{"))
	{
		csharp_open(c, s);
		return;
	}
	if (is_text(p, "}"))
	{
		close_brace(c, t.line);
		csharp_reset(s);
		return;
	}
	if (is_text(p, ";")) csharp_semicolon(c, s);
}

static void csharp_word(lang_ctx* c, csharp_state* s, const lang_tok t)
{
	if (s->in_using)
	{
		if (is_text(t.text, "static") || is_text(t.text, "global")) return;
		if (!s->saw_assign && !list_append(c->scratch, &s->using_accum, t.text)) c->failed = true;
		return;
	}
	if (s->tag_kind == RT_SYM_NAMESPACE)
	{
		if (s->ns_accum.len == 0) s->tag_tok = t;
		if (!list_append(c->scratch, &s->ns_accum, t.text)) c->failed = true;
		return;
	}
	if (s->expect_tag)
	{
		if (is_text(t.text, "class"))
		{
			s->tag_kind = RT_SYM_CLASS;
			return;
		}
		if (is_text(t.text, "struct"))
		{
			s->tag_kind = RT_SYM_STRUCT;
			return;
		}
		s->tag_tok = t;
		s->expect_tag = false;
		return;
	}
	if (s->in_base_or_where || s->saw_assign || s->saw_arrow) return;

	if (is_text(t.text, "namespace"))
	{
		s->tag_kind = RT_SYM_NAMESPACE;
		s->ns_accum.len = 0;
	}
	else if (is_text(t.text, "using") && s->ident_count == 0 && !s->is_method)
	{
		s->in_using = true;
		s->using_accum.len = 0;
		s->using_line = t.line;
	}
	else if (is_text(t.text, "class"))
	{
		s->tag_kind = RT_SYM_CLASS;
		s->expect_tag = true;
	}
	else if (is_text(t.text, "struct") || is_text(t.text, "record"))
	{
		s->tag_kind = RT_SYM_STRUCT;
		s->expect_tag = true;
	}
	else if (is_text(t.text, "interface"))
	{
		s->tag_kind = RT_SYM_INTERFACE;
		s->expect_tag = true;
	}
	else if (is_text(t.text, "enum"))
	{
		s->tag_kind = RT_SYM_ENUM;
		s->expect_tag = true;
	}
	else if (is_text(t.text, "delegate")) s->is_delegate = true;
	else if (is_text(t.text, "where")) s->in_base_or_where = true;
	else if (!is_keyword(RT_LANG_CSHARP, t.text))
	{
		s->last_ident = t;
		++s->ident_count;
	}
}

static void parse_csharp(lang_ctx* c, const dd_string text)
{
	csharp_state s;
	memset(&s, 0, sizeof s);
	clike_init(&s.sc, text, RT_LANG_CSHARP);
	s.tag_kind = RT_SYM_UNKNOWN;
	for (lang_tok t = clike_next(&s.sc); t.kind != LT_END && !c->failed; t = clike_next(&s.sc))
	{
		if (t.kind == LT_IDENT) ctx_feed(c, t.text);
		if (t.kind == LT_PUNCT)
		{
			csharp_punct(c, &s, t);
			continue;
		}
		if (s.paren > 0 || s.bracket > 0 || s.angle > 0 || t.kind != LT_IDENT) continue;
		csharp_word(c, &s, t);
	}
	close_open(c, s.sc.line);
}

// ---------------------------------------------------------------------------------------------------------------------
// TypeScript and JavaScript
// ---------------------------------------------------------------------------------------------------------------------

typedef struct ts_state
{
	clike sc;
	rt_symbol_kind kind;
	bool expect_name;
	bool in_import;
	bool saw_from;
	bool expect_require_lparen;
	bool in_require;
	bool is_method;
	bool saw_assign;
	lang_tok name_tok;
	lang_tok last_ident;
	int32_t paren;
	int32_t bracket;
	int32_t angle;
} ts_state;

static void ts_reset(ts_state* s)
{
	s->kind = RT_SYM_UNKNOWN;
	s->expect_name = false;
	s->in_import = false;
	s->saw_from = false;
	s->expect_require_lparen = false;
	s->in_require = false;
	s->is_method = false;
	s->saw_assign = false;
	memset(&s->name_tok, 0, sizeof s->name_tok);
	memset(&s->last_ident, 0, sizeof s->last_ident);
	s->angle = 0;
}

static size_t ts_emit(lang_ctx* c, const dd_string name, const rt_symbol_kind kind, const lang_tok tok,
                      const bool is_def)
{
	return emit_in(c, ld_string_make(NULL, 0), ".", name, kind, tok, is_def);
}

static void ts_open(lang_ctx* c, ts_state* s)
{
	if (s->in_import)
	{
		(void)clike_skip_body(&s->sc, feed_cb, c);
		return;
	}
	if (s->kind == RT_SYM_CLASS || s->kind == RT_SYM_INTERFACE || s->kind == RT_SYM_NAMESPACE)
	{
		const size_t idx = ts_emit(c, s->name_tok.text, s->kind, s->name_tok, true);
		scope_push(c, s->name_tok.text, idx, 0);
		ts_reset(s);
		return;
	}
	if (s->kind == RT_SYM_ENUM || s->kind == RT_SYM_FUNCTION || s->is_method)
	{
		const rt_symbol_kind k = s->is_method ? RT_SYM_FUNCTION : s->kind;
		const size_t idx = ts_emit(c, s->name_tok.text, k, s->name_tok, true);
		set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), k == RT_SYM_FUNCTION);
		ts_reset(s);
		return;
	}
	if (s->kind == RT_SYM_VARIABLE && s->name_tok.text.len != 0 && s->saw_assign)
	{
		const size_t idx = ts_emit(c, s->name_tok.text, RT_SYM_FUNCTION, s->name_tok, true);
		set_body(c, idx, clike_skip_body(&s->sc, feed_cb, c), true);
		ts_reset(s);
		return;
	}
	(void)clike_skip_body(&s->sc, feed_cb, c);
	ts_reset(s);
}

static void ts_punct(lang_ctx* c, ts_state* s, const lang_tok t)
{
	const dd_string p = t.text;
	if (is_text(p, "("))
	{
		if (s->expect_require_lparen)
		{
			s->expect_require_lparen = false;
			s->in_require = true;
		}
		else if (s->paren == 0 && s->bracket == 0 && s->angle == 0 && !s->saw_assign && c->scopes.len != 0 &&
		         s->kind == RT_SYM_UNKNOWN && s->last_ident.text.len != 0)
		{
			s->is_method = true;
			s->name_tok = s->last_ident;
		}
		++s->paren;
		return;
	}
	s->expect_require_lparen = false;
	if (is_text(p, ")"))
	{
		if (s->paren > 0) --s->paren;
		s->in_require = false;
		return;
	}
	if (is_text(p, "["))
	{
		++s->bracket;
		return;
	}
	if (is_text(p, "]"))
	{
		if (s->bracket > 0) --s->bracket;
		return;
	}
	if (s->paren > 0 || s->bracket > 0) return;
	if (is_text(p, "<") && s->kind != RT_SYM_UNKNOWN)
	{
		++s->angle;
		return;
	}
	if (is_text(p, ">") && s->angle > 0)
	{
		--s->angle;
		return;
	}
	if (s->angle > 0) return;
	if (is_text(p, "="))
	{
		s->saw_assign = true;
		return;
	}
	if (is_text(p, "{"))
	{
		ts_open(c, s);
		return;
	}
	if (is_text(p, "}"))
	{
		close_brace(c, t.line);
		ts_reset(s);
		return;
	}
	if (is_text(p, ";"))
	{
		if (s->kind == RT_SYM_TYPE_ALIAS && s->name_tok.text.len != 0)
			ts_emit(c, s->name_tok.text, RT_SYM_TYPE_ALIAS, s->name_tok, true);
		else if ((s->kind == RT_SYM_FUNCTION || s->is_method) && s->name_tok.text.len != 0)
			ts_emit(c, s->name_tok.text, RT_SYM_FUNCTION, s->name_tok, false);
		ts_reset(s);
	}
}

static void ts_string(lang_ctx* c, ts_state* s, const lang_tok t)
{
	if (s->in_require && t.text.len >= 2)
	{
		const dd_string inner = ld_string_sub(t.text, 1, t.text.len - 2);
		if (inner.len != 0) include_push(c, inner, t.line, false);
		s->in_require = false;
	}
	else if (s->in_import && (s->saw_from || s->last_ident.text.len == 0) && t.text.len >= 2)
	{
		const dd_string inner = ld_string_sub(t.text, 1, t.text.len - 2);
		if (inner.len != 0) include_push(c, inner, t.line, false);
		ts_reset(s);
	}
}

static void ts_word(lang_ctx* c, ts_state* s, const lang_tok t)
{
	if (s->in_import)
	{
		if (is_text(t.text, "from")) s->saw_from = true;
		return;
	}
	if (s->expect_name)
	{
		s->name_tok = t;
		s->expect_name = false;
		return;
	}
	if (is_text(t.text, "require"))
	{
		s->expect_require_lparen = true;
		return;
	}
	s->expect_require_lparen = false;

	if (is_text(t.text, "import"))
	{
		s->in_import = true;
		s->saw_from = false;
	}
	else if (is_text(t.text, "function"))
	{
		s->kind = RT_SYM_FUNCTION;
		s->expect_name = true;
	}
	else if (is_text(t.text, "class"))
	{
		s->kind = RT_SYM_CLASS;
		s->expect_name = true;
	}
	else if (is_text(t.text, "interface"))
	{
		s->kind = RT_SYM_INTERFACE;
		s->expect_name = true;
	}
	else if (is_text(t.text, "enum"))
	{
		s->kind = RT_SYM_ENUM;
		s->expect_name = true;
	}
	else if (is_text(t.text, "type"))
	{
		s->kind = RT_SYM_TYPE_ALIAS;
		s->expect_name = true;
	}
	else if (is_text(t.text, "namespace") || is_text(t.text, "module"))
	{
		s->kind = RT_SYM_NAMESPACE;
		s->expect_name = true;
	}
	else if (is_text(t.text, "const") || is_text(t.text, "let"))
	{
		if (c->scopes.len == 0)
		{
			s->kind = RT_SYM_VARIABLE;
			s->expect_name = true;
		}
	}
	else if (!is_keyword(RT_LANG_TYPESCRIPT, t.text)) s->last_ident = t;
}

static void parse_typescript(lang_ctx* c, const dd_string text)
{
	ts_state s;
	memset(&s, 0, sizeof s);
	clike_init(&s.sc, text, RT_LANG_TYPESCRIPT);
	s.kind = RT_SYM_UNKNOWN;
	for (lang_tok t = clike_next(&s.sc); t.kind != LT_END && !c->failed; t = clike_next(&s.sc))
	{
		if (t.kind == LT_IDENT) ctx_feed(c, t.text);
		if (t.kind == LT_STRING)
		{
			ts_string(c, &s, t);
			continue;
		}
		if (t.kind == LT_PUNCT)
		{
			ts_punct(c, &s, t);
			continue;
		}
		if (s.paren > 0 || s.bracket > 0 || s.angle > 0 || t.kind != LT_IDENT) continue;
		ts_word(c, &s, t);
	}
	close_open(c, s.sc.line);
}

// ---------------------------------------------------------------------------------------------------------------------
// Python: the indentation of each line says where a class or a function ends
// ---------------------------------------------------------------------------------------------------------------------

static void python_close(lang_ctx* c, const int32_t indent, const uint32_t end_line)
{
	while (c->scopes.len != 0 && scope_at(c, c->scopes.len / sizeof(lang_scope) - 1)->indent >= indent)
	{
		const size_t idx = scope_at(c, c->scopes.len / sizeof(lang_scope) - 1)->sym;
		if (idx < c->symbols.len / sizeof(rt_symbol))
		{
			rt_symbol* s = sym_at(c, idx);
			s->end_line = s->line > end_line ? s->line : end_line;
		}
		scope_pop(c);
	}
}

static void python_complexity(lang_ctx* c, const size_t fn, const uint32_t delta, const uint32_t level)
{
	rt_symbol* s = sym_at(c, fn);
	const uint32_t next = (uint32_t)s->complexity + delta;
	s->complexity = next > UINT16_MAX ? UINT16_MAX : (uint16_t)next;
	if (level > s->max_nesting) s->max_nesting = level > UINT8_MAX ? UINT8_MAX : (uint8_t)level;
}

// A line that opens with a class or def: its symbol, and its scope, whose name is its own.
static void python_definition(lang_ctx* c, const dd_string rest, const bool is_cls, const size_t kw_len,
                              const size_t column, const uint32_t offset, const uint32_t line_no, const int32_t indent)
{
	size_t ne = kw_len;
	while (ne < rest.len && is_id_char(rest.p[ne])) ++ne;
	if (ne == kw_len) return;

	const dd_string name = ld_string_sub(rest, kw_len, ne - kw_len);
	const dd_string scope = join_scopes(c, ld_string_make(NULL, 0), ".");
	rt_symbol s;
	memset(&s, 0, sizeof s);
	s.name = rt_names_id(c->names, name);
	s.scope = rt_names_id(c->names, scope);
	s.file = c->file;
	s.offset = offset;
	s.line = line_no;
	s.end_line = line_no;
	s.column = column > UINT16_MAX ? UINT16_MAX : (uint16_t)column;
	s.kind = (uint8_t)(is_cls ? RT_SYM_CLASS : RT_SYM_FUNCTION);
	s.flags = (uint8_t)RT_SYMBOL_DEFINITION;
	if (!list_push(c->scratch, &c->symbols, sizeof s, &s))
	{
		c->failed = true;
		return;
	}
	scope_push(c, name, c->symbols.len / sizeof(rt_symbol) - 1, indent);
}

// A line of code that is no definition: its imports, or the complexity a statement adds to the function it is in.
static void python_statement(lang_ctx* c, const dd_string rest, const int32_t indent, const uint32_t last_code_line,
                             const uint32_t line_no)
{
	if (starts_with(rest, "import ") || starts_with(rest, "from "))
	{
		const size_t off = starts_with(rest, "import ") ? 7 : 5;
		size_t s0 = off;
		size_t s1;
		while (s0 < rest.len && (rest.p[s0] == ' ' || rest.p[s0] == '\t' || rest.p[s0] == '.')) ++s0;
		s1 = s0;
		while (s1 < rest.len && (is_id_char(rest.p[s1]) || rest.p[s1] == '.')) ++s1;
		if (s1 > s0) include_push(c, ld_string_sub(rest, s0, s1 - s0), line_no, false);
		return;
	}

	python_close(c, indent, last_code_line);
	if (c->scopes.len == 0) return;
	const lang_scope* top = scope_at(c, c->scopes.len / sizeof(lang_scope) - 1);
	const size_t fn = top->sym;
	if (fn >= c->symbols.len / sizeof(rt_symbol) || sym_at(c, fn)->kind != RT_SYM_FUNCTION) return;
	const int32_t relative = indent - top->indent - 4 > 0 ? indent - top->indent - 4 : 0;
	const uint32_t nest = (uint32_t)(relative / 4);
	if (starts_with(rest, "elif ")) python_complexity(c, fn, 1, nest + 1);
	else if (starts_with(rest, "if ") || starts_with(rest, "for ") || starts_with(rest, "while ") ||
	         starts_with(rest, "except") || starts_with(rest, "match "))
		python_complexity(c, fn, 1 + nest, nest + 1);
}

static void parse_python(lang_ctx* c, const dd_string text)
{
	const size_t n = text.len;
	size_t pos = has_bom(text) ? 3 : 0;
	uint32_t line_no = 0;
	uint32_t last_code_line = 0;
	uint8_t in_triple = 0;

	while (pos < n && !c->failed)
	{
		const size_t line_start = pos;
		const uint8_t* nl = memchr(text.p + pos, '\n', n - pos);
		const size_t line_end = nl != NULL ? (size_t)(nl - text.p) : n;
		const dd_string raw = ld_string_make(text.p + line_start, line_end - line_start);
		bool code_on_line = false;
		int32_t indent = 0;
		size_t i = 0;
		size_t j;

		pos = line_end < n ? line_end + 1 : n;
		if (in_triple == 0)
		{
			while (i < raw.len && (raw.p[i] == ' ' || raw.p[i] == '\t'))
			{
				indent += raw.p[i] == '\t' ? 4 : 1;
				++i;
			}
		}
		const size_t first_non_space = i;

		for (j = i; j < raw.len;)
		{
			const uint8_t ch = raw.p[j];
			if (in_triple != 0)
			{
				if (ch == in_triple && j + 2 < raw.len && raw.p[j + 1] == in_triple && raw.p[j + 2] == in_triple)
				{
					in_triple = 0;
					j += 3;
				}
				else ++j;
				continue;
			}
			if (ch == '#') break;
			if ((ch == '"' || ch == '\'') && j + 2 < raw.len && raw.p[j + 1] == ch && raw.p[j + 2] == ch)
			{
				in_triple = ch;
				j += 3;
				continue;
			}
			if (ch == '"' || ch == '\'')
			{
				++j;
				while (j < raw.len)
				{
					if (raw.p[j] == '\\' && j + 1 < raw.len) j += 2;
					else if (raw.p[j] == ch)
					{
						++j;
						break;
					}
					else ++j;
				}
				code_on_line = true;
				continue;
			}
			if (is_id_start(ch))
			{
				const size_t s0 = j++;
				while (j < raw.len && is_id_char(raw.p[j])) ++j;
				ctx_feed(c, ld_string_sub(raw, s0, j - s0));
				code_on_line = true;
				continue;
			}
			if (ch != ' ' && ch != '\t' && ch != '\r') code_on_line = true;
			++j;
		}

		if (code_on_line && in_triple == 0)
		{
			const dd_string rest = ld_string_sub(raw, first_non_space, raw.len - first_non_space);
			if (starts_with(rest, "class ") || starts_with(rest, "def ") || starts_with(rest, "async def "))
			{
				const bool is_cls = starts_with(rest, "class ");
				size_t kw_len = is_cls ? 6 : (starts_with(rest, "async def ") ? 10 : 4);
				python_close(c, indent, last_code_line);
				while (kw_len < rest.len && (rest.p[kw_len] == ' ' || rest.p[kw_len] == '\t')) ++kw_len;
				python_definition(c, rest, is_cls, kw_len, first_non_space + kw_len,
				                  (uint32_t)(line_start + first_non_space + kw_len), line_no, indent);
			}
			else python_statement(c, rest, indent, last_code_line, line_no);
			last_code_line = line_no;
		}
		++line_no;
	}
	python_close(c, -1, last_code_line);
}

// ---------------------------------------------------------------------------------------------------------------------
// The public functions
// ---------------------------------------------------------------------------------------------------------------------

static dd_status copy_out(lang_ctx* c, dd_arena* store, rt_parsed_file* out)
{
	const size_t symbols = c->symbols.len / sizeof(rt_symbol);
	const size_t includes = c->includes.len / sizeof(rt_include);
	if (symbols != 0)
	{
		rt_symbol* dst = (rt_symbol*)dd_arena_array(store, symbols, sizeof(rt_symbol), _Alignof(rt_symbol));
		if (dst == NULL) return DD_NO_MEMORY;
		memcpy(dst, c->symbols.p, c->symbols.len);
		out->symbols.p = dst;
		out->symbols.len = symbols;
	}
	if (includes != 0)
	{
		rt_include* dst = (rt_include*)dd_arena_array(store, includes, sizeof(rt_include), _Alignof(rt_include));
		if (dst == NULL) return DD_NO_MEMORY;
		memcpy(dst, c->includes.p, c->includes.len);
		out->includes.p = dst;
		out->includes.len = includes;
	}
	return DD_OK;
}

dd_status rt_lang_parse(rt_language lang, dd_string text, uint32_t file, rt_names* names, rt_ident_fn on_ident,
                        void* ident_ctx, dd_arena* scratch, dd_arena* store, rt_parsed_file* out)
{
	lang_ctx c;
	*out = (rt_parsed_file){0};
	if (lang != RT_LANG_RUST && lang != RT_LANG_CSHARP && lang != RT_LANG_TYPESCRIPT && lang != RT_LANG_PYTHON)
		return DD_INVALID_ARGUMENT;

	memset(&c, 0, sizeof c);
	c.scratch = scratch;
	c.names = names;
	c.file = file;
	c.on_ident = on_ident;
	c.ident_ctx = ident_ctx;
	c.lang = lang;
	switch (lang)
	{
	case RT_LANG_RUST: parse_rust(&c, text); break;
	case RT_LANG_CSHARP: parse_csharp(&c, text); break;
	case RT_LANG_TYPESCRIPT: parse_typescript(&c, text); break;
	case RT_LANG_PYTHON: parse_python(&c, text); break;
	case RT_LANG_NONE:
	case RT_LANG_CPP:
	case RT_LANG_COUNT: break;
	}
	if (c.failed || names->failed) return DD_NO_MEMORY;
	return copy_out(&c, store, out);
}

static void scan_python(const dd_string text, const rt_lang_ident_fn on_ident, void* ctx)
{
	const size_t n = text.len;
	size_t pos = has_bom(text) ? 3 : 0;
	uint32_t line = 0;
	uint8_t in_triple = 0;

	while (pos < n)
	{
		const size_t ls = pos;
		const uint8_t* nl = memchr(text.p + pos, '\n', n - pos);
		const size_t le = nl != NULL ? (size_t)(nl - text.p) : n;
		const dd_string raw = ld_string_make(text.p + ls, le - ls);
		pos = le < n ? le + 1 : n;
		for (size_t j = 0; j < raw.len;)
		{
			const uint8_t ch = raw.p[j];
			if (in_triple != 0)
			{
				if (ch == in_triple && j + 2 < raw.len && raw.p[j + 1] == in_triple && raw.p[j + 2] == in_triple)
				{
					in_triple = 0;
					j += 3;
				}
				else ++j;
				continue;
			}
			if (ch == '#') break;
			if ((ch == '"' || ch == '\'') && j + 2 < raw.len && raw.p[j + 1] == ch && raw.p[j + 2] == ch)
			{
				in_triple = ch;
				j += 3;
				continue;
			}
			if (ch == '"' || ch == '\'')
			{
				++j;
				while (j < raw.len)
				{
					if (raw.p[j] == '\\' && j + 1 < raw.len) j += 2;
					else if (raw.p[j] == ch)
					{
						++j;
						break;
					}
					else ++j;
				}
				continue;
			}
			if (is_id_start(ch))
			{
				const size_t s0 = j++;
				while (j < raw.len && is_id_char(raw.p[j])) ++j;
				on_ident(ctx, ld_string_sub(raw, s0, j - s0), (uint32_t)(ls + s0), line, (uint32_t)s0);
				continue;
			}
			++j;
		}
		++line;
	}
}

void rt_lang_scan_identifiers(rt_language lang, dd_string text, rt_lang_ident_fn on_ident, void* ctx)
{
	if (lang == RT_LANG_CPP)
	{
		rt_lexer lexer;
		rt_token tok;
		rt_lex_init(&lexer, text);
		while (rt_lex_next(&lexer, &tok))
			if (tok.kind == RT_TOK_IDENTIFIER)
				on_ident(ctx, rt_token_text(text, &tok), tok.offset, tok.line, tok.column);
		return;
	}
	if (lang == RT_LANG_PYTHON)
	{
		scan_python(text, on_ident, ctx);
		return;
	}
	clike sc;
	clike_init(&sc, text, lang);
	for (lang_tok t = clike_next(&sc); t.kind != LT_END; t = clike_next(&sc))
		if (t.kind == LT_IDENT) on_ident(ctx, t.text, t.offset, t.line, t.col);
}
