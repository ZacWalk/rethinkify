// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The lexer cases of tests_cpp.cpp, under their names: the tokens, their kinds, lines and columns, and the keywords. Then the
// braced bodies the lexer skips: their Cognitive Complexity and nesting, the identifiers they hold, and where they end.

#include "rt_lex.h"

#include "rt_test_support.h"

#include <string.h>

// Enough tokens for any case here, each a line or two of C++.
enum
{
	RT_LEX_TEST_TOKENS = 64,
};

typedef struct lex_tokens
{
	rt_token token[RT_LEX_TEST_TOKENS];
	size_t count;
} lex_tokens;

// Every token of src, as cpp::tokenize gives them: the end is not one of them.
static void tokenize(const dd_string src, lex_tokens* out)
{
	rt_lexer lexer;
	rt_lex_init(&lexer, src);
	out->count = 0;
	while (out->count < RT_LEX_TEST_TOKENS && rt_lex_next(&lexer, &out->token[out->count])) ++out->count;
}

// The prefix a token's dump starts with: its kind, and for an identifier whether it is a keyword.
static dd_string token_prefix(const rt_token* token)
{
	switch (token->kind)
	{
	case RT_TOK_IDENTIFIER: return dd_string_cstr(token->keyword == RT_KW_NONE ? "id:" : "kw:");
	case RT_TOK_NUMBER: return dd_string_cstr("num:");
	case RT_TOK_STRING: return dd_string_cstr("str:");
	case RT_TOK_CHARACTER: return dd_string_cstr("chr:");
	case RT_TOK_COMMENT: return dd_string_cstr("com:");
	case RT_TOK_END:
	case RT_TOK_PUNCT: return dd_string_cstr("p:");
	}
	return dd_string_cstr("p:");
}

// One line per token stream, so a failure names the token that went wrong. A newline inside a token shows as \n.
static dd_string lex_dump(rt_test_run* run, const dd_string src)
{
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(rt_test_arena(run), src.len * 8 + 64));
	rt_lexer lexer;
	rt_lex_init(&lexer, src);
	rt_token token;
	while (rt_lex_next(&lexer, &token))
	{
		if (out.len != 0) ld_string_buf_add(&out, dd_string_cstr(" "));
		ld_string_buf_add(&out, token_prefix(&token));
		const dd_string text = rt_token_text(src, &token);
		for (size_t i = 0; i < text.len; ++i)
		{
			if (text.p[i] == '\n') ld_string_buf_add(&out, dd_string_cstr("\\n"));
			else ld_string_buf_add(&out, ld_string_make(text.p + i, 1));
		}
	}
	return ld_string_buf_text(&out);
}

// The offset of the first occurrence of needle in text, or text.len when there is none.
static size_t find_text(const dd_string text, const dd_string needle)
{
	for (size_t i = 0; i + needle.len <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle.p, needle.len) == 0) return i;
	}
	return text.len;
}

static void should_lex_basic_tokens(rt_test_run* run)
{
	const dd_string src = dd_string_cstr("int x = 1 + 2; // done");
	(void)rt_test_expect_equal_string(run, dd_string_cstr("kw:int id:x p:= num:1 p:+ num:2 p:; com:// done"),
	                                  lex_dump(run, src), dd_string_cstr("the token stream"));
}

static void should_lex_identifier_bytes(rt_test_run* run)
{
	// Bytes at or above 0x80 belong to the identifier, as everywhere else in the editor
	(void)rt_test_expect_equal_string(run, dd_string_cstr("id:_a id:$b id:caf\xC3\xA9 id:x9"),
	                                  lex_dump(run, dd_string_cstr("_a $b caf\xC3\xA9 x9")), dd_string_cstr("identifiers"));
}

static void should_lex_keywords(rt_test_run* run)
{
	if (!rt_test_expect_true(run, rt_keyword_of(dd_string_cstr("class")) == RT_KW_CLASS, dd_string_cstr("class"))) return;
	if (!rt_test_expect_true(run, rt_keyword_of(dd_string_cstr("constexpr")) == RT_KW_CONSTEXPR,
	                         dd_string_cstr("constexpr")))
		return;
	if (!rt_test_expect_true(run, rt_keyword_of(dd_string_cstr("reinterpret_cast")) == RT_KW_OTHER,
	                         dd_string_cstr("an uninteresting keyword")))
		return;
	if (!rt_test_expect_true(run, !rt_is_keyword(dd_string_cstr("classy")), dd_string_cstr("not a prefix match"))) return;
	if (!rt_test_expect_true(run, !rt_is_keyword(dd_string_cstr("clas")), dd_string_cstr("not a shortened match"))) return;
	(void)rt_test_expect_true(run, !rt_is_keyword(dd_string_cstr("override")),
	                          dd_string_cstr("contextual words are identifiers"));
}

