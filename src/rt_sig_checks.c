// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP9. The checks of the review signals on one file (review_signals.cpp): the functions and their pairing, the test
// cases and their assertions, the markers the change added (stubs, suppressions, swallowed errors, secrets, hard-coded
// values, special cases, TODOs), the names and the narration.

#include "rt_sig_internal.h"

#include "libdesktop/text/compare.h"
#include "rt_cparse.h"
#include "rt_index.h"
#include "rt_lang.h"

#include <string.h>

enum
{
	RT_SIG_TEST_MACRO_COUNT = 10,
	RT_SIG_SKIP_MARKER_COUNT = 19,
	RT_SIG_CREDENTIAL_WORD_COUNT = 9,
	RT_SIG_SUPPRESS_COMMENT_COUNT = 13,
};

static const dd_string sig_test_macros[RT_SIG_TEST_MACRO_COUNT] = {DD_STR("TEST"),
                                                                   DD_STR("TEST_F"),
                                                                   DD_STR("TEST_P"),
                                                                   DD_STR("TYPED_TEST"),
                                                                   DD_STR("TYPED_TEST_P"),
                                                                   DD_STR("TEST_CASE"),
                                                                   DD_STR("TEST_CASE_METHOD"),
                                                                   DD_STR("SCENARIO"),
                                                                   DD_STR("BOOST_AUTO_TEST_CASE"),
                                                                   DD_STR("BOOST_FIXTURE_TEST_CASE")};

static const dd_string sig_skip_markers[RT_SIG_SKIP_MARKER_COUNT] = {DD_STR("DISABLED_"),
                                                                     DD_STR("GTEST_SKIP"),
                                                                     DD_STR("SKIP("),
                                                                     DD_STR("#[ignore"),
                                                                     DD_STR("[Ignore"),
                                                                     DD_STR("Skip ="),
                                                                     DD_STR("Skip="),
                                                                     DD_STR("it.skip"),
                                                                     DD_STR("describe.skip"),
                                                                     DD_STR("test.skip"),
                                                                     DD_STR("xit("),
                                                                     DD_STR("xdescribe("),
                                                                     DD_STR("it.todo"),
                                                                     DD_STR("test.todo"),
                                                                     DD_STR("@pytest.mark.skip"),
                                                                     DD_STR("@pytest.mark.xfail"),
                                                                     DD_STR("@unittest.skip"),
                                                                     DD_STR("pytest.skip("),
                                                                     DD_STR("self.skipTest(")};

static const dd_string sig_rust_asserts[] = {DD_STR("assert!"), DD_STR("assert_eq!"), DD_STR("assert_ne!"),
                                             DD_STR("debug_assert"), DD_STR("should_panic")};
static const dd_string sig_csharp_asserts[] = {DD_STR("Assert."), DD_STR(".Should("), DD_STR("CollectionAssert."),
                                               DD_STR("StringAssert.")};
static const dd_string sig_js_asserts[] = {DD_STR("expect("), DD_STR("assert."), DD_STR("assert(")};
static const dd_string sig_python_asserts[] = {DD_STR("assert "), DD_STR("assert("), DD_STR("self.assert"),
                                               DD_STR("pytest.raises"), DD_STR(".assert_")};
static const dd_string sig_mock_words[] = {DD_STR("jest.mock"),      DD_STR("vi.mock"),     DD_STR("mock.patch"),
                                           DD_STR("@patch"),         DD_STR("MagicMock("),  DD_STR("Mock("),
                                           DD_STR("Mockito.mock"),   DD_STR("EXPECT_CALL"), DD_STR("MOCK_METHOD"),
                                           DD_STR("Substitute.For"), DD_STR("new Mock<")};
static const dd_string sig_verify_words[] = {DD_STR("EXPECT_CALL")};
static const dd_string sig_strict_matchers[] = {DD_STR("toEqual"),         DD_STR("toStrictEqual"),
                                                DD_STR("toBe("),           DD_STR("assertEqual"),
                                                DD_STR("assert_eq!"),      DD_STR("EXPECT_EQ"),
                                                DD_STR("ASSERT_EQ"),       DD_STR("Assert.Equal"),
                                                DD_STR("Assert.AreEqual"), DD_STR("should::is_equal(")};
static const dd_string sig_weak_matchers[] = {DD_STR("toBeTruthy"),       DD_STR("toBeDefined"),
                                              DD_STR("not.toBeNull"),     DD_STR("assertTrue"),
                                              DD_STR("assertIsNotNone"),  DD_STR("assert!("),
                                              DD_STR("EXPECT_TRUE"),      DD_STR("ASSERT_TRUE"),
                                              DD_STR("Assert.True"),      DD_STR("Assert.NotNull"),
                                              DD_STR("Assert.IsNotNull"), DD_STR("should::is_equal_true(")};
static const dd_string sig_credential_words[RT_SIG_CREDENTIAL_WORD_COUNT] = {DD_STR("password"),  DD_STR("passwd"),
                                                                             DD_STR("secret"),    DD_STR("api_key"),
                                                                             DD_STR("apikey"),    DD_STR("api-key"),
                                                                             DD_STR("token"),     DD_STR("access_key"),
                                                                             DD_STR("access-key")};
static const dd_string sig_suppress_comments[RT_SIG_SUPPRESS_COMMENT_COUNT] = {DD_STR("NOLINT"),
                                                                               DD_STR("@ts-ignore"),
                                                                               DD_STR("@ts-expect-error"),
                                                                               DD_STR("@ts-nocheck"),
                                                                               DD_STR("eslint-disable"),
                                                                               DD_STR("type: ignore"),
                                                                               DD_STR("noqa"),
                                                                               DD_STR("pylint: disable"),
                                                                               DD_STR("pyright: ignore"),
                                                                               DD_STR("NOSONAR"),
                                                                               DD_STR("istanbul ignore"),
                                                                               DD_STR("c8 ignore"),
                                                                               DD_STR("ReSharper disable")};

typedef enum sig_marker
{
	SIG_MK_SPECIAL = 0,
	SIG_MK_SWALLOWED,
	SIG_MK_SUPPRESSED,
	SIG_MK_STUB,
	SIG_MK_TODO,
	SIG_MK_SKIP,
	SIG_MK_SECRET,
	SIG_MK_HARDCODED,
} sig_marker;

typedef struct sig_marks
{
	sig_marker mk;
	bool token_only;
} sig_marks;

// A marker a change added: its line in the current text and the marker's text.
typedef struct sig_found
{
	int32_t line;
	dd_string marker;
} sig_found;

// How many of a marker the baseline's lines of a hunk carry, while a hunk's added lines are matched against them.
typedef struct sig_count
{
	dd_string marker;
	int32_t count;
} sig_count;

// A secret or a URL, path or address the line holds: its offsets in the line and what it is.
typedef struct sig_finding
{
	bool found;
	size_t begin;
	size_t end;
	dd_string label;
} sig_finding;

typedef struct sig_unit_counts
{
	int32_t asserts;
	int32_t verifies;
	int32_t mocks;
	int32_t changed_asserts;
	int32_t strict;
	int32_t weak;
	int32_t first_assert;
	int32_t first_weak;
	bool touched;
} sig_unit_counts;

// An assertion helper: a function that asserts, by name, and how many assertions it makes.
typedef struct sig_helper
{
	dd_string name;
	int32_t count;
} sig_helper;

// A line with its numbers and string literals replaced by placeholders, and the literals themselves.
typedef struct sig_shape
{
	dd_string shape;
	rt_sig_array literals; // dd_string
} sig_shape;

static bool sig_function_before(const void* a, const void* b);
static bool sig_touches(const rt_sig_test_unit* u, dd_slice_u8 changed);

static bool sig_none(size_t v)
{
	return v == SIZE_MAX;
}

// The text of a number of a name in a builder, as the C++ format of two numbers reads.
static void sig_text_arrow(rt_sig_text* t, int64_t from, int64_t to)
{
	rt_sig_text_int(t, from);
	rt_sig_text_add(t, dd_string_cstr(" \xE2\x86\x92 "));
	rt_sig_text_int(t, to);
}

static dd_string sig_unit_message(dd_arena* arena, const rt_sig_test_unit* u, dd_string what)
{
	if (u->name.len == 0)
	{
		return what;
	}
	rt_sig_text t;
	rt_sig_text_begin(&t, arena);
	rt_sig_text_add(&t, u->name);
	rt_sig_text_add(&t, dd_string_cstr(": "));
	rt_sig_text_add(&t, what);
	return rt_sig_text_end(&t);
}

static dd_string sig_scope_text(rt_symbol_view symbols, const rt_names* names, uint32_t scope, dd_arena* arena)
{
	size_t chain[32];
	size_t depth = 0;
	uint32_t at = scope;
	while (at != 0 && depth < 32 && (size_t)(at - 1) < symbols.len)
	{
		chain[depth++] = (size_t)(at - 1);
		at = symbols.p[at - 1].scope;
	}
	if (depth == 0)
	{
		return (dd_string){0};
	}
	rt_sig_text t;
	rt_sig_text_begin(&t, arena);
	for (size_t k = depth; k-- > 0;)
	{
		if (t.bytes.len > 0)
		{
			rt_sig_text_add(&t, dd_string_cstr("::"));
		}
		rt_sig_text_add(&t, rt_names_text(names, symbols.p[chain[k]].name));
	}
	return rt_sig_text_end(&t);
}

// TEST(Suite, Name) names its test Suite.Name, and TEST_CASE("adds", "[math]") adds.[math]
static dd_string sig_test_macro_name(dd_arena* arena, const rt_sig_scanned* s, size_t open, size_t close)
{
	rt_sig_text t;
	rt_sig_text_begin(&t, arena);
	int32_t depth = 0;
	size_t arg = open + 1;
	for (size_t k = open + 1; k <= close; ++k)
	{
		const bool end = k == close;
		if (!end)
		{
			const uint8_t c = s->code.p[k];
			if (c == '(' || c == '[' || c == '{')
			{
				++depth;
				continue;
			}
			if (c == ')' || c == ']' || c == '}')
			{
				--depth;
				continue;
			}
			if (c != ',' || depth != 0)
			{
				continue;
			}
		}
		dd_string a = rt_sig_trim(rt_sig_sub(s->text, arg, k));
		if (a.len >= 2 && a.p[0] == '"' && a.p[a.len - 1] == '"')
		{
			a = rt_sig_sub(a, 1, a.len - 1);
		}
		if (a.len != 0)
		{
			if (t.bytes.len > 0)
			{
				rt_sig_text_add(&t, dd_string_cstr("."));
			}
			rt_sig_text_add(&t, a);
		}
		arg = k + 1;
	}
	return rt_sig_text_end(&t);
}

static bool sig_is_test_macro(dd_string id)
{
	for (size_t i = 0; i < RT_SIG_TEST_MACRO_COUNT; ++i)
	{
		if (rt_sig_equal(id, sig_test_macros[i]))
		{
			return true;
		}
	}
	bool lower = false;
	for (size_t k = 0; k < id.len && !lower; ++k)
	{
		lower = rt_sig_is_lower(id.p[k]);
	}
	return !lower &&
	       (rt_sig_ends_with(id, dd_string_cstr("_TEST")) || rt_sig_ends_with(id, dd_string_cstr("_TEST_CASE")));
}

