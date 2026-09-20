// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The table-driven lexer of C and C++ (cpp_lex.cpp) and the skipper of braced bodies, with Cognitive Complexity.
// Tokens are offsets into the text the caller keeps, so a lexer allocates nothing.
#include "rt_lex.h"

#include <string.h>

typedef struct rt_keyword_entry
{
	dd_string name;
	rt_keyword kw;
} rt_keyword_entry;

// Sorted by name, bytes then length, for the binary search in rt_keyword_of.
static const rt_keyword_entry keywords[] = {
	{DD_STR("alignas"), RT_KW_ALIGNAS},
	{DD_STR("alignof"), RT_KW_ALIGNOF},
	{DD_STR("and"), RT_KW_OTHER},
	{DD_STR("and_eq"), RT_KW_OTHER},
	{DD_STR("asm"), RT_KW_OTHER},
	{DD_STR("auto"), RT_KW_AUTO},
	{DD_STR("bitand"), RT_KW_OTHER},
	{DD_STR("bitor"), RT_KW_OTHER},
	{DD_STR("bool"), RT_KW_OTHER},
	{DD_STR("break"), RT_KW_OTHER},
	{DD_STR("case"), RT_KW_OTHER},
	{DD_STR("catch"), RT_KW_OTHER},
	{DD_STR("char"), RT_KW_OTHER},
	{DD_STR("char16_t"), RT_KW_OTHER},
	{DD_STR("char32_t"), RT_KW_OTHER},
	{DD_STR("char8_t"), RT_KW_OTHER},
	{DD_STR("class"), RT_KW_CLASS},
	{DD_STR("co_await"), RT_KW_OTHER},
	{DD_STR("co_return"), RT_KW_OTHER},
	{DD_STR("co_yield"), RT_KW_OTHER},
	{DD_STR("compl"), RT_KW_OTHER},
	{DD_STR("concept"), RT_KW_CONCEPT},
	{DD_STR("const"), RT_KW_CONST},
	{DD_STR("const_cast"), RT_KW_OTHER},
	{DD_STR("consteval"), RT_KW_CONSTEVAL},
	{DD_STR("constexpr"), RT_KW_CONSTEXPR},
	{DD_STR("constinit"), RT_KW_CONSTINIT},
	{DD_STR("continue"), RT_KW_OTHER},
	{DD_STR("decltype"), RT_KW_DECLTYPE},
	{DD_STR("default"), RT_KW_OTHER},
	{DD_STR("delete"), RT_KW_OTHER},
	{DD_STR("do"), RT_KW_OTHER},
	{DD_STR("double"), RT_KW_OTHER},
	{DD_STR("dynamic_cast"), RT_KW_OTHER},
	{DD_STR("else"), RT_KW_OTHER},
	{DD_STR("enum"), RT_KW_ENUM},
	{DD_STR("explicit"), RT_KW_EXPLICIT},
	{DD_STR("export"), RT_KW_EXPORT},
	{DD_STR("extern"), RT_KW_EXTERN},
	{DD_STR("false"), RT_KW_OTHER},
	{DD_STR("float"), RT_KW_OTHER},
	{DD_STR("for"), RT_KW_OTHER},
	{DD_STR("friend"), RT_KW_FRIEND},
	{DD_STR("goto"), RT_KW_OTHER},
	{DD_STR("if"), RT_KW_OTHER},
	{DD_STR("inline"), RT_KW_INLINE},
	{DD_STR("int"), RT_KW_OTHER},
	{DD_STR("long"), RT_KW_OTHER},
	{DD_STR("mutable"), RT_KW_MUTABLE},
	{DD_STR("namespace"), RT_KW_NAMESPACE},
	{DD_STR("new"), RT_KW_OTHER},
	{DD_STR("noexcept"), RT_KW_NOEXCEPT},
	{DD_STR("not"), RT_KW_OTHER},
	{DD_STR("not_eq"), RT_KW_OTHER},
	{DD_STR("nullptr"), RT_KW_OTHER},
	{DD_STR("operator"), RT_KW_OPERATOR},
	{DD_STR("or"), RT_KW_OTHER},
	{DD_STR("or_eq"), RT_KW_OTHER},
	{DD_STR("private"), RT_KW_PRIVATE},
	{DD_STR("protected"), RT_KW_PROTECTED},
	{DD_STR("public"), RT_KW_PUBLIC},
	{DD_STR("register"), RT_KW_OTHER},
	{DD_STR("reinterpret_cast"), RT_KW_OTHER},
	{DD_STR("requires"), RT_KW_REQUIRES},
	{DD_STR("return"), RT_KW_RETURN},
	{DD_STR("short"), RT_KW_OTHER},
	{DD_STR("signed"), RT_KW_OTHER},
	{DD_STR("sizeof"), RT_KW_OTHER},
	{DD_STR("static"), RT_KW_STATIC},
	{DD_STR("static_assert"), RT_KW_STATIC_ASSERT},
	{DD_STR("static_cast"), RT_KW_OTHER},
	{DD_STR("struct"), RT_KW_STRUCT},
	{DD_STR("switch"), RT_KW_OTHER},
	{DD_STR("template"), RT_KW_TEMPLATE},
	{DD_STR("this"), RT_KW_OTHER},
	{DD_STR("thread_local"), RT_KW_OTHER},
	{DD_STR("throw"), RT_KW_OTHER},
	{DD_STR("true"), RT_KW_OTHER},
	{DD_STR("try"), RT_KW_OTHER},
	{DD_STR("typedef"), RT_KW_TYPEDEF},
	{DD_STR("typeid"), RT_KW_OTHER},
	{DD_STR("typename"), RT_KW_TYPENAME},
	{DD_STR("union"), RT_KW_UNION},
	{DD_STR("unsigned"), RT_KW_OTHER},
	{DD_STR("using"), RT_KW_USING},
	{DD_STR("virtual"), RT_KW_VIRTUAL},
	{DD_STR("void"), RT_KW_OTHER},
	{DD_STR("volatile"), RT_KW_OTHER},
	{DD_STR("wchar_t"), RT_KW_OTHER},
	{DD_STR("while"), RT_KW_OTHER},
	{DD_STR("xor"), RT_KW_OTHER},
	{DD_STR("xor_eq"), RT_KW_OTHER},
};