static void should_lex_numbers(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("num:1'000'000 num:0x1p+3 num:1.5e-7f num:.5 num:0b1010 num:12ull"),
	                                  lex_dump(run, dd_string_cstr("1'000'000 0x1p+3 1.5e-7f .5 0b1010 12ull")),
	                                  dd_string_cstr("the number tokens"));
}

static void should_lex_digit_separator_not_character(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("id:x p:= chr:'a' p:; id:y p:= num:1'000 p:;"),
	                                  lex_dump(run, dd_string_cstr("x = 'a'; y = 1'000;")), dd_string_cstr("the tokens"));
}

static void should_lex_literal_prefixes(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("str:u8\"a\" chr:L'x' str:u\"b\" str:R\"(q)\" str:LR\"(r)\""),
	                                  lex_dump(run, dd_string_cstr("u8\"a\" L'x' u\"b\" R\"(q)\" LR\"(r)\"")),
	                                  dd_string_cstr("the literals"));
}

static void should_lex_raw_strings(rt_test_run* run)
{
	// The closing sequence is the delimiter, so a bare quote or paren inside is content
	if (!rt_test_expect_equal_string(run, dd_string_cstr("str:R\"(has \" quote)\" p:;"),
	                                 lex_dump(run, dd_string_cstr("R\"(has \" quote)\";")), dd_string_cstr("a bare quote")))
		return;
	(void)rt_test_expect_equal_string(run, dd_string_cstr("str:R\"x(a)b)x\" p:;"),
	                                  lex_dump(run, dd_string_cstr("R\"x(a)b)x\";")), dd_string_cstr("a bare paren"));
}

static void should_lex_spliced_line_comment(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("// first \\\nstill comment\nint x;"), &t);
	if (!rt_test_expect_equal_size(run, 4, t.count, dd_string_cstr("the second line is swallowed by the comment"))) return;
	if (!rt_test_expect_true(run, t.token[0].kind == RT_TOK_COMMENT, dd_string_cstr("one comment"))) return;
	if (!rt_test_expect_true(run, t.token[1].kind == RT_TOK_IDENTIFIER && t.token[1].keyword == RT_KW_OTHER,
	                         dd_string_cstr("reached the declaration")))
		return;
	(void)rt_test_expect_equal_size(run, 2, t.token[1].line, dd_string_cstr("and counted both lines"));
}

static void should_lex_block_comment_line_numbers(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("/* a\nb\nc */ int x;"), &t);
	if (!rt_test_expect_equal_size(run, 4, t.count, dd_string_cstr("the comment and the declaration"))) return;
	if (!rt_test_expect_equal_size(run, 0, t.token[0].line, dd_string_cstr("the comment starts on the first line"))) return;
	(void)rt_test_expect_equal_size(run, 2, t.token[1].line, dd_string_cstr("and the code after it is on the third"));
}

static void should_lex_directive_continuation(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("#define A(x) \\\n    x + 1\nint y;"), &t);
	size_t in_directive = 0;
	for (size_t i = 0; i < t.count; ++i)
	{
		if (t.token[i].in_directive) ++in_directive;
	}
	if (!rt_test_expect_equal_size(run, 9, in_directive, dd_string_cstr("the whole macro, across the continuation"))) return;
	if (!rt_test_expect_true(run, t.token[0].kind == RT_TOK_PUNCT && t.count > 0 && rt_token_text(
	                             dd_string_cstr("#define A(x) \\\n    x + 1\nint y;"), &t.token[0]).len == 1,
	                         dd_string_cstr("starting at the hash")))
		return;
	if (!rt_test_expect_true(run, t.token[in_directive].kind == RT_TOK_IDENTIFIER &&
	                             t.token[in_directive].keyword == RT_KW_OTHER,
	                         dd_string_cstr("int is outside the directive")))
		return;
	(void)rt_test_expect_equal_size(run, 2, t.token[in_directive].line, dd_string_cstr("on the line after the continuation"));
}