dd_status rt_sig_functions_of(const rt_sig_scanned* s, rt_sig_kind kind, dd_arena* arena, rt_signal_work* work,
                              rt_sig_array* out)
{
	rt_sig_array_init(out, sizeof(rt_sig_function), _Alignof(rt_sig_function));
	if (kind.lang == RT_LANG_NONE || s->lines.len == 0)
	{
		return DD_OK;
	}
	rt_names names;
	if (rt_names_init(&names, arena) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	rt_parsed_file parsed;
	dd_status st;
	if (kind.lang == RT_LANG_CPP)
	{
		st = rt_cparse_file(s->text, 0, &names, NULL, NULL, arena, arena, &parsed);
	}
	else
	{
		st = rt_lang_parse(kind.lang, s->text, 0, &names, NULL, NULL, arena, arena, &parsed);
	}
	if (work != NULL)
	{
		++work->parses;
	}
	if (st != DD_OK)
	{
		return st;
	}
	for (size_t i = 0; i < parsed.symbols.len; ++i)
	{
		const rt_symbol* sym = &parsed.symbols.p[i];
		const bool body = (sym->flags & RT_SYMBOL_DEFINITION) != 0;
		const bool property = sym->kind == RT_SYM_PROPERTY && body && sym->end_line > sym->line;
		if ((sym->kind != RT_SYM_FUNCTION && !property) || sym->line >= s->lines.len)
		{
			continue;
		}
		rt_sig_function f;
		f.name = rt_names_text(&names, sym->name);
		f.scope = sig_scope_text(parsed.symbols, &names, sym->scope, arena);
		f.line = (int32_t)sym->line;
		size_t end = sym->end_line;
		if (end < sym->line)
		{
			end = sym->line;
		}
		if (end > s->lines.len - 1)
		{
			end = s->lines.len - 1;
		}
		f.end_line = (int32_t)end;
		f.complexity = (int32_t)sym->complexity;
		f.nesting = (int32_t)sym->max_nesting;
		f.body = body;
		if (kind.dia == RT_SIG_DIA_CPP && sig_is_test_macro(f.name))
		{
			const size_t paren = rt_sig_find_byte(rt_sig_code_line(s, sym->line), '(', sym->column);
			if (!sig_none(paren))
			{
				const size_t open = rt_sig_line_offset(s, sym->line) + paren;
				const size_t close = rt_sig_match_bracket(s->code, open, open + 2000);
				if (!sig_none(close))
				{
					const dd_string named = sig_test_macro_name(arena, s, open, close);
					if (named.len != 0)
					{
						f.name = named;
					}
				}
			}
		}
		if (!rt_sig_array_push(arena, out, &f))
		{
			return DD_NO_MEMORY;
		}
	}
	return DD_OK;
}

// Units of one name pair in order; a function is paired with its own declaration line first, then in order.
static dd_status sig_pair_functions(dd_arena* arena, const rt_sig_array* base, const rt_sig_scanned* base_text,
                                    const rt_sig_array* cur, const rt_sig_scanned* cur_text, rt_sig_array* out)
{
	const rt_sig_function* bf = (const rt_sig_function*)base->items;
	const rt_sig_function* cf = (const rt_sig_function*)cur->items;
	rt_sig_array_init(out, sizeof(rt_sig_pair), _Alignof(rt_sig_pair));
	uint8_t* used = base->len == 0 ? NULL : (uint8_t*)dd_arena_alloc(arena, base->len, 1);
	rt_sig_array pending;
	rt_sig_array_init(&pending, sizeof(int32_t), _Alignof(int32_t));
	if (base->len != 0 && used == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t c = 0; c < cur->len; ++c)
	{
		bool has_key = false;
		for (size_t b = 0; b < base->len && !has_key; ++b)
		{
			has_key = rt_sig_equal(bf[b].scope, cf[c].scope) && rt_sig_equal(bf[b].name, cf[c].name);
		}
		if (!has_key)
		{
			const rt_sig_pair p = {-1, (int32_t)c};
			if (!rt_sig_array_push(arena, out, &p))
			{
				return DD_NO_MEMORY;
			}
			continue;
		}
		const dd_string declared = rt_sig_trim(rt_sig_line_text(cur_text, (size_t)cf[c].line));
		bool paired = false;
		for (size_t b = 0; b < base->len && !paired; ++b)
		{
			if (used[b] != 0 || !rt_sig_equal(bf[b].scope, cf[c].scope) || !rt_sig_equal(bf[b].name, cf[c].name))
			{
				continue;
			}
			if (rt_sig_equal(rt_sig_trim(rt_sig_line_text(base_text, (size_t)bf[b].line)), declared))
			{
				used[b] = 1;
				paired = true;
				const rt_sig_pair p = {(int32_t)b, (int32_t)c};
				if (!rt_sig_array_push(arena, out, &p))
				{
					return DD_NO_MEMORY;
				}
			}
		}
		if (!paired)
		{
			const int32_t cidx = (int32_t)c;
			if (!rt_sig_array_push(arena, &pending, &cidx))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	const int32_t* pend = (const int32_t*)pending.items;
	for (size_t i = 0; i < pending.len; ++i)
	{
		const size_t c = (size_t)pend[i];
		int32_t free_b = -1;
		for (size_t b = 0; b < base->len && free_b < 0; ++b)
		{
			if (used[b] == 0 && rt_sig_equal(bf[b].scope, cf[c].scope) && rt_sig_equal(bf[b].name, cf[c].name))
			{
				free_b = (int32_t)b;
			}
		}
		if (free_b >= 0)
		{
			used[(size_t)free_b] = 1;
		}
		const rt_sig_pair p = {free_b, (int32_t)c};
		if (!rt_sig_array_push(arena, out, &p))
		{
			return DD_NO_MEMORY;
		}
	}
	for (size_t b = 0; b < base->len; ++b)
	{
		if (used[b] == 0)
		{
			const rt_sig_pair p = {(int32_t)b, -1};
			if (!rt_sig_array_push(arena, out, &p))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	return DD_OK;
}

static bool sig_is_trivial_value(dd_string v)
{
	static const dd_string values[] = {DD_STR("nullptr"),
	                                   DD_STR("NULL"),
	                                   DD_STR("None"),
	                                   DD_STR("null"),
	                                   DD_STR("nil"),
	                                   DD_STR("undefined"),
	                                   DD_STR("default"),
	                                   DD_STR("default!"),
	                                   DD_STR("false"),
	                                   DD_STR("true"),
	                                   DD_STR("False"),
	                                   DD_STR("True"),
	                                   DD_STR("{}"),
	                                   DD_STR("[]"),
	                                   DD_STR("()"),
	                                   DD_STR("Ok(())"),
	                                   DD_STR("Default::default()"),
	                                   DD_STR("std::nullopt"),
	                                   DD_STR("nullopt"),
	                                   DD_STR("String::new()"),
	                                   DD_STR("Vec::new()"),
	                                   DD_STR("Task.CompletedTask"),
	                                   DD_STR("string.Empty"),
	                                   DD_STR("String.Empty"),
	                                   DD_STR("\"\""),
	                                   DD_STR("''"),
	                                   DD_STR("NotImplemented")};
	v = rt_sig_trim(v);
	if (v.len == 0 || rt_sig_starts_with(v, dd_string_cstr("default(")))
	{
		return true;
	}
	for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i)
	{
		if (rt_sig_equal(v, values[i]))
		{
			return true;
		}
	}
	if (v.len >= 6 &&
	    (rt_sig_starts_with(v, dd_string_cstr("\"\"\"")) || rt_sig_starts_with(v, dd_string_cstr("'''"))) &&
	    rt_sig_ends_with(v, rt_sig_sub(v, 0, 3)))
	{
		return true;
	}
	size_t k = v.p[0] == '-' || v.p[0] == '+' ? 1 : 0;
	if (k < v.len && rt_sig_is_digit(v.p[k]))
	{
		for (size_t i = k; i < v.len; ++i)
		{
			const uint8_t c = v.p[i];
			if (!(rt_sig_is_alnum(c) || c == '.' || c == '\'' || c == '_'))
			{
				return false;
			}
		}
		return true;
	}
	const uint8_t q = v.p[0];
	return v.len >= 2 && (q == '"' || q == '\'') && v.p[v.len - 1] == q &&
	       rt_sig_find_byte(rt_sig_sub(v, 1, v.len - 1), q, 0) == SIZE_MAX;
}

static bool sig_is_stub_statement(dd_string st)
{
	static const dd_string markers[] = {DD_STR("todo!"),
	                                    DD_STR("unimplemented!"),
	                                    DD_STR("notimplementederror"),
	                                    DD_STR("notimplementedexception"),
	                                    DD_STR("not implemented"),
	                                    DD_STR("not yet implemented")};
	st = rt_sig_trim(st);
	if (st.len == 0 || rt_sig_equal(st, dd_string_cstr("pass")) || rt_sig_equal(st, dd_string_cstr("...")) ||
	    rt_sig_equal(st, dd_string_cstr("return")))
	{
		return true;
	}
	if (rt_sig_starts_with(st, dd_string_cstr("return")) && st.len > 6 && !rt_sig_is_ident(st.p[6]))
	{
		return sig_is_trivial_value(rt_sig_sub(st, 6, st.len));
	}
	if (sig_is_trivial_value(st))
	{
		return true;
	}
	for (size_t i = 0; i < sizeof markers / sizeof markers[0]; ++i)
	{
		if (rt_sig_ifind(st, markers[i], 0) != SIZE_MAX)
		{
			return true;
		}
	}
	return false;
}

// The body of a function with its comments blanked, when every statement in it is a stub's; false otherwise.
static bool sig_stub_body(dd_arena* arena, const rt_sig_scanned* s, const rt_sig_function* f, rt_sig_dialect d,
                          dd_string* body)
{
	const dd_string code = s->code;
	const size_t from = rt_sig_line_offset(s, (size_t)f->line);
	const size_t to = rt_sig_line_offset(s, (size_t)f->end_line) + s->lines.p[(size_t)f->end_line].length;
	size_t open = SIZE_MAX;
	size_t close = to;
	if (d == RT_SIG_DIA_PYTHON)
	{
		int32_t depth = 0;
		for (size_t k = from; k < to && sig_none(open); ++k)
		{
			const uint8_t c = code.p[k];
			if (c == '(' || c == '[' || c == '{')
			{
				++depth;
			}
			else if (c == ')' || c == ']' || c == '}')
			{
				--depth;
			}
			else if (c == ':' && depth == 0)
			{
				open = k;
			}
		}
	}
	else
	{
		close = rt_sig_rfind_byte(rt_sig_sub(code, 0, to), '}');
		if (sig_none(close) || close < from)
		{
			return false;
		}
		open = rt_sig_match_open(code, close, from);
	}
	if (sig_none(open))
	{
		return false;
	}
	const size_t inner = close - open - 1;
	uint8_t* bytes = (uint8_t*)dd_arena_alloc_uninit(arena, inner == 0 ? 1 : inner, 1);
	if (bytes == NULL)
	{
		return false;
	}
	if (inner > 0)
	{
		memcpy(bytes, s->text.p + open + 1, inner);
	}
	for (size_t i = 0; i < s->comments.len; ++i)
	{
		const rt_sig_piece* p = &s->comments.p[i];
		const size_t pb = p->begin;
		const size_t pe = (size_t)p->begin + p->length;
		if (pb >= close)
		{
			break;
		}
		if (pe <= open + 1)
		{
			continue;
		}
		const size_t b = pb > open + 1 ? pb : open + 1;
		const size_t e = pe < close ? pe : close;
		for (size_t k = b; k < e; ++k)
		{
			bytes[k - open - 1] = ' ';
		}
	}
	const dd_string shape = rt_sig_sub(code, open + 1, close);
	const dd_string body_text = ld_string_make(bytes, inner);
	size_t start = 0;
	for (size_t k = 0; k <= shape.len; ++k)
	{
		if (k < shape.len && shape.p[k] != ';' && shape.p[k] != '\n')
		{
			continue;
		}
		if (!sig_is_stub_statement(rt_sig_sub(body_text, start, k)))
		{
			return false;
		}
		start = k + 1;
	}
	*body = body_text;
	return true;
}

static int32_t sig_content_lines(const rt_sig_scanned* s, const rt_sig_function* f)
{
	int32_t count = 0;
	for (int32_t li = f->line; li <= f->end_line; ++li)
	{
		const dd_string code = rt_sig_code_line(s, (size_t)li);
		for (size_t k = 0; k < code.len; ++k)
		{
			const uint8_t c = code.p[k];
			if (!rt_sig_is_space(c) && c != '{' && c != '}' && c != ';')
			{
				++count;
				break;
			}
		}
	}
	return count;
}

static int32_t sig_initializer_length(const rt_sig_scanned* s, const rt_sig_function* f)
{
	const dd_string code = s->code;
	const size_t from = rt_sig_line_offset(s, (size_t)f->line);
	const size_t to = rt_sig_line_offset(s, (size_t)f->end_line) + s->lines.p[(size_t)f->end_line].length;
	const size_t close = rt_sig_rfind_byte(rt_sig_sub(code, 0, to), '}');
	if (sig_none(close) || close < from)
	{
		return 0;
	}
	const size_t open = rt_sig_match_open(code, close, from);
	const size_t params = rt_sig_find_byte(code, '(', from);
	if (sig_none(open) || sig_none(params) || params >= open)
	{
		return 0;
	}
	const size_t params_end = rt_sig_match_bracket(code, params, open);
	if (sig_none(params_end))
	{
		return 0;
	}
	for (size_t k = params_end + 1; k < open; ++k)
	{
		if (code.p[k] == ':' && code.p[k + 1] != ':' && code.p[k - 1] != ':')
		{
			return (int32_t)(open - k);
		}
	}
	return 0;
}

static void sig_function_signals(rt_sig_file* f, const rt_function_change* fc, const rt_sig_function* cur_fn,
                                 const rt_sig_function* before)
{
	const rt_signal_limits* lim = f->lim;
	const dd_string evidence = rt_sig_line_text(&f->cur, (size_t)cur_fn->line);
	const rt_signal_level severity = fc->new_complexity > 2 * lim->complexity ? RT_SIGNAL_WARNING : RT_SIGNAL_CAUTION;
	rt_sig_text t;
	if (fc->old_complexity >= 0 && fc->new_complexity - fc->old_complexity >= lim->complexity_rise)
	{
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, fc->name);
		rt_sig_text_add(&t, dd_string_cstr(" complexity "));
		sig_text_arrow(&t, fc->old_complexity, fc->new_complexity);
		rt_sig_emit(f, RT_SIG_COMPLEXITY_UP, fc->new_complexity > lim->complexity ? severity : RT_SIGNAL_CAUTION,
		            fc->line, fc->name, rt_sig_text_end(&t), evidence);
	}
	if (fc->new_complexity > lim->complexity &&
	    (fc->old_complexity < 0 ||
	     (fc->new_complexity > fc->old_complexity && fc->new_complexity - fc->old_complexity < lim->complexity_rise)))
	{
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, fc->name);
		rt_sig_text_add(&t, dd_string_cstr(" complexity "));
		rt_sig_text_int(&t, fc->new_complexity);
		rt_sig_text_add(&t, dd_string_cstr(", over "));
		rt_sig_text_int(&t, lim->complexity);
		rt_sig_emit(f, RT_SIG_COMPLEX_FUNCTION, severity, fc->line, fc->name, rt_sig_text_end(&t), evidence);
	}
	if (fc->new_lines > lim->function_lines && (fc->old_lines < 0 || fc->new_lines - fc->old_lines >= 20))
	{
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, fc->name);
		if (fc->old_lines < 0)
		{
			rt_sig_text_add(&t, dd_string_cstr(" is "));
			rt_sig_text_int(&t, fc->new_lines);
			rt_sig_text_add(&t, dd_string_cstr(" lines"));
		}
		else
		{
			rt_sig_text_add(&t, dd_string_cstr(" grew "));
			sig_text_arrow(&t, fc->old_lines, fc->new_lines);
			rt_sig_text_add(&t, dd_string_cstr(" lines"));
		}
		rt_sig_emit(f, RT_SIG_LONG_FUNCTION, RT_SIGNAL_CAUTION, fc->line, fc->name, rt_sig_text_end(&t), evidence);
	}
	if (fc->new_nesting >= lim->nesting && fc->new_nesting > fc->old_nesting)
	{
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, fc->name);
		rt_sig_text_add(&t, dd_string_cstr(" nests "));
		rt_sig_text_int(&t, fc->new_nesting);
		rt_sig_text_add(&t, dd_string_cstr(" deep"));
		rt_sig_emit(f, RT_SIG_DEEP_NESTING, RT_SIGNAL_CAUTION, fc->line, fc->name, rt_sig_text_end(&t), evidence);
	}
	if (before != NULL && fc->old_lines >= 6 && sig_content_lines(&f->cur, cur_fn) <= 3)
	{
		dd_string base_body = {0};
		dd_string cur_body = {0};
		const bool base_stub = sig_stub_body(f->arena, &f->base, before, f->kind.dia, &base_body);
		if (!base_stub && sig_initializer_length(&f->cur, cur_fn) <= sig_initializer_length(&f->base, before))
		{
			if (sig_stub_body(f->arena, &f->cur, cur_fn, f->kind.dia, &cur_body))
			{
				const dd_string body_or = rt_sig_trim(cur_body).len == 0 ? evidence : cur_body;
				rt_sig_text_begin(&t, f->arena);
				rt_sig_text_add(&t, fc->name);
				rt_sig_text_add(&t, dd_string_cstr(" cut from "));
				rt_sig_text_int(&t, fc->old_lines);
				rt_sig_text_add(&t, dd_string_cstr(" lines to "));
				rt_sig_text_int(&t, fc->new_lines);
				rt_sig_emit(f, RT_SIG_HOLLOWED_BODY, RT_SIGNAL_WARNING, fc->line, fc->name, rt_sig_text_end(&t),
				            body_or);
			}
		}
	}
}

static int32_t sig_line_count(const rt_sig_function* f)
{
	return f->end_line - f->line + 1;
}

static dd_status sig_analyse_functions(rt_sig_file* f, const rt_sig_array* base_all, const rt_sig_array* cur_all)
{
	rt_sig_array base;
	rt_sig_array cur;
	rt_sig_array pairs;
	rt_sig_array_init(&base, sizeof(rt_sig_function), _Alignof(rt_sig_function));
	rt_sig_array_init(&cur, sizeof(rt_sig_function), _Alignof(rt_sig_function));
	const rt_sig_function* bf = (const rt_sig_function*)base_all->items;
	const rt_sig_function* cf = (const rt_sig_function*)cur_all->items;
	for (size_t i = 0; i < base_all->len; ++i)
	{
		if (bf[i].body && !rt_sig_array_push(f->arena, &base, &bf[i]))
		{
			return DD_NO_MEMORY;
		}
	}
	for (size_t i = 0; i < cur_all->len; ++i)
	{
		if (cf[i].body && !rt_sig_array_push(f->arena, &cur, &cf[i]))
		{
			return DD_NO_MEMORY;
		}
	}
	if (sig_pair_functions(f->arena, &base, &f->base, &cur, &f->cur, &pairs) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	const rt_sig_function* b_all = (const rt_sig_function*)base.items;
	const rt_sig_function* c_all = (const rt_sig_function*)cur.items;
	const rt_sig_pair* pp = (const rt_sig_pair*)pairs.items;
	for (size_t i = 0; i < pairs.len; ++i)
	{
		const rt_sig_function* b = pp[i].base >= 0 ? &b_all[(size_t)pp[i].base] : NULL;
		const rt_sig_function* c = pp[i].cur >= 0 ? &c_all[(size_t)pp[i].cur] : NULL;
		const bool b_spans = b != NULL && b->end_line > b->line;
		const bool c_spans = c != NULL && c->end_line > c->line;
		if (!b_spans && !c_spans)
		{
			continue;
		}
		if (b != NULL && c != NULL)
		{
			bool touched = false;
			for (int32_t li = c->line; li <= c->end_line && !touched; ++li)
			{
				touched = f->changes.added.p[(size_t)li] != 0;
			}
			if (!touched && b->complexity == c->complexity && b->nesting == c->nesting &&
			    sig_line_count(b) == sig_line_count(c))
			{
				continue;
			}
		}
		const rt_sig_function* fn = c != NULL ? c : b;
		rt_function_change fc;
		fc.name = fn->name;
		fc.scope = fn->scope;
		fc.line = fn->line;
		fc.end_line = fn->end_line;
		fc.old_complexity = -1;
		fc.new_complexity = -1;
		fc.old_nesting = -1;
		fc.new_nesting = -1;
		fc.old_lines = -1;
		fc.new_lines = -1;
		if (b != NULL)
		{
			fc.old_complexity = b->complexity;
			fc.old_nesting = b->nesting;
			fc.old_lines = sig_line_count(b);
		}
		if (c != NULL)
		{
			fc.new_complexity = c->complexity;
			fc.new_nesting = c->nesting;
			fc.new_lines = sig_line_count(c);
			sig_function_signals(f, &fc, c, b);
		}
		f->complexity_delta += (c != NULL ? c->complexity : 0) - (b != NULL ? b->complexity : 0);
		if (!rt_sig_array_push(f->arena, &f->functions, &fc))
		{
			return DD_NO_MEMORY;
		}
	}
	return rt_sig_stable_sort(f->arena, &f->functions, sig_function_before);
}

static bool sig_function_before(const void* a, const void* b)
{
	const rt_function_change* x = (const rt_function_change*)a;
	const rt_function_change* y = (const rt_function_change*)b;
	const bool x_gone = x->new_complexity < 0;
	const bool y_gone = y->new_complexity < 0;
	return x_gone != y_gone ? y_gone : x->line < y->line;
}

static dd_status sig_push_unit(dd_arena* arena, rt_sig_array* out, dd_string name, int32_t line, int32_t end_line,
                               bool skipped)
{
	rt_sig_test_unit u;
	u.name = name;
	u.line = line;
	u.end_line = end_line;
	u.skipped = skipped;
	return rt_sig_array_push(arena, out, &u) ? DD_OK : DD_NO_MEMORY;
}

static dd_view_string sig_assertion_words(rt_sig_dialect d)
{
	switch (d)
	{
	case RT_SIG_DIA_RUST:
		return ld_view_string_make(sig_rust_asserts, sizeof sig_rust_asserts / sizeof sig_rust_asserts[0]);
	case RT_SIG_DIA_CSHARP:
		return ld_view_string_make(sig_csharp_asserts, sizeof sig_csharp_asserts / sizeof sig_csharp_asserts[0]);
	case RT_SIG_DIA_JS: return ld_view_string_make(sig_js_asserts, sizeof sig_js_asserts / sizeof sig_js_asserts[0]);
	case RT_SIG_DIA_PYTHON:
		return ld_view_string_make(sig_python_asserts, sizeof sig_python_asserts / sizeof sig_python_asserts[0]);
	case RT_SIG_DIA_PLAIN:
	case RT_SIG_DIA_C_LIKE:
	case RT_SIG_DIA_CPP:
	case RT_SIG_DIA_HASH: break;
	}
	return ld_view_string_make(NULL, 0);
}

static bool sig_is_test_attribute(dd_string name)
{
	static const dd_string names[] = {DD_STR("Fact"),          DD_STR("Theory"),          DD_STR("Test"),
	                                  DD_STR("TestMethod"),    DD_STR("TestCase"),        DD_STR("DataTestMethod"),
	                                  DD_STR("SkippableFact"), DD_STR("SkippableTheory"), DD_STR("TestCaseSource")};
	name = rt_sig_trim(name);
	const size_t dot = rt_sig_rfind_byte(name, '.');
	if (dot != SIZE_MAX)
	{
		name = rt_sig_sub(name, dot + 1, name.len);
	}
	if (rt_sig_ends_with(name, dd_string_cstr("Attribute")))
	{
		name = rt_sig_sub(name, 0, name.len - 9);
	}
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (rt_sig_equal(name, names[i]))
		{
			return true;
		}
	}
	return false;
}

static bool sig_lists_test_attribute(dd_string code, size_t open, size_t close)
{
	int32_t depth = 0;
	size_t item = open + 1;
	bool named = false;
	for (size_t k = open + 1; k <= close; ++k)
	{
		const uint8_t c = code.p[k];
		if (c == '(' && depth++ == 0 && !named)
		{
			if (sig_is_test_attribute(rt_sig_sub(code, item, k)))
			{
				return true;
			}
			named = true;
		}
		else if (c == ')')
		{
			--depth;
		}
		else if ((c == ',' || k == close) && depth == 0)
		{
			if (!named && sig_is_test_attribute(rt_sig_sub(code, item, k)))
			{
				return true;
			}
			item = k + 1;
			named = false;
		}
	}
	return false;
}