// The byte classes the scanners test, as cpp_lex.cpp's character table has them.
static bool is_digit(const uint8_t c)
{
	return c >= '0' && c <= '9';
}

// Bytes at or above 0x80 belong to an identifier, as they do everywhere else in the editor.
static bool is_ident_start(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80;
}

static bool is_ident_char(const uint8_t c)
{
	return is_ident_start(c) || is_digit(c);
}

static bool is_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

static bool is_word(const dd_string s, const char* word)
{
	return dd_string_eq(s, dd_string_cstr(word));
}

// The identifiers that prefix a string literal, and those that prefix a character literal.
static bool is_string_prefix(const dd_string id)
{
	if (id.len == 1) return id.p[0] == 'u' || id.p[0] == 'U' || id.p[0] == 'L' || id.p[0] == 'R';
	if (id.len == 2) return is_word(id, "u8") || is_word(id, "uR") || is_word(id, "UR") || is_word(id, "LR");
	return id.len == 3 && is_word(id, "u8R");
}

static bool is_char_prefix(const dd_string id)
{
	if (id.len == 1) return id.p[0] == 'u' || id.p[0] == 'U' || id.p[0] == 'L';
	return is_word(id, "u8");
}

// The byte ahead of the position, or zero past the end.
static uint8_t peek(const rt_lexer* lx, const size_t ahead)
{
	const size_t at = lx->pos + ahead;
	return at < lx->text.len ? lx->text.p[at] : 0;
}

// The offset one past a backslash-newline at pos, or zero when there is none. Blanks may follow the backslash, as the
// compilers allow.
static size_t splice_end(const rt_lexer* lx, size_t pos)
{
	const size_t n = lx->text.len;
	if (pos >= n || lx->text.p[pos] != '\\') return 0;
	++pos;
	while (pos < n && (lx->text.p[pos] == ' ' || lx->text.p[pos] == '\t' || lx->text.p[pos] == '\r')) ++pos;
	return pos < n && lx->text.p[pos] == '\n' ? pos + 1 : 0;
}