static void should_lex_hash_only_starts_a_directive_at_line_start(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("a # b"), &t);
	if (!rt_test_expect_equal_size(run, 3, t.count, dd_string_cstr("three tokens"))) return;
	if (!rt_test_expect_true(run, t.token[1].kind == RT_TOK_PUNCT, dd_string_cstr("still punctuation"))) return;
	if (!rt_test_expect_true(run, !t.token[1].in_directive, dd_string_cstr("but not a directive"))) return;
	(void)rt_test_expect_true(run, !t.token[2].in_directive, dd_string_cstr("nor what follows it"));
}

static void should_lex_unterminated_string(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("\"abc\nint x;"), &t);
	if (!rt_test_expect_equal_size(run, 4, t.count, dd_string_cstr("the newline ends the string"))) return;
	if (!rt_test_expect_equal_string(run, dd_string_cstr("\"abc"), rt_token_text(dd_string_cstr("\"abc\nint x;"), &t.token[0]),
	                                 dd_string_cstr("the string's text")))
		return;
	(void)rt_test_expect_equal_size(run, 1, t.token[1].line, dd_string_cstr("and the code after it is scanned normally"));
}

static void should_lex_spliced_string(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("\"ab\\\ncd\";"), &t);
	if (!rt_test_expect_equal_size(run, 2, t.count, dd_string_cstr("one string across two lines"))) return;
	if (!rt_test_expect_true(run, t.token[0].kind == RT_TOK_STRING, dd_string_cstr("a string"))) return;
	(void)rt_test_expect_equal_size(run, 1, t.token[1].line, dd_string_cstr("the semicolon is on the second line"));
}

static void should_lex_windows_spliced_strings(rt_test_run* run)
{
	const dd_string src = dd_string_cstr("\"ab\\\r\ncd\";\r\nint value;");
	lex_tokens t = {0};
	tokenize(src, &t);
	if (!rt_test_expect_equal_size(run, 5, t.count, dd_string_cstr("CRLF does not expose string contents as code"))) return;
	if (!rt_test_expect_equal_string(run, dd_string_cstr("\"ab\\\r\ncd\""), rt_token_text(src, &t.token[0]),
	                                 dd_string_cstr("the spliced string's text")))
		return;
	if (!rt_test_expect_equal_size(run, 1, t.token[1].line, dd_string_cstr("the semicolon's line"))) return;
	if (!rt_test_expect_equal_size(run, 3, t.token[1].column, dd_string_cstr("the semicolon's column"))) return;
	(void)rt_test_expect_equal_size(run, 2, t.token[2].line, dd_string_cstr("the declaration's line"));
}

static void should_lex_directives_after_comments(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("/* prefix */ #define VALUE 1\nint value;"), &t);
	if (!rt_test_expect_equal_size(run, 8, t.count, dd_string_cstr("the comment, the directive and the declaration"))) return;
	if (!rt_test_expect_true(run, t.token[1].first_on_line, dd_string_cstr("comments are whitespace before a directive"))) return;
	if (!rt_test_expect_true(run, t.token[1].in_directive, dd_string_cstr("the hash starts a directive"))) return;
	if (!rt_test_expect_true(run, !t.token[5].in_directive, dd_string_cstr("the following declaration is not a directive")))
		return;

	const dd_string multiline_src = dd_string_cstr("#define VALUE /* end\n */ int value;");
	lex_tokens m = {0};
	tokenize(multiline_src, &m);
	if (!rt_test_expect_true(run, m.count > 4 && m.token[4].in_directive, dd_string_cstr("the whole block comment is whitespace")))
		return;
	if (!rt_test_expect_true(run, !m.token[4].first_on_line, dd_string_cstr("the directive still precedes int"))) return;
	if (!rt_test_expect_equal_size(run, 1, m.token[4].line, dd_string_cstr("physical lines are still counted"))) return;
	(void)rt_test_expect_equal_size(run, 4, m.token[4].column, dd_string_cstr("the column of int"));
}

static void should_lex_directives_after_comments_continued(rt_test_run* run)
{
	// A spliced newline inside a comment, in a directive, does not end the directive
	lex_tokens c = {0};
	tokenize(dd_string_cstr("#define VALUE /* same\\\r\n line */ 1\nint value;"), &c);
	if (!rt_test_expect_true(run, c.count > 5 && c.token[4].in_directive, dd_string_cstr("a spliced newline keeps the directive going")))
		return;
	(void)rt_test_expect_true(run, !c.token[5].in_directive, dd_string_cstr("the declaration after it is not in the directive"));
}