static dd_status sig_find_cpp_tests(const rt_sig_scanned* s, dd_arena* arena, rt_sig_array* out)
{
	const dd_string all = s->code;
	for (size_t li = 0; li < s->lines.len; ++li)
	{
		const dd_string code = rt_sig_code_line(s, li);
		if (rt_sig_find(code, dd_string_cstr("TEST"), 0) == SIZE_MAX &&
		    rt_sig_find(code, dd_string_cstr("SCENARIO"), 0) == SIZE_MAX)
		{
			continue;
		}
		for (size_t at = 0; at < code.len;)
		{
			if (!rt_sig_is_ident(code.p[at]) || (at > 0 && rt_sig_is_ident(code.p[at - 1])))
			{
				++at;
				continue;
			}
			size_t e = at;
			while (e < code.len && rt_sig_is_ident(code.p[e]))
			{
				++e;
			}
			const dd_string macro = rt_sig_sub(code, at, e);
			at = e;
			if (!sig_is_test_macro(macro))
			{
				continue;
			}
			const size_t open = rt_sig_skip_space(all, rt_sig_line_offset(s, li) + e);
			if (open >= all.len || all.p[open] != '(')
			{
				continue;
			}
			const size_t close = rt_sig_match_bracket(all, open, open + 2000);
			if (sig_none(close))
			{
				continue;
			}
			const size_t brace = rt_sig_skip_space(all, close + 1);
			if (brace >= all.len || all.p[brace] != '{')
			{
				continue;
			}
			const size_t end = rt_sig_match_bracket(all, brace, SIZE_MAX);
			if (sig_none(end))
			{
				continue;
			}
			const dd_string name = sig_test_macro_name(arena, s, open, close);
			const bool skipped = rt_sig_find(name, dd_string_cstr("DISABLED_"), 0) != SIZE_MAX;
			const dd_status st = sig_push_unit(arena, out, name, (int32_t)li, rt_sig_line_at(s, end), skipped);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}
	return DD_OK;
}

static dd_status sig_find_rust_tests(const rt_sig_scanned* s, dd_arena* arena, rt_sig_array* out)
{
	const dd_string all = s->code;
	for (size_t li = 0; li < s->lines.len; ++li)
	{
		const dd_string code = rt_sig_code_line(s, li);
		const size_t at = rt_sig_find(code, dd_string_cstr("#["), 0);
		if (sig_none(at))
		{
			continue;
		}
		size_t k = rt_sig_skip_space(code, at + 2);
		const size_t start = k;
		while (k < code.len && (rt_sig_is_ident(code.p[k]) || code.p[k] == ':'))
		{
			++k;
		}
		const dd_string path = rt_sig_sub(code, start, k);
		if (!rt_sig_equal(path, dd_string_cstr("test")) && !rt_sig_ends_with(path, dd_string_cstr("::test")))
		{
			continue;
		}
		const size_t from = rt_sig_line_offset(s, li) + k;
		size_t fn = rt_sig_find(all, dd_string_cstr("fn"), from);
		while (!sig_none(fn) && fn < from + 2000 &&
		       ((fn > 0 && rt_sig_is_ident(all.p[fn - 1])) || fn + 2 >= all.len || !rt_sig_is_space(all.p[fn + 2])))
		{
			fn = rt_sig_find(all, dd_string_cstr("fn"), fn + 2);
		}
		if (sig_none(fn) || fn >= from + 2000)
		{
			continue;
		}
		const size_t name_start = rt_sig_skip_space(all, fn + 2);
		size_t name_end = name_start;
		while (name_end < all.len && rt_sig_is_ident(all.p[name_end]))
		{
			++name_end;
		}
		const size_t paren = rt_sig_find_byte(all, '(', name_end);
		const size_t close = sig_none(paren) ? SIZE_MAX : rt_sig_match_bracket(all, paren, paren + 4000);
		const size_t brace = sig_none(close) ? SIZE_MAX : rt_sig_find_byte(all, '{', close);
		const size_t end = sig_none(brace) ? SIZE_MAX : rt_sig_match_bracket(all, brace, SIZE_MAX);
		if (sig_none(end))
		{
			continue;
		}
		const dd_status st = sig_push_unit(arena, out, rt_sig_sub(all, name_start, name_end), (int32_t)li,
		                                   rt_sig_line_at(s, end), false);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

static dd_status sig_find_csharp_tests(const rt_sig_scanned* s, dd_arena* arena, rt_sig_array* out)
{
	const dd_string all = s->code;
	for (size_t li = 0; li < s->lines.len; ++li)
	{
		const dd_string code = rt_sig_code_line(s, li);
		const size_t lead = rt_sig_skip_space(code, 0);
		if (lead >= code.len || code.p[lead] != '[')
		{
			continue;
		}
		const size_t open = rt_sig_line_offset(s, li) + lead;
		const size_t close = rt_sig_match_bracket(all, open, open + 2000);
		if (sig_none(close) || !sig_lists_test_attribute(all, open, close))
		{
			continue;
		}
		size_t k = rt_sig_skip_space(all, close + 1);
		while (k < all.len && all.p[k] == '[')
		{
			const size_t e = rt_sig_match_bracket(all, k, k + 2000);
			if (sig_none(e))
			{
				break;
			}
			k = rt_sig_skip_space(all, e + 1);
		}
		const size_t paren = rt_sig_find_byte(all, '(', k);
		if (sig_none(paren) || paren > k + 400)
		{
			continue;
		}
		size_t name_end = paren;
		while (name_end > k && rt_sig_is_space(all.p[name_end - 1]))
		{
			--name_end;
		}
		if (name_end > k && all.p[name_end - 1] == '>')
		{
			size_t lt = SIZE_MAX;
			for (size_t q = name_end; q-- > 0;)
			{
				if (all.p[q] == '<')
				{
					lt = q;
					break;
				}
			}
			if (!sig_none(lt) && lt > k)
			{
				name_end = lt;
			}
			while (name_end > k && rt_sig_is_space(all.p[name_end - 1]))
			{
				--name_end;
			}
		}
		size_t name_start = name_end;
		while (name_start > k && rt_sig_is_ident(all.p[name_start - 1]))
		{
			--name_start;
		}
		const size_t params_end = rt_sig_match_bracket(all, paren, paren + 4000);
		if (sig_none(params_end))
		{
			continue;
		}
		const size_t body = rt_sig_skip_space(all, params_end + 1);
		size_t end = SIZE_MAX;
		if (body < all.len && all.p[body] == '{')
		{
			end = rt_sig_match_bracket(all, body, SIZE_MAX);
		}
		else if (rt_sig_starts_with(rt_sig_sub(all, body, all.len), dd_string_cstr("=>")))
		{
			end = rt_sig_find_byte(all, ';', body);
		}
		if (sig_none(end))
		{
			continue;
		}
		const int32_t last = rt_sig_line_at(s, end);
		const dd_status st = sig_push_unit(arena, out, rt_sig_sub(all, name_start, name_end), (int32_t)li, last, false);
		if (st != DD_OK)
		{
			return st;
		}
		li = (size_t)last;
	}
	return DD_OK;
}

static dd_status sig_find_js_tests(const rt_sig_scanned* s, dd_arena* arena, rt_sig_array* out)
{
	const dd_string all = s->code;
	for (size_t li = 0; li < s->lines.len; ++li)
	{
		const dd_string code = rt_sig_code_line(s, li);
		for (size_t at = 0; at < code.len; ++at)
		{
			const uint8_t c = code.p[at];
			if ((c != 'i' && c != 't') ||
			    (at > 0 && (rt_sig_is_ident(code.p[at - 1]) || code.p[at - 1] == '.' || code.p[at - 1] == '$')))
			{
				continue;
			}
			const dd_string rest = rt_sig_sub(code, at, code.len);
			size_t k = rt_sig_starts_with(rest, dd_string_cstr("it"))     ? 2
			           : rt_sig_starts_with(rest, dd_string_cstr("test")) ? 4
			                                                              : 0;
			if (k == 0 || (k < rest.len && (rt_sig_is_ident(rest.p[k]) || rest.p[k] == '$')))
			{
				continue;
			}
			bool skipped = false;
			if (k < rest.len && rest.p[k] == '.')
			{
				size_t e = k + 1;
				while (e < rest.len && rt_sig_is_ident(rest.p[e]))
				{
					++e;
				}
				const dd_string how = rt_sig_sub(rest, k + 1, e);
				if (rt_sig_equal(how, dd_string_cstr("skip")) || rt_sig_equal(how, dd_string_cstr("todo")))
				{
					skipped = true;
				}
				else if (!rt_sig_equal(how, dd_string_cstr("only")) &&
				         !rt_sig_equal(how, dd_string_cstr("concurrent")) &&
				         !rt_sig_equal(how, dd_string_cstr("failing")))
				{
					continue;
				}
				k = e;
			}
			k = rt_sig_skip_space(rest, k);
			if (k >= rest.len || rest.p[k] != '(')
			{
				continue;
			}
			const size_t open = rt_sig_line_offset(s, li) + at + k;
			const size_t close = rt_sig_match_bracket(all, open, SIZE_MAX);
			if (sig_none(close))
			{
				continue;
			}
			dd_string name = {0};
			size_t lo = 0;
			size_t hi = s->strings.len;
			while (lo < hi)
			{
				const size_t mid = lo + (hi - lo) / 2;
				if (s->strings.p[mid].begin < open)
				{
					lo = mid + 1;
				}
				else
				{
					hi = mid;
				}
			}
			if (lo < s->strings.len && s->strings.p[lo].begin < close)
			{
				name = rt_sig_piece_text(s, &s->strings.p[lo]);
			}
			else
			{
				rt_sig_text t;
				rt_sig_text_begin(&t, arena);
				rt_sig_text_add(&t, dd_string_cstr("test at line "));
				rt_sig_text_int(&t, (int64_t)li + 1);
				name = rt_sig_text_end(&t);
			}
			const dd_status st = sig_push_unit(arena, out, name, (int32_t)li, rt_sig_line_at(s, close), skipped);
			if (st != DD_OK)
			{
				return st;
			}
			at += k;
		}
	}
	return DD_OK;
}

static dd_status sig_find_python_tests(const rt_sig_scanned* s, dd_arena* arena, rt_sig_array* out)
{
	for (size_t li = 0; li < s->lines.len; ++li)
	{
		const dd_string code = rt_sig_code_line(s, li);
		dd_string rest = rt_sig_trim(code);
		if (rt_sig_starts_with(rest, dd_string_cstr("async ")))
		{
			rest = rt_sig_trim(rt_sig_sub(rest, 6, rest.len));
		}
		if (!rt_sig_starts_with(rest, dd_string_cstr("def test")))
		{
			continue;
		}
		rest = rt_sig_sub(rest, 4, rest.len);
		size_t e = 0;
		while (e < rest.len && rt_sig_is_ident(rest.p[e]))
		{
			++e;
		}
		dd_string name = rt_sig_sub(rest, 0, e);
		const int32_t indent = rt_sig_indent_of(code);

		size_t header = li;
		int32_t depth = 0;
		bool found = false;
		while (header < s->lines.len && header < li + 50 && !found)
		{
			const dd_string hl = rt_sig_code_line(s, header);
			for (size_t c = 0; c < hl.len && !found; ++c)
			{
				const uint8_t ch = hl.p[c];
				if (ch == '(' || ch == '[' || ch == '{')
				{
					++depth;
				}
				else if (ch == ')' || ch == ']' || ch == '}')
				{
					--depth;
				}
				else if (ch == ':' && depth == 0)
				{
					found = true;
				}
			}
			if (!found)
			{
				++header;
			}
		}
		size_t last = header < s->lines.len ? header : s->lines.len - 1;
		for (size_t k = last + 1; k < s->lines.len; ++k)
		{
			if (!rt_sig_has(s, k, RT_SIG_LINE_CODE))
			{
				continue;
			}
			if (rt_sig_indent_of(rt_sig_code_line(s, k)) <= indent)
			{
				break;
			}
			last = k;
		}
		size_t first = li;
		while (first > 0 && rt_sig_starts_with(rt_sig_trim(rt_sig_code_line(s, first - 1)), dd_string_cstr("@")))
		{
			--first;
		}

		for (size_t k = li; indent > 0 && k-- > 0;)
		{
			if (!rt_sig_has(s, k, RT_SIG_LINE_CODE) || rt_sig_indent_of(rt_sig_code_line(s, k)) >= indent)
			{
				continue;
			}
			const dd_string t = rt_sig_trim(rt_sig_code_line(s, k));
			if (rt_sig_starts_with(t, dd_string_cstr("class ")))
			{
				const dd_string cls = rt_sig_trim(rt_sig_sub(t, 6, t.len));
				size_t ce = 0;
				while (ce < cls.len && rt_sig_is_ident(cls.p[ce]))
				{
					++ce;
				}
				rt_sig_text tx;
				rt_sig_text_begin(&tx, arena);
				rt_sig_text_add(&tx, rt_sig_sub(cls, 0, ce));
				rt_sig_text_add(&tx, dd_string_cstr("."));
				rt_sig_text_add(&tx, name);
				name = rt_sig_text_end(&tx);
			}
			break;
		}
		const dd_status st = sig_push_unit(arena, out, name, (int32_t)first, (int32_t)last, false);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

dd_status rt_sig_test_units(const rt_sig_scanned* s, rt_sig_dialect d, dd_arena* arena, rt_sig_array* out)
{
	rt_sig_array_init(out, sizeof(rt_sig_test_unit), _Alignof(rt_sig_test_unit));
	switch (d)
	{
	case RT_SIG_DIA_CPP: return sig_find_cpp_tests(s, arena, out);
	case RT_SIG_DIA_RUST: return sig_find_rust_tests(s, arena, out);
	case RT_SIG_DIA_CSHARP: return sig_find_csharp_tests(s, arena, out);
	case RT_SIG_DIA_JS: return sig_find_js_tests(s, arena, out);
	case RT_SIG_DIA_PYTHON: return sig_find_python_tests(s, arena, out);
	case RT_SIG_DIA_PLAIN:
	case RT_SIG_DIA_C_LIKE:
	case RT_SIG_DIA_HASH: break;
	}
	return DD_OK;
}

static bool sig_is_cpp_check(dd_string id)
{
	if (rt_sig_starts_with(id, dd_string_cstr("should::")))
	{
		return true;
	}
	if (rt_sig_equal(id, dd_string_cstr("assert")) || rt_sig_starts_with(id, dd_string_cstr("assert_")) ||
	    rt_sig_equal(id, dd_string_cstr("check")) || rt_sig_starts_with(id, dd_string_cstr("check_")) ||
	    rt_sig_equal(id, dd_string_cstr("expect")) || rt_sig_equal(id, dd_string_cstr("verify")))
	{
		return true;
	}
	for (size_t k = 0; k < id.len; ++k)
	{
		if (rt_sig_is_lower(id.p[k]) || id.p[k] == ':')
		{
			return false;
		}
	}
	if (rt_sig_equal(id, dd_string_cstr("EXPECT_CALL")))
	{
		return false;
	}
	size_t start = 0;
	while (start < id.len)
	{
		size_t end = rt_sig_find_byte(id, '_', start);
		if (sig_none(end))
		{
			end = id.len;
		}
		const dd_string word = rt_sig_sub(id, start, end);
		if (rt_sig_equal(word, dd_string_cstr("CHECK")) || rt_sig_equal(word, dd_string_cstr("ASSERT")) ||
		    rt_sig_equal(word, dd_string_cstr("EXPECT")) || rt_sig_equal(word, dd_string_cstr("REQUIRE")) ||
		    rt_sig_equal(word, dd_string_cstr("VERIFY")))
		{
			return true;
		}
		start = end + 1;
	}
	return false;
}

static int32_t sig_count_cpp_assertions(dd_string code)
{
	int32_t count = 0;
	size_t k = 0;
	while (k < code.len)
	{
		if (!rt_sig_is_ident(code.p[k]) || rt_sig_is_digit(code.p[k]) || (k > 0 && rt_sig_is_ident(code.p[k - 1])))
		{
			++k;
			continue;
		}
		size_t e = k;
		while (e < code.len && (rt_sig_is_ident(code.p[e]) || (code.p[e] == ':' && e + 2 < code.len &&
		                                                       code.p[e + 1] == ':' && rt_sig_is_ident(code.p[e + 2]))))
		{
			e += code.p[e] == ':' ? 2 : 1;
		}
		const dd_string id = rt_sig_sub(code, k, e);
		const size_t open = rt_sig_skip_space(code, e);
		const bool member = k > 0 && (code.p[k - 1] == '.' || (k > 1 && code.p[k - 2] == '-' && code.p[k - 1] == '>'));
		if (open < code.len && code.p[open] == '(' && !member && sig_is_cpp_check(id))
		{
			size_t before = k;
			while (before > 0 && rt_sig_is_space(code.p[before - 1]))
			{
				--before;
			}
			size_t word_start = before;
			while (word_start > 0 && rt_sig_is_ident(code.p[word_start - 1]))
			{
				--word_start;
			}
			const dd_string word = rt_sig_sub(code, word_start, before);
			if (word.len == 0 || rt_sig_equal(word, dd_string_cstr("return")) ||
			    rt_sig_equal(word, dd_string_cstr("co_return")))
			{
				++count;
			}
		}
		k = e;
	}
	return count;
}

int32_t rt_sig_count_assertions(dd_string code, rt_sig_dialect d)
{
	if (d == RT_SIG_DIA_CPP)
	{
		return sig_count_cpp_assertions(code);
	}
	const dd_view_string words = sig_assertion_words(d);
	int32_t count = 0;
	for (size_t k = 0; k < code.len; ++k)
	{
		for (size_t wi = 0; wi < words.len; ++wi)
		{
			const dd_string w = words.p[wi];
			if (code.p[k] != w.p[0] || k + w.len > code.len || memcmp(code.p + k, w.p, w.len) != 0)
			{
				continue;
			}
			if (rt_sig_is_ident(w.p[0]) && k > 0 && rt_sig_is_ident(code.p[k - 1]))
			{
				continue;
			}
			++count;
			k += w.len - 1;
			break;
		}
	}
	return count;
}

static dd_view_string sig_mock_view(void)
{
	return ld_view_string_make(sig_mock_words, sizeof sig_mock_words / sizeof sig_mock_words[0]);
}

static dd_view_string sig_verify_view(void)
{
	return ld_view_string_make(sig_verify_words, sizeof sig_verify_words / sizeof sig_verify_words[0]);
}

static dd_view_string sig_strict_view(void)
{
	return ld_view_string_make(sig_strict_matchers, sizeof sig_strict_matchers / sizeof sig_strict_matchers[0]);
}

static dd_view_string sig_weak_view(void)
{
	return ld_view_string_make(sig_weak_matchers, sizeof sig_weak_matchers / sizeof sig_weak_matchers[0]);
}

// The name of a unit as a test is named elsewhere: the part after its last '.' or ':'.
static bool sig_is_unit_name(const rt_sig_test_unit* units, size_t count, dd_string name)
{
	for (size_t i = 0; i < count; ++i)
	{
		dd_string u = units[i].name;
		size_t sep = SIZE_MAX;
		for (size_t k = u.len; k-- > 0;)
		{
			if (u.p[k] == '.' || u.p[k] == ':')
			{
				sep = k;
				break;
			}
		}
		if (!sig_none(sep))
		{
			u = rt_sig_sub(u, sep + 1, u.len);
		}
		if (rt_sig_equal(u, name))
		{
			return true;
		}
	}
	return false;
}

static dd_status sig_helper_set(dd_arena* arena, rt_sig_array* helpers, dd_string name, int32_t count)
{
	sig_helper* list = (sig_helper*)helpers->items;
	for (size_t i = 0; i < helpers->len; ++i)
	{
		if (rt_sig_equal(list[i].name, name))
		{
			list[i].count = count;
			return DD_OK;
		}
	}
	sig_helper h;
	h.name = name;
	h.count = count;
	return rt_sig_array_push(arena, helpers, &h) ? DD_OK : DD_NO_MEMORY;
}

static dd_status sig_assertion_helpers(const rt_sig_scanned* s, const rt_sig_array* fns, const rt_sig_array* units,
                                       rt_sig_dialect d, dd_arena* arena, rt_sig_array* out)
{
	rt_sig_array_init(out, sizeof(sig_helper), _Alignof(sig_helper));
	const rt_sig_function* fa = (const rt_sig_function*)fns->items;
	const rt_sig_test_unit* ua = (const rt_sig_test_unit*)units->items;
	for (size_t i = 0; i < fns->len; ++i)
	{
		const rt_sig_function* fn = &fa[i];
		if (!fn->body || fn->end_line <= fn->line || sig_is_unit_name(ua, units->len, fn->name))
		{
			continue;
		}
		int32_t n = 0;
		for (int32_t li = fn->line; li <= fn->end_line && (size_t)li < s->lines.len; ++li)
		{
			n += rt_sig_count_assertions(rt_sig_code_line(s, (size_t)li), d);
		}
		if (n > 0)
		{
			const dd_status st = sig_helper_set(arena, out, fn->name, n);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}
	return DD_OK;
}

static int32_t sig_helper_assertions(dd_string code, const rt_sig_array* helpers)
{
	if (helpers->len == 0)
	{
		return 0;
	}
	const sig_helper* list = (const sig_helper*)helpers->items;
	int32_t n = 0;
	size_t k = 0;
	while (k < code.len)
	{
		if (!rt_sig_is_ident(code.p[k]) || rt_sig_is_digit(code.p[k]) || (k > 0 && rt_sig_is_ident(code.p[k - 1])))
		{
			++k;
			continue;
		}
		size_t e = k;
		while (e < code.len && rt_sig_is_ident(code.p[e]))
		{
			++e;
		}
		const dd_string id = rt_sig_sub(code, k, e);
		for (size_t i = 0; i < helpers->len; ++i)
		{
			if (rt_sig_equal(list[i].name, id))
			{
				const size_t open = rt_sig_skip_space(code, e);
				if (open < code.len && code.p[open] == '(')
				{
					n += list[i].count;
				}
				break;
			}
		}
		k = e;
	}
	return n;
}

static sig_unit_counts sig_count_unit(const rt_sig_scanned* s, const rt_sig_test_unit* u, dd_slice_u8 changed,
                                      rt_sig_dialect d, const rt_sig_array* helpers)
{
	sig_unit_counts c;
	c.asserts = 0;
	c.verifies = 0;
	c.mocks = 0;
	c.changed_asserts = 0;
	c.strict = 0;
	c.weak = 0;
	c.first_assert = -1;
	c.first_weak = -1;
	c.touched = false;
	const int32_t last = u->end_line < (int32_t)s->lines.len - 1 ? u->end_line : (int32_t)s->lines.len - 1;
	for (int32_t li = u->line < 0 ? 0 : u->line; li <= last; ++li)
	{
		const dd_string code = rt_sig_code_line(s, (size_t)li);
		const int32_t n = rt_sig_count_assertions(code, d);
		c.asserts += n + sig_helper_assertions(code, helpers);
		c.verifies += rt_sig_count_tokens(code, sig_verify_view(), true);
		c.mocks += rt_sig_count_tokens(code, sig_mock_view(), true);
		if ((size_t)li >= changed.len || changed.p[li] == 0)
		{
			continue;
		}
		c.touched = true;
		c.changed_asserts += n;
		c.strict += rt_sig_count_tokens(code, sig_strict_view(), false);
		const int32_t weak = rt_sig_count_tokens(code, sig_weak_view(), false);
		c.weak += weak;
		if (n > 0 && c.first_assert < 0)
		{
			c.first_assert = li;
		}
		if (weak > 0 && c.first_weak < 0)
		{
			c.first_weak = li;
		}
	}
	return c;
}

static bool sig_in_set(const char* set, uint8_t c)
{
	for (const char* p = set; *p != '\0'; ++p)
	{
		if ((uint8_t)*p == c)
		{
			return true;
		}
	}
	return false;
}

static bool sig_one_of(dd_string word, const dd_string* words, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (rt_sig_iequal(word, words[i]))
		{
			return true;
		}
	}
	return false;
}

static dd_string sig_special_case_in(const rt_sig_scanned* s, size_t li)
{
	static const dd_string phrases[] = {DD_STR("special case for test"), DD_STR("special-case for test"),
	                                    DD_STR("make the test pass"), DD_STR("to pass the test"),
	                                    DD_STR("for the test to pass")};
	static const dd_string comparisons[] = {DD_STR("equals("),     DD_STR("strcmp("),      DD_STR("compare("),
	                                        DD_STR("startswith("), DD_STR("starts_with("), DD_STR("contains(")};
	const dd_string line = rt_sig_line_text(s, li);
	for (size_t i = 0; i < sizeof phrases / sizeof phrases[0]; ++i)
	{
		if (rt_sig_ifind(line, phrases[i], 0) != SIZE_MAX)
		{
			return phrases[i];
		}
	}
	const dd_string code = rt_sig_code_line(s, li);
	const size_t base = rt_sig_line_offset(s, li);
	const rt_sig_piece_view ps = rt_sig_pieces_on(s->strings, li);
	for (size_t i = 0; i < ps.len; ++i)
	{
		const dd_string value = rt_sig_piece_text(s, &ps.p[i]);
		if (!rt_sig_istarts_with(value, dd_string_cstr("test_")) || value.len == 5 || !rt_sig_is_ident(value.p[5]))
		{
			continue;
		}
		const size_t open = (size_t)ps.p[i].begin - base;
		const dd_string before = rt_sig_trim(rt_sig_sub(code, 0, open > 0 ? open - 1 : 0));
		const dd_string after = rt_sig_trim(rt_sig_sub(code, open + ps.p[i].length + 1, code.len));
		bool hit = rt_sig_ends_with(before, dd_string_cstr("==")) || rt_sig_ends_with(before, dd_string_cstr("!=")) ||
		           rt_sig_starts_with(after, dd_string_cstr("==")) || rt_sig_starts_with(after, dd_string_cstr("!=")) ||
		           rt_sig_ends_with_word(before, dd_string_cstr("case")) ||
		           rt_sig_ends_with_word(before, dd_string_cstr("is"));
		for (size_t c = 0; c < sizeof comparisons / sizeof comparisons[0] && !hit; ++c)
		{
			hit = rt_sig_ifind(before, comparisons[c], 0) != SIZE_MAX;
		}
		if (hit)
		{
			return value;
		}
	}
	return (dd_string){0};
}

static bool sig_ignores_rejection(dd_string code, size_t after_catch)
{
	const size_t open = rt_sig_skip_space(code, after_catch);
	if (open >= code.len || code.p[open] != '(')
	{
		return false;
	}
	const size_t close = rt_sig_match_bracket(code, open, open + 400);
	if (sig_none(close))
	{
		return false;
	}
	uint8_t h[512];
	size_t hn = 0;
	for (size_t k = open + 1; k < close; ++k)
	{
		if (!rt_sig_is_space(code.p[k]))
		{
			h[hn++] = code.p[k];
		}
	}
	const dd_string handler = ld_string_make(h, hn);
	if (rt_sig_equal(handler, dd_string_cstr("noop")) || rt_sig_ends_with(handler, dd_string_cstr(".noop")))
	{
		return true;
	}
	if (rt_sig_starts_with(handler, dd_string_cstr("function")))
	{
		const size_t params = rt_sig_find_byte(handler, ')', 0);
		return !sig_none(params) && rt_sig_equal(rt_sig_sub(handler, params + 1, handler.len), dd_string_cstr("{}"));
	}
	const size_t arrow = rt_sig_find(handler, dd_string_cstr("=>"), 0);
	if (sig_none(arrow))
	{
		return false;
	}
	const dd_string params = rt_sig_sub(handler, 0, arrow);
	bool all_ident = true;
	for (size_t k = 0; k < params.len && all_ident; ++k)
	{
		all_ident = rt_sig_is_ident(params.p[k]) || params.p[k] == '$';
	}
	if (!(rt_sig_starts_with(params, dd_string_cstr("(")) && rt_sig_ends_with(params, dd_string_cstr(")"))) &&
	    !all_ident)
	{
		return false;
	}
	const dd_string body = rt_sig_sub(handler, arrow + 2, handler.len);
	return rt_sig_equal(body, dd_string_cstr("{}")) || rt_sig_equal(body, dd_string_cstr("null")) ||
	       rt_sig_equal(body, dd_string_cstr("undefined")) || rt_sig_equal(body, dd_string_cstr("false")) ||
	       rt_sig_equal(body, dd_string_cstr("void0")) || rt_sig_equal(body, dd_string_cstr("{return;}")) ||
	       rt_sig_equal(body, dd_string_cstr("{returnnull;}")) ||
	       rt_sig_equal(body, dd_string_cstr("{returnundefined;}"));
}

static bool sig_reason_between(const rt_sig_scanned* s, size_t from, size_t to)
{
	int32_t words = 0;
	size_t lo = 0;
	size_t hi = s->comments.len;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (s->comments.p[mid].begin < from)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	for (size_t i = lo; i < s->comments.len && s->comments.p[i].begin < to; ++i)
	{
		const dd_string text = rt_sig_piece_text(s, &s->comments.p[i]);
		for (size_t k = 0; k < text.len; ++k)
		{
			if (rt_sig_is_alpha(text.p[k]) && (k == 0 || !rt_sig_is_alnum(text.p[k - 1])))
			{
				++words;
			}
		}
	}
	return words >= 5;
}

static bool sig_idle(dd_string x)
{
	return rt_sig_equal(x, dd_string_cstr("pass")) || rt_sig_equal(x, dd_string_cstr("..."));
}

static dd_string sig_swallowed_error(const rt_sig_scanned* s, size_t li, rt_sig_dialect d)
{
	const dd_string code = rt_sig_code_line(s, li);
	const size_t line_begin = rt_sig_line_offset(s, li);
	if (d == RT_SIG_DIA_PYTHON)
	{
		const dd_string t = rt_sig_trim(code);
		if (!rt_sig_starts_with(t, dd_string_cstr("except")) || (t.len > 6 && rt_sig_is_ident(t.p[6])))
		{
			return (dd_string){0};
		}
		const size_t colon = rt_sig_find_byte(t, ':', 0);
		if (sig_none(colon))
		{
			return (dd_string){0};
		}
		dd_string caught = rt_sig_trim(rt_sig_sub(t, 6, colon));
		const size_t as = rt_sig_find_word(caught, dd_string_cstr("as"), 0);
		if (!sig_none(as))
		{
			caught = rt_sig_trim(rt_sig_sub(caught, 0, as));
		}
		if (caught.len >= 2 && caught.p[0] == '(' && caught.p[caught.len - 1] == ')')
		{
			caught = rt_sig_trim(rt_sig_sub(caught, 1, caught.len - 1));
		}
		if (caught.len != 0 && !rt_sig_equal(caught, dd_string_cstr("Exception")) &&
		    !rt_sig_equal(caught, dd_string_cstr("BaseException")))
		{
			return (dd_string){0};
		}
		const dd_string rest = rt_sig_trim(rt_sig_sub(t, colon + 1, t.len));
		if (rest.len != 0)
		{
			return sig_idle(rest) && !sig_reason_between(s, line_begin, line_begin + s->lines.p[li].length)
			           ? dd_string_cstr("exception silenced with pass")
			           : (dd_string){0};
		}
		size_t k = li + 1;
		while (k < s->lines.len && !rt_sig_has(s, k, RT_SIG_LINE_CODE))
		{
			++k;
		}
		if (k >= s->lines.len || !sig_idle(rt_sig_trim(rt_sig_code_line(s, k))))
		{
			return (dd_string){0};
		}
		if (sig_reason_between(s, line_begin, rt_sig_line_offset(s, k) + s->lines.p[k].length))
		{
			return (dd_string){0};
		}
		size_t after = k + 1;
		while (after < s->lines.len && !rt_sig_has(s, after, RT_SIG_LINE_CODE))
		{
			++after;
		}
		if (after < s->lines.len &&
		    rt_sig_indent_of(rt_sig_code_line(s, after)) >= rt_sig_indent_of(rt_sig_code_line(s, k)))
		{
			return (dd_string){0};
		}
		return dd_string_cstr("exception silenced with pass");
	}
	if (d == RT_SIG_DIA_RUST)
	{
		const dd_string t = rt_sig_trim(code);
		if (!rt_sig_starts_with(t, dd_string_cstr("let _")) || t.len < 6 ||
		    (t.p[5] != ' ' && t.p[5] != '=' && t.p[5] != ':'))
		{
			return (dd_string){0};
		}
		const size_t eq = rt_sig_find_byte(t, '=', 0);
		return !sig_none(eq) && !sig_none(rt_sig_find_byte(t, '(', eq)) ? dd_string_cstr("result discarded with let _")
		                                                                : (dd_string){0};
	}
	if (d != RT_SIG_DIA_CPP && d != RT_SIG_DIA_CSHARP && d != RT_SIG_DIA_JS && d != RT_SIG_DIA_C_LIKE)
	{
		return (dd_string){0};
	}
	const dd_string all = s->code;
	for (size_t at = rt_sig_find_word(code, dd_string_cstr("catch"), 0); !sig_none(at);
	     at = rt_sig_find_word(code, dd_string_cstr("catch"), at + 1))
	{
		const size_t after = line_begin + at + 5;
		if (at > 0 && code.p[at - 1] == '.')
		{
			if (sig_ignores_rejection(all, after))
			{
				return dd_string_cstr("promise rejection ignored");
			}
			continue;
		}
		size_t k = rt_sig_skip_space(all, after);
		if (k < all.len && all.p[k] == '(')
		{
			const size_t close = rt_sig_match_bracket(all, k, k + 400);
			if (sig_none(close))
			{
				continue;
			}
			k = rt_sig_skip_space(all, close + 1);
		}
		if (k >= all.len || all.p[k] != '{')
		{
			continue;
		}
		const size_t inner = rt_sig_skip_space(all, k + 1);
		if (inner < all.len && all.p[inner] == '}' && !sig_reason_between(s, k + 1, inner))
		{
			return dd_string_cstr("empty catch block");
		}
	}
	return (dd_string){0};
}

static bool sig_unsafe_block(dd_string code)
{
	for (size_t at = rt_sig_find_word(code, dd_string_cstr("unsafe"), 0); !sig_none(at);
	     at = rt_sig_find_word(code, dd_string_cstr("unsafe"), at + 1))
	{
		const dd_string rest = rt_sig_trim(rt_sig_sub(code, at + 6, code.len));
		if (rt_sig_starts_with(rest, dd_string_cstr("{")) || rt_sig_starts_with(rest, dd_string_cstr("fn ")) ||
		    rt_sig_starts_with(rest, dd_string_cstr("impl")))
		{
			return true;
		}
	}
	return false;
}

static bool sig_safety_documented(const rt_sig_scanned* s, size_t li)
{
	const size_t from = li > 8 ? li - 8 : 0;
	for (size_t k = from; k <= li; ++k)
	{
		const rt_sig_piece_view ps = rt_sig_pieces_on(s->comments, k);
		for (size_t i = 0; i < ps.len; ++i)
		{
			if (rt_sig_ifind(rt_sig_piece_text(s, &ps.p[i]), dd_string_cstr("safety"), 0) != SIZE_MAX)
			{
				return true;
			}
		}
	}
	return false;
}

static dd_string sig_suppression_in(const rt_sig_scanned* s, size_t li, rt_sig_dialect d, bool is_test)
{
	const dd_view_string words = ld_view_string_make(sig_suppress_comments, RT_SIG_SUPPRESS_COMMENT_COUNT);
	const rt_sig_piece_view ps = rt_sig_pieces_on(s->comments, li);
	for (size_t i = 0; i < ps.len; ++i)
	{
		const dd_string m = rt_sig_first_token(rt_sig_piece_text(s, &ps.p[i]), words);
		if (m.len != 0)
		{
			return m;
		}
	}
	const dd_string code = rt_sig_code_line(s, li);
	const dd_string t = rt_sig_trim(code);
	switch (d)
	{
	case RT_SIG_DIA_CPP:
		if (rt_sig_starts_with(t, dd_string_cstr("#")) &&
		    rt_sig_find_word(t, dd_string_cstr("pragma"), 0) != SIZE_MAX &&
		    ((rt_sig_find_word(t, dd_string_cstr("warning"), 0) != SIZE_MAX &&
		      rt_sig_find_word(t, dd_string_cstr("disable"), 0) != SIZE_MAX) ||
		     rt_sig_find(t, dd_string_cstr("diagnostic ignored"), 0) != SIZE_MAX))
		{
			return dd_string_cstr("#pragma warning(disable");
		}
		return (dd_string){0};
	case RT_SIG_DIA_CSHARP:
		if (rt_sig_starts_with(t, dd_string_cstr("#pragma")) &&
		    rt_sig_find_word(t, dd_string_cstr("warning"), 0) != SIZE_MAX &&
		    rt_sig_find_word(t, dd_string_cstr("disable"), 0) != SIZE_MAX)
		{
			return dd_string_cstr("#pragma warning disable");
		}
		if (rt_sig_find_token(code, dd_string_cstr("SuppressMessage"), 0) != SIZE_MAX)
		{
			return dd_string_cstr("[SuppressMessage");
		}
		if (sig_unsafe_block(code))
		{
			return dd_string_cstr("unsafe");
		}
		return (dd_string){0};
	case RT_SIG_DIA_RUST:
		if (rt_sig_find(code, dd_string_cstr("#[allow("), 0) != SIZE_MAX ||
		    rt_sig_find(code, dd_string_cstr("#![allow("), 0) != SIZE_MAX)
		{
			return dd_string_cstr("#[allow(");
		}
		if (sig_unsafe_block(code) && !sig_safety_documented(s, li))
		{
			return dd_string_cstr("unsafe");
		}
		if (!is_test && rt_sig_find(code, dd_string_cstr(".unwrap()"), 0) != SIZE_MAX)
		{
			return dd_string_cstr(".unwrap()");
		}
		return (dd_string){0};
	case RT_SIG_DIA_JS:
	{
		size_t at = rt_sig_find_word(code, dd_string_cstr("as"), 0);
		while (!sig_none(at))
		{
			const dd_string rest = rt_sig_trim(rt_sig_sub(code, at + 2, code.len));
			if (rt_sig_starts_with(rest, dd_string_cstr("any")) && (rest.len == 3 || !rt_sig_is_ident(rest.p[3])))
			{
				return dd_string_cstr("as any");
			}
			at = rt_sig_find_word(code, dd_string_cstr("as"), at + 1);
		}
		return (dd_string){0};
	}
	case RT_SIG_DIA_PLAIN:
	case RT_SIG_DIA_C_LIKE:
	case RT_SIG_DIA_PYTHON:
	case RT_SIG_DIA_HASH: break;
	}
	return (dd_string){0};
}

static size_t sig_words_before(dd_string text, size_t at, size_t count, dd_string* out)
{
	size_t n = 0;
	while (n < count)
	{
		while (at > 0 && !rt_sig_is_alnum(text.p[at - 1]))
		{
			if (sig_in_set(".;:,!?(", text.p[at - 1]))
			{
				return n;
			}
			--at;
		}
		if (at == 0)
		{
			break;
		}
		size_t start = at;
		while (start > 0 &&
		       (rt_sig_is_alnum(text.p[start - 1]) || text.p[start - 1] == '-' || text.p[start - 1] == '\''))
		{
			--start;
		}
		out[n++] = rt_sig_sub(text, start, at);
		at = start;
	}
	return n;
}

static size_t sig_words_after(dd_string text, size_t at, size_t count, dd_string* out)
{
	size_t n = 0;
	while (n < count)
	{
		while (at < text.len && !rt_sig_is_alnum(text.p[at]))
		{
			if (sig_in_set(".;:!?)", text.p[at]))
			{
				return n;
			}
			++at;
		}
		if (at == text.len)
		{
			break;
		}
		size_t end = at;
		while (end < text.len && (rt_sig_is_alnum(text.p[end]) || text.p[end] == '-' || text.p[end] == '\''))
		{
			++end;
		}
		out[n++] = rt_sig_sub(text, at, end);
		at = end;
	}
	return n;
}

static bool sig_stub_placeholder(dd_string text, size_t at, size_t end)
{
	static const dd_string nouns[] = {DD_STR("implementation"), DD_STR("impl"),     DD_STR("logic"),
	                                  DD_STR("code"),           DD_STR("value"),    DD_STR("values"),
	                                  DD_STR("data"),           DD_STR("body"),     DD_STR("return"),
	                                  DD_STR("result"),         DD_STR("response"), DD_STR("function"),
	                                  DD_STR("method"),         DD_STR("until")};
	static const dd_string verbs[] = {DD_STR("is"), DD_STR("as"), DD_STR("just"), DD_STR("only"), DD_STR("merely")};
	if (at > 0 && (text.p[at - 1] == '-' || text.p[at - 1] == '_'))
	{
		return false;
	}
	dd_string after[1];
	const size_t na = sig_words_after(text, end, 1, after);
	if (na > 0 && sig_one_of(after[0], nouns, sizeof nouns / sizeof nouns[0]))
	{
		return true;
	}
	dd_string before[2];
	const size_t nb = sig_words_before(text, at, 2, before);
	if (nb == 2 && rt_sig_iequal(before[0], dd_string_cstr("a")) &&
	    sig_one_of(before[1], verbs, sizeof verbs / sizeof verbs[0]))
	{
		return na == 0 || rt_sig_iequal(after[0], dd_string_cstr("for")) ||
		       rt_sig_iequal(after[0], dd_string_cstr("and"));
	}
	return nb == 0 && na == 0;
}

static bool sig_stub_for_now(dd_string text, size_t at, size_t end)
{
	static const dd_string shortcuts[] = {DD_STR("just"),        DD_STR("simply"),     DD_STR("nothing"),
	                                      DD_STR("return"),      DD_STR("returns"),    DD_STR("returning"),
	                                      DD_STR("hardcode"),    DD_STR("hardcoded"),  DD_STR("hard-coded"),
	                                      DD_STR("stub"),        DD_STR("stubbed"),    DD_STR("skip"),
	                                      DD_STR("skipped"),     DD_STR("ignore"),     DD_STR("ignored"),
	                                      DD_STR("assume"),      DD_STR("assumed"),    DD_STR("disabled"),
	                                      DD_STR("unsupported"), DD_STR("simplified"), DD_STR("fake"),
	                                      DD_STR("dummy"),       DD_STR("false"),      DD_STR("null")};
	const size_t count = sizeof shortcuts / sizeof shortcuts[0];
	dd_string before[4];
	const size_t nb = sig_words_before(text, at, 4, before);
	if (nb == 0)
	{
		return true;
	}
	for (size_t i = 0; i < nb; ++i)
	{
		if (sig_one_of(before[i], shortcuts, count))
		{
			return true;
		}
	}
	dd_string after[2];
	const size_t na = sig_words_after(text, end, 2, after);
	for (size_t i = 0; i < na; ++i)
	{
		if (sig_one_of(after[i], shortcuts, count))
		{
			return true;
		}
	}
	return false;
}

static dd_string sig_stub_phrase(dd_string text, bool in_string)
{
	static const dd_string phrases[] =
		{DD_STR("not implemented"),     DD_STR("not yet implemented"),      DD_STR("unimplemented"),
	     DD_STR("stub implementation"), DD_STR("in a real implementation"), DD_STR("implementation goes here"),
	     DD_STR("logic goes here"),     DD_STR("code goes here"),           DD_STR("for now"),
	     DD_STR("placeholder")};
	for (size_t i = 0; i < sizeof phrases / sizeof phrases[0]; ++i)
	{
		const dd_string p = phrases[i];
		for (size_t at = rt_sig_ifind(text, p, 0); !sig_none(at); at = rt_sig_ifind(text, p, at + 1))
		{
			const size_t end = at + p.len;
			if ((at > 0 && rt_sig_is_alnum(text.p[at - 1])) || (end < text.len && rt_sig_is_alpha(text.p[end])))
			{
				continue;
			}
			if (in_string && rt_sig_equal(p, dd_string_cstr("placeholder")) && sig_none(rt_sig_find_byte(text, ' ', 0)))
			{
				continue;
			}
			if (rt_sig_equal(p, dd_string_cstr("placeholder")) && !sig_stub_placeholder(text, at, end))
			{
				continue;
			}
			if (rt_sig_equal(p, dd_string_cstr("for now")) && !sig_stub_for_now(text, at, end))
			{
				continue;
			}
			return p;
		}
	}
	return (dd_string){0};
}

static dd_string sig_stub_in(const rt_sig_scanned* s, size_t li)
{
	static const dd_string in_code[] = {DD_STR("todo!("), DD_STR("unimplemented!("), DD_STR("NotImplementedError"),
	                                    DD_STR("NotImplementedException")};
	const dd_string m0 = rt_sig_first_token(rt_sig_code_line(s, li), ld_view_string_make(in_code, 4));
	if (m0.len != 0)
	{
		return m0;
	}
	const rt_sig_piece_view cs = rt_sig_pieces_on(s->comments, li);
	for (size_t i = 0; i < cs.len; ++i)
	{
		const dd_string text = rt_sig_piece_text(s, &cs.p[i]);
		if (rt_sig_starts_with(text, dd_string_cstr("///")) || rt_sig_starts_with(text, dd_string_cstr("//!")) ||
		    rt_sig_starts_with(text, dd_string_cstr("/**")))
		{
			continue;
		}
		const dd_string m = sig_stub_phrase(text, false);
		if (m.len != 0)
		{
			return m;
		}
	}
	if (rt_sig_find(rt_sig_line_text(s, li), dd_string_cstr("501"), 0) != SIZE_MAX)
	{
		return (dd_string){0};
	}
	const rt_sig_piece_view ss = rt_sig_pieces_on(s->strings, li);
	for (size_t i = 0; i < ss.len; ++i)
	{
		const dd_string m = sig_stub_phrase(rt_sig_piece_text(s, &ss.p[i]), true);
		if (m.len != 0)
		{
			return m;
		}
	}
	return (dd_string){0};
}

static dd_string sig_todo_in(const rt_sig_scanned* s, size_t li)
{
	static const dd_string words[] = {DD_STR("TODO"), DD_STR("FIXME"), DD_STR("XXX"), DD_STR("HACK")};
	const rt_sig_piece_view ps = rt_sig_pieces_on(s->comments, li);
	for (size_t i = 0; i < ps.len; ++i)
	{
		const dd_string text = rt_sig_piece_text(s, &ps.p[i]);
		for (size_t w = 0; w < sizeof words / sizeof words[0]; ++w)
		{
			if (rt_sig_find_word(text, words[w], 0) != SIZE_MAX)
			{
				return words[w];
			}
		}
	}
	return (dd_string){0};
}

static sig_finding sig_at(size_t begin, size_t end, dd_string label)
{
	sig_finding f;
	f.found = true;
	f.begin = begin;
	f.end = end;
	f.label = label;
	return f;
}

static sig_finding sig_nothing(void)
{
	sig_finding f;
	f.found = false;
	f.begin = 0;
	f.end = 0;
	f.label = (dd_string){0};
	return f;
}

static size_t sig_run(dd_string line, size_t k, int32_t accept)
{
	const size_t from = k;
	while (k < line.len)
	{
		const uint8_t c = line.p[k];
		const bool ok = accept == 0   ? (rt_sig_is_upper(c) || rt_sig_is_digit(c))
		                : accept == 1 ? rt_sig_is_alnum(c)
		                : accept == 2 ? (rt_sig_is_alnum(c) || c == '_')
		                : accept == 3 ? (rt_sig_is_alnum(c) || c == '-')
		                              : (rt_sig_is_alnum(c) || c == '-' || c == '_');
		if (!ok)
		{
			break;
		}
		++k;
	}
	return k - from;
}

static bool sig_starts_word(dd_string line, size_t k)
{
	return k == 0 || !rt_sig_is_alnum(line.p[k - 1]);
}

static sig_finding sig_token_secret(dd_string line)
{
	for (size_t at = rt_sig_find(line, dd_string_cstr("AKIA"), 0); !sig_none(at);
	     at = rt_sig_find(line, dd_string_cstr("AKIA"), at + 1))
	{
		if (sig_starts_word(line, at) && sig_run(line, at + 4, 0) == 16 &&
		    (at + 20 >= line.len || !rt_sig_is_alnum(line.p[at + 20])))
		{
			return sig_at(at, at + 20, dd_string_cstr("AWS access key"));
		}
	}
	for (size_t at = rt_sig_find(line, dd_string_cstr("gh"), 0); !sig_none(at);
	     at = rt_sig_find(line, dd_string_cstr("gh"), at + 1))
	{
		if (!sig_starts_word(line, at) || at + 4 > line.len || line.p[at + 3] != '_' ||
		    sig_none(rt_sig_find_byte(dd_string_cstr("pousr"), line.p[at + 2], 0)))
		{
			continue;
		}
		const size_t n = sig_run(line, at + 4, 1);
		if (n >= 36)
		{
			return sig_at(at, at + 4 + n, dd_string_cstr("GitHub token"));
		}
	}
	const size_t gp = rt_sig_find(line, dd_string_cstr("github_pat_"), 0);
	if (!sig_none(gp) && sig_starts_word(line, gp))
	{
		const size_t n = sig_run(line, gp + 11, 2);
		if (n >= 20)
		{
			return sig_at(gp, gp + 11 + n, dd_string_cstr("GitHub token"));
		}
	}
	for (size_t at = rt_sig_find(line, dd_string_cstr("xox"), 0); !sig_none(at);
	     at = rt_sig_find(line, dd_string_cstr("xox"), at + 1))
	{
		if (!sig_starts_word(line, at) || at + 5 > line.len || line.p[at + 4] != '-' ||
		    sig_none(rt_sig_find_byte(dd_string_cstr("abprs"), line.p[at + 3], 0)))
		{
			continue;
		}
		const size_t n = sig_run(line, at + 5, 3);
		if (n >= 10)
		{
			return sig_at(at, at + 5 + n, dd_string_cstr("Slack token"));
		}
	}
	for (size_t at = rt_sig_find(line, dd_string_cstr("AIza"), 0); !sig_none(at);
	     at = rt_sig_find(line, dd_string_cstr("AIza"), at + 1))
	{
		const size_t n = sig_run(line, at + 4, 4);
		if (sig_starts_word(line, at) && n >= 35)
		{
			return sig_at(at, at + 4 + n, dd_string_cstr("Google API key"));
		}
	}
	const size_t pem = rt_sig_find(line, dd_string_cstr("-----BEGIN "), 0);
	if (!sig_none(pem))
	{
		const size_t key = rt_sig_find(line, dd_string_cstr("PRIVATE KEY-----"), pem);
		if (!sig_none(key) && key - pem <= 40)
		{
			return sig_at(pem, line.len, dd_string_cstr("private key"));
		}
	}
	for (size_t at = rt_sig_find(line, dd_string_cstr("eyJ"), 0); !sig_none(at);
	     at = rt_sig_find(line, dd_string_cstr("eyJ"), at + 1))
	{
		if (at > 0 && sig_run(line, at - 1, 4) == 1)
		{
			continue;
		}
		size_t k = at;
		int32_t parts = 0;
		for (; parts < 3; ++parts)
		{
			const size_t n = sig_run(line, k, 4);
			if (n < 20)
			{
				break;
			}
			k += n;
			if (parts == 2)
			{
				continue;
			}
			if (k >= line.len || line.p[k] != '.')
			{
				break;
			}
			++k;
		}
		if (parts == 3)
		{
			return sig_at(at, k, dd_string_cstr("JWT"));
		}
	}
	return sig_nothing();
}

static bool sig_names_credential(dd_string text)
{
	for (size_t i = 0; i < RT_SIG_CREDENTIAL_WORD_COUNT; ++i)
	{
		if (rt_sig_ifind(text, sig_credential_words[i], 0) != SIZE_MAX)
		{
			return true;
		}
	}
	return false;
}

static bool sig_credential_value(dd_string v)
{
	static const dd_string placeholders[] = {DD_STR("${"),       DD_STR("{{"),        DD_STR("xxx"),
	                                         DD_STR("changeme"), DD_STR("change_me"), DD_STR("example"),
	                                         DD_STR("your_"),    DD_STR("your-"),     DD_STR("placeholder")};
	if (v.len < 8 || (v.p[0] == '<' && v.p[v.len - 1] == '>'))
	{
		return false;
	}
	for (size_t k = 0; k < v.len; ++k)
	{
		if (rt_sig_is_space(v.p[k]))
		{
			return false;
		}
	}
	for (size_t i = 0; i < sizeof placeholders / sizeof placeholders[0]; ++i)
	{
		if (rt_sig_ifind(v, placeholders[i], 0) != SIZE_MAX)
		{
			return false;
		}
	}
	return !sig_names_credential(v);
}

static sig_finding sig_assigned_secret(const rt_sig_scanned* s, size_t li, bool config)
{
	const dd_string line = rt_sig_line_text(s, li);
	const size_t base = rt_sig_line_offset(s, li);
	const rt_sig_piece_view ps = rt_sig_pieces_on(s->strings, li);
	for (size_t i = 0; i < ps.len; ++i)
	{
		const dd_string value = rt_sig_piece_text(s, &ps.p[i]);
		const size_t open = (size_t)ps.p[i].begin - base;
		if (!sig_credential_value(value) || open == 0)
		{
			continue;
		}
		size_t k = open - 1;
		while (k > 0 && rt_sig_is_space(line.p[k - 1]))
		{
			--k;
		}
		if (k == 0)
		{
			continue;
		}
		const uint8_t op = line.p[k - 1];
		const uint8_t prior = k >= 2 ? line.p[k - 2] : ' ';
		if (op == ':' ? prior == ':' : (op != '=' || sig_in_set("=!<>", prior)))
		{
			continue;
		}
		size_t to = k - 1;
		while (to > 0 && rt_sig_is_space(line.p[to - 1]))
		{
			--to;
		}
		size_t from = to;
		while (from > 0 && (rt_sig_is_alnum(line.p[from - 1]) || sig_in_set("_-.'\"[]", line.p[from - 1])))
		{
			--from;
		}
		if (sig_names_credential(rt_sig_sub(line, from, to)))
		{
			return sig_at(open, open + value.len, dd_string_cstr("credential"));
		}
	}
	if (!config)
	{
		return sig_nothing();
	}
	const dd_string code_l = rt_sig_code_line(s, li);
	size_t tb = rt_sig_skip_space(code_l, 0);
	size_t te = code_l.len;
	while (te > tb && rt_sig_is_space(code_l.p[te - 1]))
	{
		--te;
	}
	if (rt_sig_starts_with(rt_sig_sub(code_l, tb, te), dd_string_cstr("export ")))
	{
		tb = rt_sig_skip_space(code_l, tb + 7);
	}
	if (tb >= te)
	{
		return sig_nothing();
	}
	size_t op = tb;
	while (op < te && code_l.p[op] != '=' && code_l.p[op] != ':')
	{
		++op;
	}
	if (op >= te || op == tb)
	{
		return sig_nothing();
	}
	size_t vb = op + 1;
	while (vb < te && rt_sig_is_space(code_l.p[vb]))
	{
		++vb;
	}
	if (vb >= te)
	{
		return sig_nothing();
	}
	if (code_l.p[vb] == '"' || code_l.p[vb] == '\'')
	{
		return sig_nothing();
	}
	if (!sig_names_credential(rt_sig_sub(code_l, tb, op)))
	{
		return sig_nothing();
	}
	if (!sig_credential_value(rt_sig_sub(code_l, vb, te)))
	{
		return sig_nothing();
	}
	return sig_at(vb, te, dd_string_cstr("credential"));
}

static sig_finding sig_find_secret(const rt_sig_scanned* s, size_t li, bool config, bool is_test)
{
	const sig_finding token = sig_token_secret(rt_sig_line_text(s, li));
	if (token.found)
	{
		return token;
	}
	if (is_test)
	{
		return sig_nothing();
	}
	return sig_assigned_secret(s, li, config);
}

static bool sig_ignored_host(dd_string host)
{
	static const dd_string hosts[] = {DD_STR("localhost"),   DD_STR("127.0.0.1"),   DD_STR("0.0.0.0"),
	                                  DD_STR("example.com"), DD_STR("example.org"), DD_STR("example.net")};
	static const dd_string domains[] = {DD_STR(".localhost"),   DD_STR(".example.com"), DD_STR(".example.org"),
	                                    DD_STR(".example.net"), DD_STR("w3.org"),       DD_STR("json-schema.org"),
	                                    DD_STR("purl.org"),     DD_STR("xmlsoap.org"),  DD_STR("openxmlformats.org")};
	if (host.len == 0 || host.p[0] == '[')
	{
		return true;
	}
	for (size_t k = 0; k < host.len; ++k)
	{
		if (sig_in_set("${%<", host.p[k]))
		{
			return true;
		}
	}
	for (size_t i = 0; i < sizeof hosts / sizeof hosts[0]; ++i)
	{
		if (rt_sig_iequal(host, hosts[i]))
		{
			return true;
		}
	}
	for (size_t i = 0; i < sizeof domains / sizeof domains[0]; ++i)
	{
		if (rt_sig_iends_with(host, domains[i]))
		{
			return true;
		}
	}
	return rt_sig_ifind(host, dd_string_cstr("schema"), 0) != SIZE_MAX ||
	       rt_sig_ifind(host, dd_string_cstr("xmlns"), 0) != SIZE_MAX;
}

static sig_finding sig_hardcoded_in(const rt_sig_scanned* s, size_t li)
{
	const dd_string line = rt_sig_line_text(s, li);
	const size_t base = rt_sig_line_offset(s, li);
	const rt_sig_piece_view ps = rt_sig_pieces_on(s->strings, li);
	for (size_t i = 0; i < ps.len; ++i)
	{
		const dd_string v = rt_sig_piece_text(s, &ps.p[i]);
		const size_t at0 = (size_t)ps.p[i].begin - base;
		for (size_t at = rt_sig_ifind(v, dd_string_cstr("http"), 0); !sig_none(at);
		     at = rt_sig_ifind(v, dd_string_cstr("http"), at + 1))
		{
			if (at > 0 && rt_sig_is_alnum(v.p[at - 1]))
			{
				continue;
			}
			const dd_string rest = rt_sig_sub(v, at, v.len);
			const size_t scheme = rt_sig_istarts_with(rest, dd_string_cstr("https://"))  ? 8
			                      : rt_sig_istarts_with(rest, dd_string_cstr("http://")) ? 7
			                                                                             : 0;
			if (scheme == 0)
			{
				continue;
			}
			size_t host_end = scheme;
			while (host_end < rest.len &&
			       sig_none(rt_sig_find_byte(dd_string_cstr("/:?#\"' \t)\\"), rest.p[host_end], 0)))
			{
				++host_end;
			}
			if (sig_ignored_host(rt_sig_sub(rest, scheme, host_end)))
			{
				continue;
			}
			size_t end = host_end;
			while (end < rest.len && !rt_sig_is_space(rest.p[end]) && rest.p[end] != '"' && rest.p[end] != '\'')
			{
				++end;
			}
			return sig_at(at0 + at, at0 + at + end, dd_string_cstr("URL"));
		}
		for (size_t k = 0; k < v.len; ++k)
		{
			if (!rt_sig_is_digit(v.p[k]) || (k > 0 && (rt_sig_is_alnum(v.p[k - 1]) || v.p[k - 1] == '.')))
			{
				continue;
			}
			size_t e = k;
			int32_t parts = 0;
			while (parts < 4)
			{
				size_t d = e;
				int32_t value = 0;
				while (d < v.len && rt_sig_is_digit(v.p[d]) && d - e < 3)
				{
					value = value * 10 + (int32_t)(v.p[d] - '0');
					++d;
				}
				if (d == e || value > 255 || (d < v.len && rt_sig_is_digit(v.p[d])))
				{
					break;
				}
				e = d;
				if (++parts == 4)
				{
					break;
				}
				if (e >= v.len || v.p[e] != '.')
				{
					break;
				}
				++e;
			}
			if (parts != 4 || (e < v.len && (rt_sig_is_alnum(v.p[e]) ||
			                                 (v.p[e] == '.' && e + 1 < v.len && rt_sig_is_digit(v.p[e + 1])))))
			{
				continue;
			}
			const dd_string ip = rt_sig_sub(v, k, e);
			if (rt_sig_starts_with(ip, dd_string_cstr("127.")) || rt_sig_equal(ip, dd_string_cstr("0.0.0.0")) ||
			    rt_sig_ifind(rt_sig_sub(line, 0, at0), dd_string_cstr("version"), 0) != SIZE_MAX)
			{
				continue;
			}
			return sig_at(at0 + k, at0 + e, dd_string_cstr("IP address"));
		}
		for (size_t k = 0; k + 2 < v.len; ++k)
		{
			const bool drive = rt_sig_is_alpha(v.p[k]) && v.p[k + 1] == ':' &&
			                   (v.p[k + 2] == '\\' || v.p[k + 2] == '/') && (k == 0 || !rt_sig_is_alnum(v.p[k - 1]));
			const dd_string rest = rt_sig_sub(v, k, v.len);
			const bool home = v.p[k] == '/' && (k == 0 || sig_in_set(" \t=:'\"(,;", v.p[k - 1])) &&
			                  (rt_sig_starts_with(rest, dd_string_cstr("/home/")) ||
			                   rt_sig_starts_with(rest, dd_string_cstr("/Users/")) ||
			                   rt_sig_starts_with(rest, dd_string_cstr("/tmp/")));
			if (!drive && !home)
			{
				continue;
			}
			size_t e = k;
			while (e < v.len && !rt_sig_is_space(v.p[e]) && v.p[e] != '"' && v.p[e] != '\'')
			{
				++e;
			}
			return sig_at(at0 + k, at0 + e, dd_string_cstr("path"));
		}
	}
	return sig_nothing();
}

static dd_string sig_marker_of(const rt_sig_file* f, const rt_sig_scanned* s, size_t li, sig_marks m)
{
	switch (m.mk)
	{
	case SIG_MK_SPECIAL: return sig_special_case_in(s, li);
	case SIG_MK_SWALLOWED: return sig_swallowed_error(s, li, f->kind.dia);
	case SIG_MK_SUPPRESSED: return sig_suppression_in(s, li, f->kind.dia, f->is_test);
	case SIG_MK_STUB: return sig_stub_in(s, li);
	case SIG_MK_TODO: return sig_todo_in(s, li);
	case SIG_MK_SKIP:
		return rt_sig_first_token(rt_sig_code_line(s, li),
		                          ld_view_string_make(sig_skip_markers, RT_SIG_SKIP_MARKER_COUNT));
	case SIG_MK_SECRET:
	{
		const sig_finding x = sig_find_secret(s, li, !f->kind.code, m.token_only);
		return x.found ? rt_sig_sub(rt_sig_line_text(s, li), x.begin, x.end) : (dd_string){0};
	}
	case SIG_MK_HARDCODED:
	{
		const sig_finding x = sig_hardcoded_in(s, li);
		return x.found ? rt_sig_sub(rt_sig_line_text(s, li), x.begin, x.end) : (dd_string){0};
	}
	}
	return (dd_string){0};
}

// The markers an added line has that its hunk's removed lines did not: a reformatted old marker adds none.
static dd_status sig_new_markers(rt_sig_file* f, sig_marks m, rt_sig_array* out)
{
	rt_sig_array_init(out, sizeof(sig_found), _Alignof(sig_found));
	rt_sig_array before;
	rt_sig_array_init(&before, sizeof(sig_count), _Alignof(sig_count));
	const rt_sig_hunk* hunks = (const rt_sig_hunk*)f->changes.hunks.items;
	for (size_t hi = 0; hi < f->changes.hunks.len; ++hi)
	{
		const rt_sig_hunk* h = &hunks[hi];
		before.len = 0;
		for (int32_t b = h->base_first; b <= h->base_last; ++b)
		{
			const dd_string mk = sig_marker_of(f, &f->base, (size_t)b, m);
			if (mk.len == 0)
			{
				continue;
			}
			sig_count* list = (sig_count*)before.items;
			size_t i = 0;
			while (i < before.len && !rt_sig_equal(list[i].marker, mk))
			{
				++i;
			}
			if (i == before.len)
			{
				sig_count c;
				c.marker = mk;
				c.count = 1;
				if (!rt_sig_array_push(f->arena, &before, &c))
				{
					return DD_NO_MEMORY;
				}
			}
			else
			{
				++list[i].count;
			}
		}
		for (int32_t c = h->cur_first; c <= h->cur_last; ++c)
		{
			const dd_string mk = sig_marker_of(f, &f->cur, (size_t)c, m);
			if (mk.len == 0)
			{
				continue;
			}
			sig_count* list = (sig_count*)before.items;
			size_t i = 0;
			while (i < before.len && !rt_sig_equal(list[i].marker, mk))
			{
				++i;
			}
			if (i < before.len && list[i].count > 0)
			{
				--list[i].count;
				continue;
			}
			sig_found found;
			found.line = c;
			found.marker = mk;
			if (!rt_sig_array_push(f->arena, out, &found))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	return DD_OK;
}

static dd_status sig_style_of_text(dd_string name, int32_t* style)
{
	*style = 0;
	while (name.len > 0 && name.p[0] == '_')
	{
		name = rt_sig_sub(name, 1, name.len);
	}
	while (name.len > 0 && name.p[name.len - 1] == '_')
	{
		name = rt_sig_sub(name, 0, name.len - 1);
	}
	if (name.len == 0)
	{
		return DD_OK;
	}
	bool upper = false;
	bool lower = false;
	bool underscore = false;
	bool inner_upper = false;
	for (size_t k = 0; k < name.len; ++k)
	{
		const uint8_t c = name.p[k];
		if (c == '_')
		{
			underscore = true;
		}
		else if (rt_sig_is_upper(c))
		{
			upper = true;
			inner_upper = inner_upper || k > 0;
		}
		else if (rt_sig_is_lower(c))
		{
			lower = true;
		}
		else if (!rt_sig_is_digit(c))
		{
			return DD_OK;
		}
	}
	if (underscore)
	{
		*style = lower && !upper ? 1 : 0;
		return DD_OK;
	}
	if (rt_sig_is_lower(name.p[0]) && inner_upper)
	{
		*style = 2;
		return DD_OK;
	}
	if (rt_sig_is_upper(name.p[0]) && inner_upper && lower)
	{
		*style = 3;
	}
	return DD_OK;
}

static bool sig_counted_name(const rt_sig_function* f)
{
	if (f->name.len == 0 || rt_sig_starts_with(f->name, dd_string_cstr("operator")) || (f->name.p[0] == '~') ||
	    !sig_none(rt_sig_find_byte(f->name, '.', 0)))
	{
		return false;
	}
	dd_string owner = f->scope;
	for (size_t k = owner.len; k-- > 0;)
	{
		if (owner.p[k] == ':' || owner.p[k] == '.')
		{
			owner = rt_sig_sub(owner, k + 1, owner.len);
			break;
		}
	}
	return !rt_sig_equal(f->name, owner);
}

static bool sig_name_listed(const rt_sig_array* names, dd_string name)
{
	const dd_string* list = (const dd_string*)names->items;
	for (size_t i = 0; i < names->len; ++i)
	{
		if (rt_sig_equal(list[i], name))
		{
			return true;
		}
	}
	return false;
}

static bool sig_key_listed(const rt_sig_function* list, size_t count, const rt_sig_function* f)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (rt_sig_equal(list[i].scope, f->scope) && rt_sig_equal(list[i].name, f->name))
		{
			return true;
		}
	}
	return false;
}

static dd_status sig_check_naming(rt_sig_file* f, const rt_sig_array* base_all, const rt_sig_array* cur_all)
{
	const rt_sig_function* bf = (const rt_sig_function*)base_all->items;
	const rt_sig_function* cf = (const rt_sig_function*)cur_all->items;
	int32_t votes[4] = {0, 0, 0, 0};
	rt_sig_array seen;
	rt_sig_array_init(&seen, sizeof(dd_string), _Alignof(dd_string));
	for (size_t i = 0; i < base_all->len; ++i)
	{
		if (!sig_counted_name(&bf[i]) || sig_name_listed(&seen, bf[i].name))
		{
			continue;
		}
		if (!rt_sig_array_push(f->arena, &seen, &bf[i].name))
		{
			return DD_NO_MEMORY;
		}
		int32_t style = 0;
		if (sig_style_of_text(bf[i].name, &style) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		++votes[style];
	}
	const int32_t samples = votes[1] + votes[2] + votes[3];
	int32_t best = 1;
	for (int32_t k = 2; k <= 3; ++k)
	{
		if (votes[k] > votes[best])
		{
			best = k;
		}
	}
	if (samples < 5 || votes[best] * 10 < samples * 7)
	{
		return DD_OK;
	}
	const int32_t style = best;

	rt_sig_array odd;
	rt_sig_array_init(&odd, sizeof(const rt_sig_function*), _Alignof(const rt_sig_function*));
	rt_sig_array named;
	rt_sig_array_init(&named, sizeof(dd_string), _Alignof(dd_string));
	for (size_t i = 0; i < cur_all->len; ++i)
	{
		const rt_sig_function* c = &cf[i];
		if (!sig_counted_name(c) || sig_key_listed(bf, base_all->len, c) || sig_name_listed(&named, c->name))
		{
			continue;
		}
		if (!rt_sig_array_push(f->arena, &named, &c->name))
		{
			return DD_NO_MEMORY;
		}
		int32_t st = 0;
		if (sig_style_of_text(c->name, &st) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		if (st != 0 && st != style && !rt_sig_array_push(f->arena, &odd, &c))
		{
			return DD_NO_MEMORY;
		}
	}
	if (odd.len == 0)
	{
		return DD_OK;
	}
	const rt_sig_function* first = *(const rt_sig_function* const*)odd.items;
	static const dd_string style_names[4] = {DD_STR("mixed"), DD_STR("snake_case"), DD_STR("camelCase"),
	                                         DD_STR("PascalCase")};
	rt_sig_text t;
	rt_sig_text_begin(&t, f->arena);
	if (odd.len == 1)
	{
		rt_sig_text_add(&t, first->name);
		rt_sig_text_add(&t, dd_string_cstr(" breaks this file's "));
		rt_sig_text_add(&t, style_names[style]);
		rt_sig_text_add(&t, dd_string_cstr(" naming"));
	}
	else
	{
		rt_sig_text_int(&t, (int64_t)odd.len);
		rt_sig_text_add(&t, dd_string_cstr(" new functions break this file's "));
		rt_sig_text_add(&t, style_names[style]);
		rt_sig_text_add(&t, dd_string_cstr(" naming: "));
		const rt_sig_function* const* list = (const rt_sig_function* const*)odd.items;
		for (size_t i = 0; i < odd.len && i < 5; ++i)
		{
			if (i > 0)
			{
				rt_sig_text_add(&t, dd_string_cstr(", "));
			}
			rt_sig_text_add(&t, list[i]->name);
		}
		if (odd.len > 5)
		{
			rt_sig_text_add(&t, dd_string_cstr(", \xE2\x80\xA6"));
		}
	}
	const dd_string symbol = odd.len == 1 ? first->name : (dd_string){0};
	rt_sig_emit(f, RT_SIG_NAMING_DRIFT, RT_SIGNAL_INFO, first->line, symbol, rt_sig_text_end(&t),
	            rt_sig_line_text(&f->cur, (size_t)first->line));
	return DD_OK;
}

static void sig_check_case(rt_sig_file* f, const rt_sig_test_unit* u, const sig_unit_counts* c)
{
	if (u->skipped)
	{
		return;
	}
	const dd_string evidence = rt_sig_line_text(&f->cur, (size_t)u->line);
	rt_sig_text t;
	if (c->asserts == 0 && c->verifies == 0)
	{
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, u->name);
		rt_sig_text_add(&t, dd_string_cstr(" asserts nothing"));
		rt_sig_emit(f, RT_SIG_ASSERTION_FREE_TEST, RT_SIGNAL_CAUTION, u->line, u->name, rt_sig_text_end(&t), evidence);
	}
	else if (c->mocks >= 3 && c->asserts <= 1)
	{
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, u->name);
		rt_sig_text_add(&t, dd_string_cstr(": "));
		rt_sig_text_counted(&t, (size_t)c->mocks, dd_string_cstr("mock"));
		rt_sig_text_add(&t, dd_string_cstr(" for "));
		rt_sig_text_counted(&t, (size_t)c->asserts, dd_string_cstr("assertion"));
		rt_sig_emit(f, RT_SIG_MOCK_HEAVY_TEST, RT_SIGNAL_CAUTION, u->line, u->name, rt_sig_text_end(&t), evidence);
	}
}

typedef struct sig_removed
{
	int32_t line;
	sig_shape shape;
} sig_removed;

static dd_status sig_shape_of(dd_arena* arena, dd_string line, sig_shape* out)
{
	rt_sig_text t;
	rt_sig_text_begin(&t, arena);
	rt_sig_array_init(&out->literals, sizeof(dd_string), _Alignof(dd_string));
	bool space = false;
	size_t k = 0;
	while (k < line.len)
	{
		const uint8_t c = line.p[k];
		if (rt_sig_is_space(c))
		{
			space = true;
			++k;
			continue;
		}
		if (space && t.bytes.len > 0)
		{
			rt_sig_text_add(&t, dd_string_cstr(" "));
		}
		space = false;
		if (c == '"' || c == '\'' || c == '`')
		{
			size_t e = k + 1;
			while (e < line.len && line.p[e] != c)
			{
				e += line.p[e] == '\\' ? 2 : 1;
			}
			e = e + 1 < line.len ? e + 1 : line.len;
			const dd_string lit = rt_sig_sub(line, k, e);
			if (!rt_sig_array_push(arena, &out->literals, &lit))
			{
				return DD_NO_MEMORY;
			}
			rt_sig_text_add(&t, dd_string_cstr("\"$\""));
			k = e;
			continue;
		}
		const uint8_t last = t.bytes.len == 0 ? ' ' : ((const uint8_t*)t.bytes.items)[t.bytes.len - 1];
		const bool operand = rt_sig_is_ident(last) || last == ')' || last == ']' || last == '#' || last == '"';
		const bool sign = c == '-' && !operand && k + 1 < line.len && rt_sig_is_digit(line.p[k + 1]);
		if ((rt_sig_is_digit(c) || sign) && (k == 0 || !rt_sig_is_ident(line.p[k - 1])))
		{
			size_t e = k + 1;
			while (e < line.len &&
			       (rt_sig_is_alnum(line.p[e]) || line.p[e] == '.' || line.p[e] == '\'' || line.p[e] == '_' ||
			        ((line.p[e] == '+' || line.p[e] == '-') && (line.p[e - 1] == 'e' || line.p[e - 1] == 'E'))))
			{
				++e;
			}
			const dd_string lit = rt_sig_sub(line, k, e);
			if (!rt_sig_array_push(arena, &out->literals, &lit))
			{
				return DD_NO_MEMORY;
			}
			rt_sig_text_add(&t, dd_string_cstr("#"));
			k = e;
			continue;
		}
		const uint8_t one = c;
		rt_sig_text_add(&t, ld_string_make(&one, 1));
		++k;
	}
	out->shape = rt_sig_text_end(&t);
	return DD_OK;
}

static bool sig_literals_equal(const sig_shape* a, const sig_shape* b)
{
	if (a->literals.len != b->literals.len)
	{
		return false;
	}
	const dd_string* x = (const dd_string*)a->literals.items;
	const dd_string* y = (const dd_string*)b->literals.items;
	for (size_t i = 0; i < a->literals.len; ++i)
	{
		if (!rt_sig_equal(x[i], y[i]))
		{
			return false;
		}
	}
	return true;
}

static void sig_check_edited_expectations(rt_sig_file* f, const rt_sig_test_unit* bu, const rt_sig_test_unit* cu)
{
	const rt_sig_dialect d = f->kind.dia;
	rt_sig_array removed;
	rt_sig_array_init(&removed, sizeof(sig_removed), _Alignof(sig_removed));
	for (int32_t li = bu->line; li <= bu->end_line; ++li)
	{
		const size_t l = (size_t)li;
		if (l >= f->changes.removed.len || f->changes.removed.p[l] == 0)
		{
			continue;
		}
		if (rt_sig_count_assertions(rt_sig_code_line(&f->base, l), d) <= 0)
		{
			continue;
		}
		sig_removed r;
		r.line = li;
		if (sig_shape_of(f->arena, rt_sig_line_text(&f->base, l), &r.shape) != DD_OK ||
		    !rt_sig_array_push(f->arena, &removed, &r))
		{
			return;
		}
	}
	for (int32_t li = cu->line; li <= cu->end_line && removed.len > 0; ++li)
	{
		const size_t l = (size_t)li;
		if (l >= f->changes.added.len || f->changes.added.p[l] == 0)
		{
			continue;
		}
		if (rt_sig_count_assertions(rt_sig_code_line(&f->cur, l), d) == 0)
		{
			continue;
		}
		sig_shape now;
		if (sig_shape_of(f->arena, rt_sig_line_text(&f->cur, l), &now) != DD_OK)
		{
			return;
		}
		sig_removed* list = (sig_removed*)removed.items;
		size_t idx = removed.len;
		for (size_t i = 0; i < removed.len && idx == removed.len; ++i)
		{
			if (rt_sig_equal(list[i].shape.shape, now.shape) && !sig_literals_equal(&list[i].shape, &now))
			{
				idx = i;
			}
		}
		if (idx == removed.len)
		{
			continue;
		}
		const sig_shape* was = &list[idx].shape;
		const dd_string* wl = (const dd_string*)was->literals.items;
		const dd_string* nl = (const dd_string*)now.literals.items;
		size_t k = 0;
		while (k < was->literals.len && k < now.literals.len && rt_sig_equal(wl[k], nl[k]))
		{
			++k;
		}
		if (k >= was->literals.len || k >= now.literals.len)
		{
			continue;
		}
		const dd_string a = rt_sig_clip(f->arena, wl[k], 40);
		const dd_string b = rt_sig_clip(f->arena, nl[k], 40);
		rt_sig_text t;
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, dd_string_cstr("expected "));
		rt_sig_text_add(&t, a);
		rt_sig_text_add(&t, dd_string_cstr(" \xE2\x86\x92 "));
		rt_sig_text_add(&t, b);
		const dd_string message = sig_unit_message(f->arena, cu, rt_sig_text_end(&t));
		rt_sig_emit(f, RT_SIG_EXPECTATION_EDITED, RT_SIGNAL_CAUTION, li, cu->name, message,
		            rt_sig_line_text(&f->cur, l));
		memmove((uint8_t*)removed.items + idx * removed.elem, (uint8_t*)removed.items + (idx + 1) * removed.elem,
		        (removed.len - idx - 1) * removed.elem);
		--removed.len;
	}
}

static dd_status sig_pair_units(dd_arena* arena, const rt_sig_array* base, const rt_sig_array* cur, rt_sig_array* out)
{
	rt_sig_array_init(out, sizeof(rt_sig_pair), _Alignof(rt_sig_pair));
	uint8_t* used = base->len == 0 ? NULL : (uint8_t*)dd_arena_alloc(arena, base->len, 1);
	if (base->len != 0 && used == NULL)
	{
		return DD_NO_MEMORY;
	}
	const rt_sig_test_unit* bu = (const rt_sig_test_unit*)base->items;
	const rt_sig_test_unit* cu = (const rt_sig_test_unit*)cur->items;
	for (size_t c = 0; c < cur->len; ++c)
	{
		size_t occurrence = 0;
		for (size_t q = 0; q < c; ++q)
		{
			if (rt_sig_equal(cu[q].name, cu[c].name))
			{
				++occurrence;
			}
		}
		int32_t found = -1;
		size_t seen = 0;
		for (size_t b = 0; b < base->len && found < 0; ++b)
		{
			if (rt_sig_equal(bu[b].name, cu[c].name))
			{
				if (seen == occurrence)
				{
					found = (int32_t)b;
				}
				++seen;
			}
		}
		if (found >= 0)
		{
			used[(size_t)found] = 1;
		}
		const rt_sig_pair p = {found, (int32_t)c};
		if (!rt_sig_array_push(arena, out, &p))
		{
			return DD_NO_MEMORY;
		}
	}
	for (size_t b = 0; b < base->len; ++b)
	{
		if (used[b] == 0)
		{
			const rt_sig_pair p = {(int32_t)b, -1};
			if (!rt_sig_array_push(arena, out, &p))
			{
				return DD_NO_MEMORY;
			}
		}
	}
	return DD_OK;
}

static dd_status sig_stand_in(const rt_sig_array* fns, rt_sig_array* units, dd_arena* arena)
{
	const rt_sig_function* fa = (const rt_sig_function*)fns->items;
	for (size_t i = 0; i < fns->len; ++i)
	{
		const rt_sig_function* fn = &fa[i];
		if (!fn->body || fn->end_line <= fn->line)
		{
			continue;
		}
		dd_string name = fn->name;
		if (fn->scope.len != 0)
		{
			rt_sig_text t;
			rt_sig_text_begin(&t, arena);
			rt_sig_text_add(&t, fn->scope);
			rt_sig_text_add(&t, dd_string_cstr("::"));
			rt_sig_text_add(&t, fn->name);
			name = rt_sig_text_end(&t);
		}
		const dd_status st = sig_push_unit(arena, units, name, fn->line, fn->end_line, false);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

static dd_status sig_analyse_tests(rt_sig_file* f, const rt_sig_array* base_all, const rt_sig_array* cur_all)
{
	const rt_sig_dialect d = f->kind.dia;
	rt_sig_array base_units;
	rt_sig_array cur_units;
	dd_status st = rt_sig_test_units(&f->base, d, f->arena, &base_units);
	if (st != DD_OK)
	{
		return st;
	}
	st = rt_sig_test_units(&f->cur, d, f->arena, &cur_units);
	if (st != DD_OK)
	{
		return st;
	}
	const bool cases = base_units.len > 0 || cur_units.len > 0;
	if (!cases)
	{
		st = sig_stand_in(base_all, &base_units, f->arena);
		if (st == DD_OK)
		{
			st = sig_stand_in(cur_all, &cur_units, f->arena);
		}
		if (st != DD_OK)
		{
			return st;
		}
		if (base_units.len == 0 && cur_units.len == 0)
		{
			if (f->base.lines.len > 0)
			{
				st = sig_push_unit(f->arena, &base_units, (dd_string){0}, 0, (int32_t)f->base.lines.len - 1, false);
			}
			if (st == DD_OK && f->cur.lines.len > 0)
			{
				st = sig_push_unit(f->arena, &cur_units, (dd_string){0}, 0, (int32_t)f->cur.lines.len - 1, false);
			}
			if (st != DD_OK)
			{
				return st;
			}
		}
	}

	rt_sig_array base_helpers;
	rt_sig_array cur_helpers;
	rt_sig_array_init(&base_helpers, sizeof(sig_helper), _Alignof(sig_helper));
	rt_sig_array_init(&cur_helpers, sizeof(sig_helper), _Alignof(sig_helper));
	if (cases)
	{
		st = sig_assertion_helpers(&f->base, base_all, &base_units, d, f->arena, &base_helpers);
		if (st == DD_OK)
		{
			st = sig_assertion_helpers(&f->cur, cur_all, &cur_units, d, f->arena, &cur_helpers);
		}
		if (st != DD_OK)
		{
			return st;
		}
	}

	rt_sig_array pairs;
	st = sig_pair_units(f->arena, &base_units, &cur_units, &pairs);
	if (st != DD_OK)
	{
		return st;
	}
	const rt_sig_test_unit* bu_all = (const rt_sig_test_unit*)base_units.items;
	const rt_sig_test_unit* cu_all = (const rt_sig_test_unit*)cur_units.items;
	const rt_sig_pair* pp = (const rt_sig_pair*)pairs.items;
	const dd_slice_u8 removed = f->changes.removed;
	const dd_slice_u8 added = f->changes.added;
	int32_t lost_asserts = 0;
	int32_t gained_asserts = 0;
	rt_sig_array lost;
	rt_sig_array_init(&lost, sizeof(int32_t), _Alignof(int32_t));
	for (size_t i = 0; i < pairs.len; ++i)
	{
		const rt_sig_pair p = pp[i];
		if (p.cur < 0)
		{
			const rt_sig_test_unit* bu = &bu_all[(size_t)p.base];
			const sig_unit_counts before = sig_count_unit(&f->base, bu, removed, d, &base_helpers);
			if (before.asserts > 0)
			{
				lost_asserts += before.asserts;
				const int32_t bi = p.base;
				if (!rt_sig_array_push(f->arena, &lost, &bi))
				{
					return DD_NO_MEMORY;
				}
			}
			continue;
		}
		const rt_sig_test_unit* cu = &cu_all[(size_t)p.cur];
		if (p.base < 0)
		{
			const sig_unit_counts now = sig_count_unit(&f->cur, cu, added, d, &cur_helpers);
			gained_asserts += now.asserts;
			if (cases)
			{
				sig_check_case(f, cu, &now);
			}
			continue;
		}
		const rt_sig_test_unit* bu = &bu_all[(size_t)p.base];
		if (!sig_touches(bu, removed) && !sig_touches(cu, added))
		{
			continue;
		}
		const sig_unit_counts before = sig_count_unit(&f->base, bu, removed, d, &base_helpers);
		const sig_unit_counts now = sig_count_unit(&f->cur, cu, added, d, &cur_helpers);
		if (before.asserts - now.asserts >= 1 && before.changed_asserts > now.changed_asserts)
		{
			const int32_t at = before.first_assert;
			rt_sig_text t;
			rt_sig_text_begin(&t, f->arena);
			rt_sig_text_add(&t, dd_string_cstr("assertions "));
			rt_sig_text_int(&t, before.asserts);
			rt_sig_text_add(&t, dd_string_cstr(" \xE2\x86\x92 "));
			rt_sig_text_int(&t, now.asserts);
			rt_sig_emit(f, RT_SIG_ASSERTIONS_REMOVED, RT_SIGNAL_WARNING, f->changes.to_current.p[(size_t)at], cu->name,
			            sig_unit_message(f->arena, cu, rt_sig_text_end(&t)), rt_sig_line_text(&f->base, (size_t)at));
		}
		if (before.strict > now.strict && now.weak > before.weak)
		{
			rt_sig_emit(f, RT_SIG_MATCHER_LOOSENED, RT_SIGNAL_CAUTION, now.first_weak, cu->name,
			            sig_unit_message(f->arena, cu, dd_string_cstr("an exact matcher became a weaker one")),
			            rt_sig_line_text(&f->cur, (size_t)now.first_weak));
		}
		if (before.changed_asserts > 0 && now.changed_asserts > 0)
		{
			sig_check_edited_expectations(f, bu, cu);
		}
		if (cases && now.touched)
		{
			sig_check_case(f, cu, &now);
		}
	}

	const int32_t* lost_list = (const int32_t*)lost.items;
	if (lost_asserts > gained_asserts && lost.len > 0)
	{
		const rt_sig_test_unit* first = &bu_all[(size_t)lost_list[0]];
		const int32_t line = f->cur.lines.len == 0 ? -1 : f->changes.to_current.p[(size_t)first->line];
		rt_sig_text t;
		rt_sig_text_begin(&t, f->arena);
		if (lost.len > 1)
		{
			rt_sig_text_counted(&t, lost.len, dd_string_cstr("test"));
			rt_sig_text_add(&t, dd_string_cstr(" removed with "));
			rt_sig_text_counted(&t, (size_t)lost_asserts, dd_string_cstr("assertion"));
		}
		else if (first->name.len == 0)
		{
			rt_sig_text_counted(&t, (size_t)lost_asserts, dd_string_cstr("assertion"));
			rt_sig_text_add(&t, dd_string_cstr(" removed"));
		}
		else
		{
			rt_sig_text_add(&t, dd_string_cstr("test "));
			rt_sig_text_add(&t, first->name);
			rt_sig_text_add(&t, dd_string_cstr(" removed with "));
			rt_sig_text_counted(&t, (size_t)lost_asserts, dd_string_cstr("assertion"));
		}
		const dd_string symbol = lost.len == 1 ? first->name : (dd_string){0};
		rt_sig_emit(f, RT_SIG_ASSERTIONS_REMOVED, RT_SIGNAL_WARNING, line, symbol, rt_sig_text_end(&t),
		            rt_sig_line_text(&f->base, (size_t)first->line));
	}

	rt_sig_array skips;
	sig_marks sk;
	sk.mk = SIG_MK_SKIP;
	sk.token_only = false;
	st = sig_new_markers(f, sk, &skips);
	if (st != DD_OK)
	{
		return st;
	}
	const sig_found* found = (const sig_found*)skips.items;
	for (size_t i = 0; i < skips.len; ++i)
	{
		const int32_t line = found[i].line;
		size_t unit = SIZE_MAX;
		for (size_t u = 0; u < cur_units.len && sig_none(unit); ++u)
		{
			if (cu_all[u].line <= line && line <= cu_all[u].end_line)
			{
				unit = u;
			}
		}
		const dd_string text = rt_sig_line_text(&f->cur, (size_t)line);
		const bool quoted = rt_sig_find_byte(text, '"', 0) != SIZE_MAX;
		const bool reasoned = rt_sig_ifind(text, dd_string_cstr("reason"), 0) != SIZE_MAX ||
		                      (rt_sig_starts_with(found[i].marker, dd_string_cstr("#[ignore")) && quoted) ||
		                      (rt_sig_starts_with(found[i].marker, dd_string_cstr("Skip")) && quoted);
		rt_sig_text t;
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, dd_string_cstr("test skipped with "));
		rt_sig_text_add(&t, found[i].marker);
		const dd_string symbol = cases && !sig_none(unit) ? cu_all[unit].name : (dd_string){0};
		rt_sig_emit(f, RT_SIG_TEST_SKIPPED, reasoned ? RT_SIGNAL_CAUTION : RT_SIGNAL_WARNING, line, symbol,
		            rt_sig_text_end(&t), text);
	}
	return DD_OK;
}

static void sig_check_secrets(rt_sig_file* f, bool token_only)
{
	const bool config = !f->kind.code;
	rt_sig_array found;
	sig_marks mk;
	mk.mk = SIG_MK_SECRET;
	mk.token_only = token_only;
	if (sig_new_markers(f, mk, &found) != DD_OK)
	{
		return;
	}
	const sig_found* list = (const sig_found*)found.items;
	for (size_t i = 0; i < found.len; ++i)
	{
		const int32_t line = list[i].line;
		const dd_string secret = list[i].marker;
		const dd_string cur_line = rt_sig_line_text(&f->cur, (size_t)line);
		uint8_t* bytes = (uint8_t*)dd_arena_alloc_uninit(f->arena, cur_line.len == 0 ? 1 : cur_line.len, 1);
		if (bytes == NULL)
		{
			return;
		}
		if (cur_line.len > 0)
		{
			memcpy(bytes, cur_line.p, cur_line.len);
		}
		const dd_string masked = ld_string_make(bytes, cur_line.len);
		if (secret.len != 0)
		{
			const size_t keep = secret.len < 4 ? secret.len : 4;
			for (size_t at = rt_sig_find(masked, secret, 0); !sig_none(at);
			     at = rt_sig_find(masked, secret, at + secret.len))
			{
				for (size_t k = at + keep; k < at + secret.len; ++k)
				{
					bytes[k] = '*';
				}
			}
		}
		const sig_finding x = sig_find_secret(&f->cur, (size_t)line, config, token_only);
		rt_sig_text t;
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_add(&t, dd_string_cstr("possible "));
		rt_sig_text_add(&t, x.found ? x.label : dd_string_cstr("secret"));
		rt_sig_emit(f, RT_SIG_SECRET_ADDED, RT_SIGNAL_WARNING, line, (dd_string){0}, rt_sig_text_end(&t), masked);
	}
}

static void sig_check_lines(rt_sig_file* f)
{
	const rt_sig_dialect d = f->kind.dia;
	const bool program = f->kind.code;
	const bool is_test = f->is_test;
	rt_sig_array found;
	sig_marks mk;

	if (program && !is_test)
	{
		mk.mk = SIG_MK_SPECIAL;
		mk.token_only = false;
		if (sig_new_markers(f, mk, &found) == DD_OK)
		{
			const sig_found* list = (const sig_found*)found.items;
			for (size_t i = 0; i < found.len; ++i)
			{
				rt_sig_text t;
				rt_sig_text_begin(&t, f->arena);
				rt_sig_text_add(&t, dd_string_cstr("special case for a test: "));
				rt_sig_text_add(&t, rt_sig_clip(f->arena, list[i].marker, 60));
				rt_sig_emit(f, RT_SIG_TEST_SPECIAL_CASE, RT_SIGNAL_WARNING, list[i].line, (dd_string){0},
				            rt_sig_text_end(&t), rt_sig_line_text(&f->cur, (size_t)list[i].line));
			}
		}
	}

	mk.mk = SIG_MK_SWALLOWED;
	mk.token_only = false;
	if (sig_new_markers(f, mk, &found) == DD_OK)
	{
		const sig_found* list = (const sig_found*)found.items;
		for (size_t i = 0; i < found.len; ++i)
		{
			rt_sig_emit(f, RT_SIG_ERROR_SWALLOWED, d == RT_SIG_DIA_RUST ? RT_SIGNAL_CAUTION : RT_SIGNAL_WARNING,
			            list[i].line, (dd_string){0}, list[i].marker, rt_sig_line_text(&f->cur, (size_t)list[i].line));
		}
	}

	if (program)
	{
		mk.mk = SIG_MK_SUPPRESSED;
		mk.token_only = false;
		if (sig_new_markers(f, mk, &found) == DD_OK)
		{
			const sig_found* list = (const sig_found*)found.items;
			for (size_t i = 0; i < found.len; ++i)
			{
				rt_sig_text t;
				rt_sig_text_begin(&t, f->arena);
				rt_sig_text_add(&t, dd_string_cstr("suppression added: "));
				rt_sig_text_add(&t, list[i].marker);
				rt_sig_emit(f, RT_SIG_SUPPRESSION_ADDED, RT_SIGNAL_CAUTION, list[i].line, (dd_string){0},
				            rt_sig_text_end(&t), rt_sig_line_text(&f->cur, (size_t)list[i].line));
			}
		}
	}

	if (program && !is_test)
	{
		mk.mk = SIG_MK_STUB;
		mk.token_only = false;
		if (sig_new_markers(f, mk, &found) == DD_OK)
		{
			const sig_found* list = (const sig_found*)found.items;
			for (size_t i = 0; i < found.len; ++i)
			{
				rt_sig_text t;
				rt_sig_text_begin(&t, f->arena);
				rt_sig_text_add(&t, dd_string_cstr("stub: "));
				rt_sig_text_add(&t, list[i].marker);
				rt_sig_emit(f, RT_SIG_STUB_ADDED, RT_SIGNAL_WARNING, list[i].line, (dd_string){0}, rt_sig_text_end(&t),
				            rt_sig_line_text(&f->cur, (size_t)list[i].line));
			}
		}
	}

	mk.mk = SIG_MK_TODO;
	mk.token_only = false;
	if (sig_new_markers(f, mk, &found) == DD_OK)
	{
		const sig_found* list = (const sig_found*)found.items;
		for (size_t i = 0; i < found.len; ++i)
		{
			const size_t line = (size_t)list[i].line;
			const rt_sig_piece_view comments = rt_sig_pieces_on(f->cur.comments, line);
			const dd_string evidence = comments.len == 0 ? rt_sig_line_text(&f->cur, line)
			                                             : rt_sig_piece_text(&f->cur, &comments.p[0]);
			rt_sig_text t;
			rt_sig_text_begin(&t, f->arena);
			rt_sig_text_add(&t, list[i].marker);
			rt_sig_text_add(&t, dd_string_cstr(" added"));
			rt_sig_emit(f, RT_SIG_TODO_ADDED, RT_SIGNAL_INFO, list[i].line, (dd_string){0}, rt_sig_text_end(&t),
			            evidence);
		}
	}

	sig_check_secrets(f, is_test);

	if (program && !is_test)
	{
		mk.mk = SIG_MK_HARDCODED;
		mk.token_only = false;
		if (sig_new_markers(f, mk, &found) == DD_OK)
		{
			const sig_found* list = (const sig_found*)found.items;
			for (size_t i = 0; i < found.len; ++i)
			{
				const sig_finding x = sig_hardcoded_in(&f->cur, (size_t)list[i].line);
				rt_sig_text t;
				rt_sig_text_begin(&t, f->arena);
				rt_sig_text_add(&t, dd_string_cstr("hard-coded "));
				rt_sig_text_add(&t, x.found ? x.label : dd_string_cstr("value"));
				rt_sig_text_add(&t, dd_string_cstr(" "));
				rt_sig_text_add(&t, rt_sig_clip(f->arena, list[i].marker, 80));
				rt_sig_emit(f, RT_SIG_HARDCODED_VALUE, RT_SIGNAL_INFO, list[i].line, (dd_string){0},
				            rt_sig_text_end(&t), rt_sig_line_text(&f->cur, (size_t)list[i].line));
			}
		}
	}
}

static dd_string sig_comment_words(dd_string c)
{
	c = rt_sig_trim(c);
	while (c.len > 0 && sig_in_set("/*#!<", c.p[0]))
	{
		c = rt_sig_sub(c, 1, c.len);
	}
	if (rt_sig_ends_with(c, dd_string_cstr("*/")))
	{
		c = rt_sig_sub(c, 0, c.len - 2);
	}
	return rt_sig_trim(c);
}

static bool sig_has_emoji(dd_string t)
{
	for (size_t k = 0; k < t.len;)
	{
		const uint8_t lead = t.p[k];
		const size_t len = lead < 0x80             ? 1
		                   : (lead & 0xE0) == 0xC0 ? 2
		                   : (lead & 0xF0) == 0xE0 ? 3
		                   : (lead & 0xF8) == 0xF0 ? 4
		                                           : 1;
		if (len == 1 || k + len > t.len)
		{
			++k;
			continue;
		}
		uint32_t cp = (uint32_t)(lead & (0xFFu >> (len + 1)));
		for (size_t m = 1; m < len; ++m)
		{
			cp = (cp << 6) | ((uint32_t)t.p[k + m] & 0x3Fu);
		}
		if ((cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF) || (cp >= 0x2B00 && cp <= 0x2BFF) ||
		    cp == 0x231A || cp == 0x231B || (cp >= 0x23E9 && cp <= 0x23FA))
		{
			return true;
		}
		k += len;
	}
	return false;
}

static bool sig_narrates(dd_string text)
{
	static const dd_string openers[] = {DD_STR("now "),      DD_STR("first, "),  DD_STR("next, "),
	                                    DD_STR("finally, "), DD_STR("here we "), DD_STR("this function "),
	                                    DD_STR("we ")};
	if (text.len == 0)
	{
		return false;
	}
	if (text.p[text.len - 1] == '!' && (text.len < 2 || text.p[text.len - 2] != '!'))
	{
		return true;
	}
	if (rt_sig_istarts_with(text, dd_string_cstr("step ")) && text.len > 5 && rt_sig_is_digit(text.p[5]))
	{
		return true;
	}
	for (size_t i = 0; i < sizeof openers / sizeof openers[0]; ++i)
	{
		if (rt_sig_istarts_with(text, openers[i]))
		{
			return true;
		}
	}
	return sig_has_emoji(text);
}

static void sig_check_narration(rt_sig_file* f)
{
	const rt_sig_scanned* s = &f->cur;
	size_t first_code = 0;
	while (first_code < s->lines.len && !rt_sig_has(s, first_code, RT_SIG_LINE_CODE))
	{
		++first_code;
	}
	int32_t comments = 0;
	int32_t code_lines = 0;
	int32_t narrating = 0;
	int32_t first_comment = -1;
	int32_t first_story = -1;
	dd_string example = {0};
	for (size_t li = first_code; li < s->lines.len; ++li)
	{
		if (f->changes.added.p[li] == 0)
		{
			continue;
		}
		if (rt_sig_has(s, li, RT_SIG_LINE_CODE))
		{
			++code_lines;
		}
		if (rt_sig_has(s, li, RT_SIG_LINE_DOC))
		{
			continue;
		}
		if (rt_sig_has(s, li, RT_SIG_LINE_COMMENT) && !rt_sig_has(s, li, RT_SIG_LINE_CODE))
		{
			++comments;
			if (comments == 1)
			{
				first_comment = (int32_t)li;
			}
		}
		const rt_sig_piece_view ps = rt_sig_pieces_on(s->comments, li);
		for (size_t i = 0; i < ps.len; ++i)
		{
			const dd_string words = sig_comment_words(rt_sig_piece_text(s, &ps.p[i]));
			if (!sig_narrates(words))
			{
				continue;
			}
			if (narrating == 0)
			{
				first_story = (int32_t)li;
				example = words;
			}
			++narrating;
			break;
		}
	}
	if (narrating >= 3)
	{
		rt_sig_text t;
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_int(&t, narrating);
		rt_sig_text_add(&t, dd_string_cstr(" added comments narrate the code"));
		rt_sig_emit(f, RT_SIG_NARRATION_COMMENTS, RT_SIGNAL_INFO, first_story, (dd_string){0}, rt_sig_text_end(&t),
		            example);
	}
	else if (comments >= 6 && comments * 10 >= (comments + code_lines) * 4)
	{
		rt_sig_text t;
		rt_sig_text_begin(&t, f->arena);
		rt_sig_text_int(&t, comments);
		rt_sig_text_add(&t, dd_string_cstr(" comment lines added for "));
		rt_sig_text_int(&t, code_lines);
		rt_sig_text_add(&t, dd_string_cstr(" lines of code"));
		const rt_sig_piece_view ps = rt_sig_pieces_on(s->comments, (size_t)first_comment);
		const dd_string evidence = ps.len == 0 ? (dd_string){0} : sig_comment_words(rt_sig_piece_text(s, &ps.p[0]));
		rt_sig_emit(f, RT_SIG_NARRATION_COMMENTS, RT_SIGNAL_INFO, first_comment, (dd_string){0}, rt_sig_text_end(&t),
		            evidence);
	}
}

static void sig_analyse_test_file(rt_sig_file* f, const rt_sig_array* base_fns, const rt_sig_array* cur_fns)
{
	if (!f->in->is_deleted)
	{
		sig_analyse_tests(f, base_fns, cur_fns);
		return;
	}
	rt_sig_array cases;
	if (rt_sig_test_units(&f->base, f->kind.dia, f->arena, &cases) != DD_OK)
	{
		return;
	}
	int32_t asserts = 0;
	for (size_t li = 0; li < f->base.lines.len; ++li)
	{
		asserts += rt_sig_count_assertions(rt_sig_code_line(&f->base, li), f->kind.dia);
	}
	if (cases.len == 0 && asserts == 0)
	{
		return;
	}
	rt_sig_text t;
	rt_sig_text_begin(&t, f->arena);
	rt_sig_text_add(&t, dd_string_cstr("test file deleted with "));
	if (cases.len == 0)
	{
		rt_sig_text_counted(&t, (size_t)asserts, dd_string_cstr("assertion"));
	}
	else
	{
		rt_sig_text_counted(&t, cases.len, dd_string_cstr("test"));
	}
	const rt_sig_test_unit* first = (const rt_sig_test_unit*)cases.items;
	const dd_string evidence = cases.len == 0 ? (dd_string){0} : rt_sig_line_text(&f->base, (size_t)first->line);
	rt_sig_emit(f, RT_SIG_TEST_DELETED, RT_SIGNAL_WARNING, -1, (dd_string){0}, rt_sig_text_end(&t), evidence);
}

static bool sig_signal_before(const void* a, const void* b)
{
	const rt_signal* x = (const rt_signal*)a;
	const rt_signal* y = (const rt_signal*)b;
	return x->level != y->level ? x->level > y->level : x->line < y->line;
}

dd_status rt_sig_stable_sort(dd_arena* arena, rt_sig_array* a, bool (*less)(const void* x, const void* y))
{
	if (a->len < 2)
	{
		return DD_OK;
	}
	const size_t n = a->len;
	const size_t e = a->elem;
	size_t bytes = 0;
	if (!dd_mul_size(n, e, &bytes))
	{
		return DD_NO_MEMORY;
	}
	uint8_t* tmp = (uint8_t*)dd_arena_alloc_uninit(arena, bytes, a->align);
	if (tmp == NULL)
	{
		return DD_NO_MEMORY;
	}
	uint8_t* src = (uint8_t*)a->items;
	uint8_t* dst = tmp;
	for (size_t width = 1; width < n; width *= 2)
	{
		for (size_t lo = 0; lo < n; lo += 2 * width)
		{
			const size_t mid = lo + width < n ? lo + width : n;
			const size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi)
			{
				if (less(src + j * e, src + i * e))
				{
					memcpy(dst + k * e, src + j * e, e);
					++j;
				}
				else
				{
					memcpy(dst + k * e, src + i * e, e);
					++i;
				}
				++k;
			}
			while (i < mid)
			{
				memcpy(dst + k * e, src + i * e, e);
				++i;
				++k;
			}
			while (j < hi)
			{
				memcpy(dst + k * e, src + j * e, e);
				++j;
				++k;
			}
		}
		uint8_t* swap = src;
		src = dst;
		dst = swap;
	}
	if (src != (uint8_t*)a->items)
	{
		memcpy(a->items, src, bytes);
	}
	return DD_OK;
}

void rt_sig_finish_report(rt_sig_file* f)
{
	rt_signal* sigs = (rt_signal*)f->signals.items;
	const rt_function_change* fcs = (const rt_function_change*)f->functions.items;
	for (size_t i = 0; i < f->signals.len; ++i)
	{
		rt_signal* s = &sigs[i];
		if (s->symbol.len != 0 || s->line < 0)
		{
			continue;
		}
		const rt_function_change* inner = NULL;
		for (size_t j = 0; j < f->functions.len; ++j)
		{
			const rt_function_change* fc = &fcs[j];
			if (fc->new_complexity >= 0 && fc->line <= s->line && s->line <= fc->end_line &&
			    (inner == NULL || fc->end_line - fc->line < inner->end_line - inner->line))
			{
				inner = fc;
			}
		}
		if (inner != NULL)
		{
			s->symbol = inner->name;
		}
	}
	(void)rt_sig_stable_sort(f->arena, &f->signals, sig_signal_before);
}

dd_status rt_sig_file_checks(rt_sig_file* f)
{
	if (f->identical)
	{
		return DD_OK;
	}
	if (f->in->is_vendored)
	{
		if (!f->in->is_deleted)
		{
			sig_check_secrets(f, true);
		}
		return DD_OK;
	}
	dd_status st = rt_sig_functions_of(&f->base, f->kind, f->arena, f->work, &f->base_fns);
	if (st == DD_OK)
	{
		st = rt_sig_functions_of(&f->cur, f->kind, f->arena, f->work, &f->cur_fns);
	}
	if (st != DD_OK)
	{
		return st;
	}
	st = sig_analyse_functions(f, &f->base_fns, &f->cur_fns);
	if (st != DD_OK)
	{
		return st;
	}
	st = sig_check_naming(f, &f->base_fns, &f->cur_fns);
	if (st != DD_OK)
	{
		return st;
	}
	if (f->is_test && f->kind.lang != RT_LANG_NONE)
	{
		sig_analyse_test_file(f, &f->base_fns, &f->cur_fns);
	}
	if (!f->in->is_deleted)
	{
		sig_check_lines(f);
		if (f->kind.code)
		{
			sig_check_narration(f);
		}
	}
	rt_sig_finish_report(f);
	return DD_OK;
}

static bool sig_touches(const rt_sig_test_unit* u, dd_slice_u8 changed)
{
	for (int32_t li = u->line < 0 ? 0 : u->line; li <= u->end_line && (size_t)li < changed.len; ++li)
	{
		if (changed.p[li] != 0)
		{
			return true;
		}
	}
	return false;
}