// The number of newlines in s.
static uint32_t count_newlines(const dd_string s)
{
	uint32_t n = 0;
	size_t left = s.len;
	const uint8_t* p = s.p;
	while (left != 0)
	{
		const uint8_t* nl = memchr(p, '\n', left);
		if (nl == NULL) break;
		++n;
		left -= (size_t)(nl - p) + 1;
		p = nl + 1;
	}
	return n;
}

// The offset of the last newline in [from, to); the caller has found one there.
static size_t last_newline(const rt_lexer* lx, const size_t from, const size_t to)
{
	size_t i = to;
	while (i > from && lx->text.p[i - 1] != '\n') --i;
	return i - 1;
}

// A token or a comment that spans [from, to) moves the lexer past the lines it holds.
static void span_lines(rt_lexer* lx, const size_t from, const size_t to)
{
	const uint32_t n = count_newlines(ld_string_make(lx->text.p + from, to - from));
	if (n == 0) return;
	lx->line += n;
	lx->line_start = last_newline(lx, from, to) + 1;
}

// Blanks, newlines and backslash-newlines are skipped; a newline ends a directive, a splice does not.
static void skip_trivia(rt_lexer* lx)
{
	while (lx->pos < lx->text.len)
	{
		const uint8_t c = lx->text.p[lx->pos];
		if (c == '\n')
		{
			++lx->pos;
			++lx->line;
			lx->line_start = lx->pos;
			lx->at_line_start = true;
			lx->in_directive = false;
			continue;
		}
		if (is_space(c))
		{
			++lx->pos;
			continue;
		}
		const size_t after = splice_end(lx, lx->pos);
		if (after != 0)
		{
			lx->pos = after;
			++lx->line;
			lx->line_start = lx->pos;
			lx->at_line_start = true;
			continue;
		}
		break;
	}
}

// A line comment runs to the newline that no backslash escapes.
static void scan_line_comment(rt_lexer* lx)
{
	const uint8_t* d = lx->text.p;
	const size_t size = lx->text.len;
	lx->pos += 2;
	while (lx->pos < size)
	{
		const uint8_t* found = memchr(d + lx->pos, '\n', size - lx->pos);
		if (found == NULL)
		{
			lx->pos = size;
			return;
		}
		const size_t nl = (size_t)(found - d);
		size_t back = nl;
		while (back > lx->pos && (d[back - 1] == ' ' || d[back - 1] == '\t' || d[back - 1] == '\r')) --back;
		if (back > lx->pos && d[back - 1] == '\\')
		{
			lx->pos = nl + 1;
			continue;
		}
		lx->pos = nl;
		return;
	}
}

static void scan_block_comment(rt_lexer* lx)
{
	const uint8_t* d = lx->text.p;
	const size_t size = lx->text.len;
	lx->pos += 2;
	while (lx->pos < size)
	{
		const uint8_t* star = memchr(d + lx->pos, '*', size - lx->pos);
		if (star == NULL)
		{
			lx->pos = size;
			return;
		}
		lx->pos = (size_t)(star - d);
		if (lx->pos + 1 < size && d[lx->pos + 1] == '/')
		{
			lx->pos += 2;
			return;
		}
		++lx->pos;
	}
}

static void scan_ident(rt_lexer* lx)
{
	size_t p = lx->pos;
	while (p < lx->text.len && is_ident_char(lx->text.p[p])) ++p;
	lx->pos = p;
}

// A number takes its digit separators and exponent signs; a quote between digits is a separator, not a character.
static void scan_number(rt_lexer* lx)
{
	if (lx->text.p[lx->pos] == '.') ++lx->pos;
	while (lx->pos < lx->text.len)
	{
		const uint8_t c = lx->text.p[lx->pos];
		if ((c == 'e' || c == 'E' || c == 'p' || c == 'P') && (peek(lx, 1) == '+' || peek(lx, 1) == '-'))
		{
			lx->pos += 2;
			continue;
		}
		if (is_ident_char(c) || c == '.')
		{
			++lx->pos;
			continue;
		}
		if (c == '\'' && is_ident_char(peek(lx, 1)))
		{
			lx->pos += 2;
			continue;
		}
		break;
	}
}