static void should_lex_comments_as_whitespace_before_directives(rt_test_run* run)
{
	lex_tokens o = {0};
	tokenize(dd_string_cstr("value /* prefix */ # other"), &o);
	if (!rt_test_expect_true(run, o.count > 2 && !o.token[2].in_directive,
	                         dd_string_cstr("a comment does not erase earlier code on the line")))
		return;

	// A newline inside a comment does not start a logical line
	lex_tokens a = {0};
	tokenize(dd_string_cstr("value /* end\n */ #define BAD 1"), &a);
	if (!rt_test_expect_true(run, a.count > 2 && !a.token[2].in_directive,
	                         dd_string_cstr("comment-internal newlines do not start a logical line")))
		return;
	if (!rt_test_expect_true(run, !a.token[2].first_on_line, dd_string_cstr("not first on its line"))) return;
	if (!rt_test_expect_equal_size(run, 1, a.token[2].line, dd_string_cstr("on the line after the comment began"))) return;
	(void)rt_test_expect_equal_size(run, 4, a.token[2].column, dd_string_cstr("at byte column 4"));
}

static void should_lex_longest_punctuator(rt_test_run* run)
{
	// '>>' is split so template arguments balance; '<<' is not, so a shift stays whole
	(void)rt_test_expect_equal_string(run,
	                                  dd_string_cstr("id:a p:<=> id:b p:->* id:c p:>>= id:d p:> p:> id:e p:<< id:f p::: id:g p:..."),
	                                  lex_dump(run, dd_string_cstr("a<=>b->*c>>=d>>e<<f::g...")), dd_string_cstr("the punctuators"));
}

static void should_lex_first_on_line(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("a b\nc"), &t);
	if (!rt_test_expect_true(run, t.count == 3 && t.token[0].first_on_line, dd_string_cstr("a"))) return;
	if (!rt_test_expect_true(run, !t.token[1].first_on_line, dd_string_cstr("b"))) return;
	(void)rt_test_expect_true(run, t.token[2].first_on_line, dd_string_cstr("c"));
}

static void should_lex_skip_byte_order_mark(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("kw:int id:x p:;"), lex_dump(run, dd_string_cstr("\xEF\xBB\xBFint x;")),
	                                  dd_string_cstr("the tokens after the mark"));
}

static void should_lex_byte_columns(rt_test_run* run)
{
	lex_tokens t = {0};
	tokenize(dd_string_cstr("int x;\n  long yy;"), &t);
	if (!rt_test_expect_equal_size(run, 6, t.count, dd_string_cstr("six tokens"))) return;
	if (!rt_test_expect_equal_size(run, 0, t.token[0].column, dd_string_cstr("int"))) return;
	if (!rt_test_expect_equal_size(run, 4, t.token[1].column, dd_string_cstr("x"))) return;
	if (!rt_test_expect_equal_size(run, 2, t.token[3].column, dd_string_cstr("long, on the next line"))) return;
	if (!rt_test_expect_equal_size(run, 7, t.token[4].column, dd_string_cstr("yy"))) return;

	// A token that spans lines leaves the column right for what follows it
	lex_tokens a = {0};
	tokenize(dd_string_cstr("/* a\nb */ int z;"), &a);
	if (!rt_test_expect_equal_size(run, 1, a.token[1].line, dd_string_cstr("the declaration after the comment"))) return;
	(void)rt_test_expect_equal_size(run, 5, a.token[1].column, dd_string_cstr("past the end of the comment"));
}

