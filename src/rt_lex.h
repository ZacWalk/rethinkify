// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The contract drafted by the design owner (rethinkify-design.md, sections 2.1, 3.1 and 3.6). The owner refines this
// header and keeps its functions; a change to one is asked of the design owner first.

// Purpose: the table-driven lexer of C and C++ (cpp_lex.cpp), the brace-block skipper, and the metrics the review and Explore
// use: Cognitive Complexity and the deepest nesting. A lexer allocates nothing: its tokens are offsets into the text it was
// given, which the caller keeps alive while it reads them.

#ifndef RT_LEX_H
#define RT_LEX_H

#include "rt_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The kinds of token (cpp_lex.h's token_type).
typedef enum rt_token_kind
{
	RT_TOK_END = 0,
	RT_TOK_IDENTIFIER,
	RT_TOK_NUMBER,
	RT_TOK_STRING,
	RT_TOK_CHARACTER,
	RT_TOK_PUNCT,
	RT_TOK_COMMENT,
} rt_token_kind;

// The keywords an identifier can be (cpp_lex.h's keyword). Only the keywords the declaration parser reacts to are named; every
// other C++ keyword is RT_KW_OTHER, so an identifier can still be told apart. RT_KW_NONE is no keyword at all.
typedef enum rt_keyword
{
	RT_KW_NONE = 0,
	RT_KW_OTHER,
	RT_KW_ALIGNAS,
	RT_KW_ALIGNOF,
	RT_KW_AUTO,
	RT_KW_CLASS,
	RT_KW_CONCEPT,
	RT_KW_CONST,
	RT_KW_CONSTEVAL,
	RT_KW_CONSTEXPR,
	RT_KW_CONSTINIT,
	RT_KW_DECLTYPE,
	RT_KW_ENUM,
	RT_KW_EXPLICIT,
	RT_KW_EXPORT,
	RT_KW_EXTERN,
	RT_KW_FRIEND,
	RT_KW_INLINE,
	RT_KW_MUTABLE,
	RT_KW_NAMESPACE,
	RT_KW_NOEXCEPT,
	RT_KW_OPERATOR,
	RT_KW_PRIVATE,
	RT_KW_PROTECTED,
	RT_KW_PUBLIC,
	RT_KW_REQUIRES,
	RT_KW_RETURN,
	RT_KW_STATIC,
	RT_KW_STATIC_ASSERT,
	RT_KW_STRUCT,
	RT_KW_TEMPLATE,
	RT_KW_TYPEDEF,
	RT_KW_TYPENAME,
	RT_KW_UNION,
	RT_KW_USING,
	RT_KW_VIRTUAL,
} rt_keyword;

// One token: its bytes are text[offset, offset + length) of the text it was read from. Its position is that of its first byte.
// A token of kind RT_TOK_END marks the end of the text.
typedef struct rt_token
{
	uint32_t offset;
	uint32_t length;
	uint32_t line;   // 0-based, of the first byte
	uint32_t column; // byte offset within that line
	rt_token_kind kind;
	rt_keyword keyword; // for an identifier; RT_KW_NONE otherwise
	bool first_on_line; // physically first on its line, even when that line continues a directive
	bool in_directive;  // inside a preprocessor directive, including its backslash continuations
} rt_token;

// The token's bytes in text, the text the lexer read.
static inline dd_string rt_token_text(const dd_string text, const rt_token* token)
{
	return ld_string_sub(text, token->offset, token->length);
}

// The lexer's position in the text it reads (the text is not owned). A lookahead is a copy of the struct.
typedef struct rt_lexer
{
	dd_string text;
	size_t pos;        // the next byte
	size_t line_start; // the offset of the first byte of the current line
	uint32_t line;     // 0-based line at pos
	bool at_line_start;
	bool in_directive;
} rt_lexer;

// The metrics of one braced body (cpp_lex.h's block_metrics): its closing line, Cognitive Complexity and deepest nesting.
typedef struct rt_block_metrics
{
	uint32_t end_line;   // 0-based line of the closing brace
	uint16_t complexity; // Cognitive Complexity, clamped to 65535
	uint8_t max_nesting; // the deepest control-flow nesting, clamped to 255
} rt_block_metrics;

// Called with each identifier of a braced body that is no keyword and at least two bytes long.
typedef void (*rt_ident_fn)(void* ctx, dd_string ident);

// Starts a lexer at the beginning of text, past a UTF-8 byte order mark.
void rt_lex_init(rt_lexer* lexer, dd_string text);

// The next token into token, comments included. False once the text is used up: the token is then RT_TOK_END.
bool rt_lex_next(rt_lexer* lexer, rt_token* token);

// Skips the braced body whose '{' the lexer has just read, through the '}' that closes it, and returns its metrics. on_ident,
// when not null, is called with each identifier of the body that is no keyword and at least two bytes long.
rt_block_metrics rt_lex_skip_block(rt_lexer* lexer, rt_ident_fn on_ident, void* ctx);

// The offset one past the '}' that closes the '{' at open (text[open] is '{'), or text.len when it never closes.
size_t rt_skip_brace_block(dd_string text, size_t open);

// The metrics of the body whose '{' is at open. end_line counts from the line the '{' is on, so it is 0 for a body that closes
// on that line.
rt_block_metrics rt_lex_block_metrics(dd_string text, size_t open);

// The keyword text is, or RT_KW_NONE; rt_is_keyword says whether it is one.
rt_keyword rt_keyword_of(dd_string text);
bool rt_is_keyword(dd_string text);

#endif