// A quoted literal ends at its quote; an unterminated one ends before its newline, which the caller reads next.
static void scan_quoted(rt_lexer* lx, const uint8_t quote)
{
	++lx->pos;
	while (lx->pos < lx->text.len)
	{
		const uint8_t c = lx->text.p[lx->pos];
		const size_t after = splice_end(lx, lx->pos);
		if (after != 0)
		{
			lx->pos = after;
			continue;
		}
		if (c == '\\' && lx->pos + 1 < lx->text.len)
		{
			lx->pos += 2;
			continue;
		}
		if (c == quote)
		{
			++lx->pos;
			return;
		}
		if (c == '\n') return;
		++lx->pos;
	}
}

// A raw string ends at its closing sequence, which repeats its delimiter. A malformed delimiter reads it as an ordinary string.
static void scan_raw_string(rt_lexer* lx)
{
	enum
	{
		RT_RAW_DELIMITER_MAX = 16,
	};
	const size_t quote = lx->pos;
	const uint8_t* d = lx->text.p;
	++lx->pos;
	const size_t delim_start = lx->pos;
	while (lx->pos < lx->text.len && lx->pos - delim_start <= RT_RAW_DELIMITER_MAX)
	{
		const uint8_t c = d[lx->pos];
		if (c == '(') break;
		if (c == ')' || c == '\\' || c == '"' || c == ' ' || c == '\t' || c == '\n' || c == '\r')
		{
			lx->pos = quote;
			scan_quoted(lx, '"');
			return;
		}
		++lx->pos;
	}
	if (lx->pos >= lx->text.len || d[lx->pos] != '(')
	{
		lx->pos = quote;
		scan_quoted(lx, '"');
		return;
	}
	const dd_string delim = ld_string_make(d + delim_start, lx->pos - delim_start);
	++lx->pos;
	while (lx->pos < lx->text.len)
	{
		if (d[lx->pos] == ')' && lx->pos + 1 + delim.len < lx->text.len && d[lx->pos + 1 + delim.len] == '"' &&
		    memcmp(d + lx->pos + 1, delim.p, delim.len) == 0)
		{
			lx->pos += delim.len + 2;
			return;
		}
		++lx->pos;
	}
}

// Punctuators take their longest spelling, except that '>>' stays two '>' so template arguments close one at a time.
static void scan_punct(rt_lexer* lx)
{
	const uint8_t c0 = lx->text.p[lx->pos];
	const uint8_t c1 = peek(lx, 1);
	switch (c0)
	{
	case ':': lx->pos += (c1 == ':') ? 2 : 1; return;
	case '-':
		if (c1 == '>') lx->pos += (peek(lx, 2) == '*') ? 3 : 2;
		else if (c1 == '-' || c1 == '=') lx->pos += 2;
		else ++lx->pos;
		return;
	case '<':
		if (c1 == '=' && peek(lx, 2) == '>') lx->pos += 3;
		else if (c1 == '<') lx->pos += (peek(lx, 2) == '=') ? 3 : 2;
		else if (c1 == '=') lx->pos += 2;
		else ++lx->pos;
		return;
	case '>':
		if (c1 == '>' && peek(lx, 2) == '=') lx->pos += 3;
		else if (c1 == '=') lx->pos += 2;
		else ++lx->pos;
		return;
	case '.':
		if (c1 == '.' && peek(lx, 2) == '.') lx->pos += 3;
		else if (c1 == '*') lx->pos += 2;
		else ++lx->pos;
		return;
	case '+': lx->pos += (c1 == '+' || c1 == '=') ? 2 : 1; return;
	case '&': lx->pos += (c1 == '&' || c1 == '=') ? 2 : 1; return;
	case '|': lx->pos += (c1 == '|' || c1 == '=') ? 2 : 1; return;
	case '=':
	case '!':
	case '*':
	case '/':
	case '%':
	case '^': lx->pos += (c1 == '=') ? 2 : 1; return;
	case '#': lx->pos += (c1 == '#') ? 2 : 1; return;
	default: ++lx->pos; return;
	}
}