// The metrics of two bodies from tests_cpp.cpp: a flat else-if chain, and loops and conditions nested four deep.
static void should_measure_cognitive_complexity_and_nesting(rt_test_run* run)
{
	const dd_string flat = dd_string_cstr("int flat(int x) {\n"
	                                      "  if (x < 0) return -1;\n"
	                                      "  else if (x == 0) return 0;\n"
	                                      "  else if (x == 1) return 1;\n"
	                                      "  return x;\n"
	                                      "}\n");
	const rt_block_metrics low = rt_lex_block_metrics(flat, find_text(flat, dd_string_cstr("{")));
	if (!rt_test_expect_equal_size(run, 3, low.complexity, dd_string_cstr("a flat else-if chain: complexity 3"))) return;
	if (!rt_test_expect_equal_size(run, 1, low.max_nesting, dd_string_cstr("and nesting 1"))) return;
	(void)rt_test_expect_equal_size(run, 5, low.end_line, dd_string_cstr("the body closes five lines below its brace"));

	const dd_string nested = dd_string_cstr("int nested(int a, int b, int c, int d) {\n"
	                                        "  if (a) {\n"
	                                        "    for (int i = 0; i < b; ++i) {\n"
	                                        "      if (c && d || a) {\n"
	                                        "        while (d > 0) { --d; }\n"
	                                        "      }\n"
	                                        "    }\n"
	                                        "  }\n"
	                                        "  return a;\n"
	                                        "}\n");
	const rt_block_metrics high = rt_lex_block_metrics(nested, find_text(nested, dd_string_cstr("{")));
	if (!rt_test_expect_true(run, high.complexity > low.complexity + 6,
	                         dd_string_cstr("deeply nested loops and conditions score high")))
		return;
	if (!rt_test_expect_true(run, high.max_nesting >= 4, dd_string_cstr("and nest at least four deep"))) return;
	(void)rt_test_expect_equal_size(run, 9, high.end_line, dd_string_cstr("the body closes nine lines below its brace"));
}

// The identifiers a body reports, in order, up to the room of the case.
typedef struct body_names
{
	dd_string names[8];
	size_t count;
} body_names;

static void collect_name(void* ctx, const dd_string ident)
{
	body_names* found = ctx;
	if (found->count < 8) found->names[found->count++] = ident;
}

static void should_report_the_identifiers_of_a_body(rt_test_run* run)
{
	// Keywords, control words and one-byte names are not reported; the rest are, in order
	const dd_string body = dd_string_cstr("{ int count = a + bb; if (x) { return 0; } }");
	rt_lexer lexer;
	rt_lex_init(&lexer, body);
	rt_token open;
	if (!rt_test_expect_true(run, rt_lex_next(&lexer, &open) && open.kind == RT_TOK_PUNCT, dd_string_cstr("the brace"))) return;
	body_names found = {0};
	(void)rt_lex_skip_block(&lexer, collect_name, &found);
	if (!rt_test_expect_equal_size(run, 2, found.count, dd_string_cstr("two identifiers"))) return;
	if (!rt_test_expect_equal_string(run, dd_string_cstr("count"), found.names[0], dd_string_cstr("the first"))) return;
	(void)rt_test_expect_equal_string(run, dd_string_cstr("bb"), found.names[1], dd_string_cstr("the second"));
}

static void should_skip_a_braced_body_past_strings_comments_and_nested_braces(rt_test_run* run)
{
	const dd_string src = dd_string_cstr("{ a('}'); /* } */ \"}\" if (x) { y(); } }\nafter;");
	const size_t end = rt_skip_brace_block(src, 0);
	(void)rt_test_expect_equal_size(run, find_text(src, dd_string_cstr("\nafter;")), end,
	                                dd_string_cstr("the body ends at its last brace, before the next line"));
}

static void should_lex_basic_tokens_case(dd_test* t)
{
	rt_test_case(t, should_lex_basic_tokens);
}

static void should_lex_identifier_bytes_case(dd_test* t)
{
	rt_test_case(t, should_lex_identifier_bytes);
}

static void should_lex_keywords_case(dd_test* t)
{
	rt_test_case(t, should_lex_keywords);
}

static void should_lex_numbers_case(dd_test* t)
{
	rt_test_case(t, should_lex_numbers);
}

static void should_lex_digit_separator_not_character_case(dd_test* t)
{
	rt_test_case(t, should_lex_digit_separator_not_character);
}

static void should_lex_literal_prefixes_case(dd_test* t)
{
	rt_test_case(t, should_lex_literal_prefixes);
}

static void should_lex_raw_strings_case(dd_test* t)
{
	rt_test_case(t, should_lex_raw_strings);
}

static void should_lex_spliced_line_comment_case(dd_test* t)
{
	rt_test_case(t, should_lex_spliced_line_comment);
}

static void should_lex_block_comment_line_numbers_case(dd_test* t)
{
	rt_test_case(t, should_lex_block_comment_line_numbers);
}

static void should_lex_directive_continuation_case(dd_test* t)
{
	rt_test_case(t, should_lex_directive_continuation);
}