// The metrics as the body skipper reports them.
static rt_block_metrics block_result(const uint32_t line, const uint32_t complexity, const uint32_t max_nesting)
{
	rt_block_metrics m;
	m.end_line = line;
	m.complexity = (uint16_t)(complexity < 65535u ? complexity : 65535u);
	m.max_nesting = (uint8_t)(max_nesting < 255u ? max_nesting : 255u);
	return m;
}

rt_keyword rt_keyword_of(const dd_string text)
{
	if (text.len < 2 || text.len > 16 || text.p[0] < 'a' || text.p[0] > 'z') return RT_KW_NONE;
	size_t lo = 0;
	size_t hi = sizeof keywords / sizeof keywords[0];
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const dd_string name = keywords[mid].name;
		const size_t common = name.len < text.len ? name.len : text.len;
		int32_t order = memcmp(name.p, text.p, common);
		if (order == 0) order = name.len < text.len ? -1 : (name.len > text.len ? 1 : 0);
		if (order == 0) return keywords[mid].kw;
		if (order < 0) lo = mid + 1;
		else hi = mid;
	}
	return RT_KW_NONE;
}

bool rt_is_keyword(const dd_string text)
{
	return rt_keyword_of(text) != RT_KW_NONE;
}

void rt_lex_init(rt_lexer* lexer, const dd_string text)
{
	*lexer = (rt_lexer){0};
	lexer->text = text;
	lexer->at_line_start = true;
	if (text.len >= 3 && text.p[0] == 0xEF && text.p[1] == 0xBB && text.p[2] == 0xBF) lexer->pos = 3;
}

bool rt_lex_next(rt_lexer* lexer, rt_token* token)
{
	skip_trivia(lexer);

	*token = (rt_token){0};
	token->offset = (uint32_t)lexer->pos;
	token->line = lexer->line;
	token->column = (uint32_t)(lexer->pos - lexer->line_start);
	token->first_on_line = lexer->at_line_start;
	token->in_directive = lexer->in_directive;
	if (lexer->pos >= lexer->text.len) return false;

	const size_t start = lexer->pos;
	const uint8_t c = lexer->text.p[start];
	lexer->at_line_start = false;

	if (c == '/' && peek(lexer, 1) == '/')
	{
		scan_line_comment(lexer);
		token->kind = RT_TOK_COMMENT;
	}
	else if (c == '/' && peek(lexer, 1) == '*')
	{
		scan_block_comment(lexer);
		token->kind = RT_TOK_COMMENT;
	}
	else if (is_ident_start(c))
	{
		scan_ident(lexer);
		const dd_string id = ld_string_make(lexer->text.p + start, lexer->pos - start);
		const uint8_t after = peek(lexer, 0);
		if (after == '"' && is_string_prefix(id))
		{
			if (id.p[id.len - 1] == 'R') scan_raw_string(lexer);
			else scan_quoted(lexer, '"');
			token->kind = RT_TOK_STRING;
		}
		else if (after == '\'' && is_char_prefix(id))
		{
			scan_quoted(lexer, '\'');
			token->kind = RT_TOK_CHARACTER;
		}
		else
		{
			token->kind = RT_TOK_IDENTIFIER;
			token->keyword = rt_keyword_of(id);
		}
	}
	else if (is_digit(c) || (c == '.' && is_digit(peek(lexer, 1))))
	{
		scan_number(lexer);
		token->kind = RT_TOK_NUMBER;
	}
	else if (c == '"')
	{
		scan_quoted(lexer, '"');
		token->kind = RT_TOK_STRING;
	}
	else if (c == '\'')
	{
		scan_quoted(lexer, '\'');
		token->kind = RT_TOK_CHARACTER;
	}
	else if (c == '#' && token->first_on_line && !lexer->in_directive)
	{
		++lexer->pos;
		lexer->in_directive = true;
		token->in_directive = true;
		token->kind = RT_TOK_PUNCT;
	}
	else
	{
		scan_punct(lexer);
		token->kind = RT_TOK_PUNCT;
	}

	token->length = (uint32_t)(lexer->pos - start);
	if (token->kind == RT_TOK_COMMENT) lexer->at_line_start = token->first_on_line;
	if (token->kind == RT_TOK_COMMENT || token->kind == RT_TOK_STRING || token->kind == RT_TOK_CHARACTER)
		span_lines(lexer, start, lexer->pos);
	return true;
}

rt_block_metrics rt_lex_skip_block(rt_lexer* lexer, const rt_ident_fn on_ident, void* ctx)
{
	const uint8_t* d = lexer->text.p;
	const size_t size = lexer->text.len;
	int32_t level = 1;
	int32_t paren_depth = 0;
	uint32_t ctrl_depth = 0;
	uint64_t ctrl_mask =
		0; // bit k is set when brace level k opened a control-flow body, not a struct or an initialiser list
	bool expect_ctrl_brace = false;
	uint32_t complexity = 0;
	uint32_t max_nesting = 0;
	bool after_else = false;
	uint8_t last_logic_op = 0;

	while (lexer->pos < size)
	{
		const uint8_t c = d[lexer->pos];

		if (c == '\n')
		{
			++lexer->pos;
			++lexer->line;
			lexer->line_start = lexer->pos;
			lexer->at_line_start = true;
			lexer->in_directive = false;
			continue;
		}
		if (is_space(c))
		{
			++lexer->pos;
			continue;
		}
		if (c == '\\')
		{
			const size_t after = splice_end(lexer, lexer->pos);
			if (after != 0)
			{
				lexer->pos = after;
				++lexer->line;
				lexer->line_start = lexer->pos;
				lexer->at_line_start = true;
				continue;
			}
			++lexer->pos;
			lexer->at_line_start = false;
			continue;
		}

		// A directive inside a body is skipped to the end of its logical line
		if (c == '#' && lexer->at_line_start)
		{
			lexer->at_line_start = false;
			lexer->in_directive = true;
			++lexer->pos;
			while (lexer->pos < size)
			{
				const uint8_t dc = d[lexer->pos];
				if (dc == '\n') break;
				if (dc == '/' && lexer->pos + 1 < size && d[lexer->pos + 1] == '/')
				{
					const size_t s0 = lexer->pos;
					scan_line_comment(lexer);
					span_lines(lexer, s0, lexer->pos);
					break;
				}
				if (dc == '/' && lexer->pos + 1 < size && d[lexer->pos + 1] == '*')
				{
					const size_t s0 = lexer->pos;
					scan_block_comment(lexer);
					span_lines(lexer, s0, lexer->pos);
					continue;
				}
				const size_t after = splice_end(lexer, lexer->pos);
				if (after != 0)
				{
					lexer->pos = after;
					++lexer->line;
					lexer->line_start = lexer->pos;
					continue;
				}
				++lexer->pos;
			}
			continue;
		}

		lexer->at_line_start = false;

		if (c == '{')
		{
			if (expect_ctrl_brace && level < 64)
			{
				ctrl_mask |= UINT64_C(1) << level;
				++ctrl_depth;
				if (ctrl_depth > max_nesting) max_nesting = ctrl_depth;
			}
			expect_ctrl_brace = false;
			++level;
			after_else = false;
			last_logic_op = 0;
			++lexer->pos;
			continue;
		}
		if (c == '}')
		{
			expect_ctrl_brace = false;
			after_else = false;
			last_logic_op = 0;
			++lexer->pos;
			--level;
			if (level == 0) return block_result(lexer->line, complexity, max_nesting);
			if (level > 0 && level < 64 && (ctrl_mask & (UINT64_C(1) << level)) != 0)
			{
				ctrl_mask &= ~(UINT64_C(1) << level);
				if (ctrl_depth > 0) --ctrl_depth;
			}
			continue;
		}
		if (c == '/' && lexer->pos + 1 < size && (d[lexer->pos + 1] == '/' || d[lexer->pos + 1] == '*'))
		{
			const size_t s0 = lexer->pos;
			if (d[lexer->pos + 1] == '/') scan_line_comment(lexer);
			else scan_block_comment(lexer);
			span_lines(lexer, s0, lexer->pos);
			continue;
		}
		if (c == '"' || c == '\'')
		{
			const size_t s0 = lexer->pos;
			scan_quoted(lexer, c);
			span_lines(lexer, s0, lexer->pos);
			continue;
		}
		if ((c == '&' || c == '|') && lexer->pos + 1 < size && d[lexer->pos + 1] == c)
		{
			if (last_logic_op != c)
			{
				++complexity;
				last_logic_op = c;
			}
			lexer->pos += 2;
			continue;
		}
		if (c == '?')
		{
			complexity += 1u + ctrl_depth;
			if (ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
			last_logic_op = 0;
			++lexer->pos;
			continue;
		}
		if (c == '(')
		{
			++paren_depth;
			++lexer->pos;
			continue;
		}
		if (c == ';')
		{
			last_logic_op = 0;
			after_else = false;
			if (paren_depth == 0) expect_ctrl_brace = false;
			++lexer->pos;
			continue;
		}
		if (c == ')')
		{
			if (paren_depth > 0) --paren_depth;
			last_logic_op = 0;
			after_else = false;
			++lexer->pos;
			continue;
		}
		if (c == ',')
		{
			last_logic_op = 0;
			after_else = false;
			++lexer->pos;
			continue;
		}
		if (is_ident_start(c))
		{
			const size_t s0 = lexer->pos;
			size_t p = s0 + 1;
			while (p < size && is_ident_char(d[p])) ++p;
			lexer->pos = p;
			const dd_string id = ld_string_make(d + s0, p - s0);
			if (lexer->pos < size && d[lexer->pos] == '"' && is_string_prefix(id))
			{
				const size_t q0 = lexer->pos;
				if (id.p[id.len - 1] == 'R') scan_raw_string(lexer);
				else scan_quoted(lexer, '"');
				span_lines(lexer, q0, lexer->pos);
				continue;
			}
			if (lexer->pos < size && d[lexer->pos] == '\'' && is_char_prefix(id))
			{
				const size_t q0 = lexer->pos;
				scan_quoted(lexer, '\'');
				span_lines(lexer, q0, lexer->pos);
				continue;
			}

			// The control-flow words, of two to six bytes, are counted here; the body does not report them
			if (id.len >= 2 && id.len <= 6)
			{
				if (is_word(id, "if"))
				{
					complexity += after_else ? 1u : (1u + ctrl_depth);
					if (!after_else && ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
					after_else = false;
					expect_ctrl_brace = true;
					last_logic_op = 0;
					continue;
				}
				if (is_word(id, "else"))
				{
					after_else = true;
					expect_ctrl_brace = true;
					last_logic_op = 0;
					continue;
				}
				if (is_word(id, "for") || is_word(id, "while") || is_word(id, "switch") || is_word(id, "catch"))
				{
					complexity += 1u + ctrl_depth;
					if (ctrl_depth + 1u > max_nesting) max_nesting = ctrl_depth + 1u;
					after_else = false;
					expect_ctrl_brace = true;
					last_logic_op = 0;
					continue;
				}
				if (is_word(id, "goto"))
				{
					++complexity;
					after_else = false;
					continue;
				}
			}
			after_else = false;
			if (on_ident != NULL && id.len >= 2 && rt_keyword_of(id) == RT_KW_NONE) on_ident(ctx, id);
			continue;
		}
		++lexer->pos;
	}
	return block_result(lexer->line, complexity, max_nesting);
}

size_t rt_skip_brace_block(const dd_string text, const size_t open)
{
	if (open >= text.len) return text.len;
	rt_lexer lx = {0};
	lx.text = text;
	lx.pos = open + 1;
	(void)rt_lex_skip_block(&lx, NULL, NULL);
	return lx.pos;
}

rt_block_metrics rt_lex_block_metrics(const dd_string text, const size_t open)
{
	if (open >= text.len) return block_result(0, 0, 0);
	rt_lexer lx = {0};
	lx.text = text;
	lx.pos = open + 1;
	return rt_lex_skip_block(&lx, NULL, NULL);
}