static void should_lex_hash_only_starts_a_directive_at_line_start_case(dd_test* t)
{
	rt_test_case(t, should_lex_hash_only_starts_a_directive_at_line_start);
}

static void should_lex_unterminated_string_case(dd_test* t)
{
	rt_test_case(t, should_lex_unterminated_string);
}

static void should_lex_spliced_string_case(dd_test* t)
{
	rt_test_case(t, should_lex_spliced_string);
}

static void should_lex_windows_spliced_strings_case(dd_test* t)
{
	rt_test_case(t, should_lex_windows_spliced_strings);
}

static void should_lex_directives_after_comments_case(dd_test* t)
{
	rt_test_case(t, should_lex_directives_after_comments);
}

static void should_lex_directives_after_comments_continued_case(dd_test* t)
{
	rt_test_case(t, should_lex_directives_after_comments_continued);
}

static void should_lex_comments_as_whitespace_before_directives_case(dd_test* t)
{
	rt_test_case(t, should_lex_comments_as_whitespace_before_directives);
}

static void should_lex_longest_punctuator_case(dd_test* t)
{
	rt_test_case(t, should_lex_longest_punctuator);
}

static void should_lex_first_on_line_case(dd_test* t)
{
	rt_test_case(t, should_lex_first_on_line);
}

static void should_lex_skip_byte_order_mark_case(dd_test* t)
{
	rt_test_case(t, should_lex_skip_byte_order_mark);
}

static void should_lex_byte_columns_case(dd_test* t)
{
	rt_test_case(t, should_lex_byte_columns);
}

static void should_measure_cognitive_complexity_and_nesting_case(dd_test* t)
{
	rt_test_case(t, should_measure_cognitive_complexity_and_nesting);
}

static void should_report_the_identifiers_of_a_body_case(dd_test* t)
{
	rt_test_case(t, should_report_the_identifiers_of_a_body);
}

static void should_skip_a_braced_body_past_strings_comments_and_nested_braces_case(dd_test* t)
{
	rt_test_case(t, should_skip_a_braced_body_past_strings_comments_and_nested_braces);
}

static const dd_test_case lex_cases[] = {
	{"should_lex_basic_tokens", should_lex_basic_tokens_case},
	{"should_lex_identifier_bytes", should_lex_identifier_bytes_case},
	{"should_lex_keywords", should_lex_keywords_case},
	{"should_lex_numbers", should_lex_numbers_case},
	{"should_lex_digit_separator_not_character", should_lex_digit_separator_not_character_case},
	{"should_lex_literal_prefixes", should_lex_literal_prefixes_case},
	{"should_lex_raw_strings", should_lex_raw_strings_case},
	{"should_lex_spliced_line_comment", should_lex_spliced_line_comment_case},
	{"should_lex_block_comment_line_numbers", should_lex_block_comment_line_numbers_case},
	{"should_lex_directive_continuation", should_lex_directive_continuation_case},
	{"should_lex_hash_only_starts_a_directive_at_line_start", should_lex_hash_only_starts_a_directive_at_line_start_case},
	{"should_lex_unterminated_string", should_lex_unterminated_string_case},
	{"should_lex_spliced_string", should_lex_spliced_string_case},
	{"should_lex_windows_spliced_strings", should_lex_windows_spliced_strings_case},
	{"should_lex_directives_after_comments", should_lex_directives_after_comments_case},
	{"should_lex_directives_after_comments_continued", should_lex_directives_after_comments_continued_case},
	{"should_lex_comments_as_whitespace_before_directives", should_lex_comments_as_whitespace_before_directives_case},
	{"should_lex_longest_punctuator", should_lex_longest_punctuator_case},
	{"should_lex_first_on_line", should_lex_first_on_line_case},
	{"should_lex_skip_byte_order_mark", should_lex_skip_byte_order_mark_case},
	{"should_lex_byte_columns", should_lex_byte_columns_case},
	{"should_measure_cognitive_complexity_and_nesting", should_measure_cognitive_complexity_and_nesting_case},
	{"should_report_the_identifiers_of_a_body", should_report_the_identifiers_of_a_body_case},
	{"should_skip_a_braced_body_past_strings_comments_and_nested_braces", should_skip_a_braced_body_past_strings_comments_and_nested_braces_case},
};

const dd_test_suite rt_lex_suite = {"lex", lex_cases, sizeof lex_cases / sizeof lex_cases[0]};
