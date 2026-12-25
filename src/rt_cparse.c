// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP7. The C and C++ declaration parser (cpp_index.cpp's declaration_parser) behind rt_cparse_file. The overlay job is at
// the end of the file.
#include "rt_cparse.h"

#include "rt_app.h"
#include "rt_code.h"

#include <string.h>

/* A growable byte string on an arena. Its storage moves when it grows, so a view of it lasts until its next growth. */
typedef struct cp_buf
{
	uint8_t* p;
	size_t len;
	size_t cap;
} cp_buf;

typedef struct cp_scope
{
	cp_buf name; /* empty for an anonymous or a transparent scope */
	cp_buf typedef_tag;
	rt_symbol_kind kind;
	int32_t depth;       /* the brace depth the body opened at */
	size_t symbol_index; /* the tag's or the function's symbol; SIZE_MAX for none */
	bool is_typedef;
} cp_scope;

typedef struct cp_parser
{
	rt_lexer lex;
	rt_names* names;
	uint32_t file;
	dd_arena* scratch;
	rt_ident_fn on_ident;
	void* ident_ctx;
	bool failed;

	rt_symbol* symbols;
	size_t symbol_len;
	size_t symbol_cap;
	rt_include* includes;
	size_t include_len;
	size_t include_cap;
	cp_scope* scopes;
	size_t scope_len;
	size_t scope_cap;
	bool* conditionals; /* one per open #if: true once its branch is an #else or #elif */
	size_t conditional_len;
	size_t conditional_cap;

	cp_buf scope_name;  /* the text cp_scope_text builds */
	cp_buf restore_tag; /* the typedef tag a closing scope gives back */

	int32_t depth;
	int32_t paren;
	int32_t bracket;
	int32_t angle;
	int32_t token_count;

	dd_string directive;
	int32_t directive_index;
	bool in_angled_include;
	cp_buf angled_include;
	uint32_t angled_include_line;

	cp_buf pending;
	uint32_t pending_offset;
	uint32_t pending_line;
	uint32_t pending_column;
	cp_buf qualifier;
	cp_buf tag_name;
	uint32_t tag_offset;
	uint32_t tag_line;
	uint32_t tag_column;
	rt_symbol_kind tag_kind;
	cp_buf func_name;
	cp_buf func_qualifier;
	uint32_t func_offset;
	uint32_t func_line;
	uint32_t func_column;
	cp_buf alias_name;
	cp_buf typedef_tag;
	cp_buf operator_pair;

	bool expect_tag_name;
	bool in_base_clause;
	bool is_function;
	bool pointer_declarator;
	bool seen_assign;
	bool is_using;
	bool is_typedef;
	bool is_concept;
	bool extern_linkage;
	bool pending_tilde;
	bool operator_pending;
	bool access_specifier;
	bool in_ctor_initializers;
	bool expect_initializer;
	bool skip_template_params;
	bool after_enum_separator;
	bool after_scope_operator;
	bool in_requires;
	bool requires_expr_brace;
	bool after_arrow;
} cp_parser;

static uint32_t cp_max(const uint32_t a, const uint32_t b)
{
	return a > b ? a : b;
}

static bool cp_text_is(const dd_string s, const char* word)
{
	return dd_string_eq(s, dd_string_cstr(word));
}

static dd_string cp_buf_text(const cp_buf* b)
{
	return ld_string_make(b->p, b->len);
}

static bool cp_buf_is(const cp_buf* b, const char* word)
{
	return cp_text_is(cp_buf_text(b), word);
}

static bool cp_punct_is(const dd_string text, const rt_token* t, const char* word)
{
	return t->kind == RT_TOK_PUNCT && cp_text_is(rt_token_text(text, t), word);
}

/* Appends s to b, growing it on the arena. False when the arena refuses the storage. */
static bool cp_buf_append(dd_arena* arena, cp_buf* b, const dd_string s)
{
	if (s.len > b->cap - b->len)
	{
		size_t cap = b->cap * 2;
		if (cap < b->len + s.len) cap = b->len + s.len;
		if (cap < 64) cap = 64;
		uint8_t* grown = dd_arena_alloc(arena, cap, 1);
		if (grown == NULL) return false;
		if (b->len != 0) memcpy(grown, b->p, b->len);
		b->p = grown;
		b->cap = cap;
	}
	if (s.len != 0) memcpy(b->p + b->len, s.p, s.len);
	b->len += s.len;
	return true;
}

static void cp_add(cp_parser* p, cp_buf* b, const dd_string s)
{
	if (!cp_buf_append(p->scratch, b, s)) p->failed = true;
}

static void cp_set(cp_parser* p, cp_buf* b, const dd_string s)
{
	b->len = 0;
	cp_add(p, b, s);
}

static uint32_t cp_intern(cp_parser* p, const dd_string text)
{
	const uint32_t id = rt_names_id(p->names, text);
	if (p->names->failed) p->failed = true;
	return id;
}

/* A copy of the len items in an array of twice the capacity on the arena, its new items zero. Null when the arena refuses. */
static void* cp_grow(dd_arena* arena, const void* items, const size_t len, size_t* cap, const size_t size,
                     const size_t align)
{
	size_t next = *cap * 2;
	if (next < 64) next = 64;
	void* grown = dd_arena_alloc(arena, next * size, align);
	if (grown == NULL) return NULL;
	if (len != 0) memcpy(grown, items, len * size);
	memset((uint8_t*)grown + len * size, 0, (next - len) * size);
	*cap = next;
	return grown;
}

static size_t cp_push_symbol(cp_parser* p, const rt_symbol* s)
{
	if (p->symbol_len == p->symbol_cap)
	{
		rt_symbol* grown = cp_grow(p->scratch, p->symbols, p->symbol_len, &p->symbol_cap, sizeof(rt_symbol),
		                           _Alignof(rt_symbol));
		if (grown == NULL)
		{
			p->failed = true;
			return SIZE_MAX;
		}
		p->symbols = grown;
	}
	p->symbols[p->symbol_len] = *s;
	return p->symbol_len++;
}

static void cp_push_include(cp_parser* p, const uint32_t name, const uint32_t line, const bool angled)
{
	if (p->include_len == p->include_cap)
	{
		rt_include* grown = cp_grow(p->scratch, p->includes, p->include_len, &p->include_cap, sizeof(rt_include),
		                            _Alignof(rt_include));
		if (grown == NULL)
		{
			p->failed = true;
			return;
		}
		p->includes = grown;
	}
	rt_include* inc = &p->includes[p->include_len++];
	memset(inc, 0, sizeof *inc);
	inc->name = name;
	inc->line = line;
	inc->angled = angled ? 1 : 0;
}

static void cp_push_conditional(cp_parser* p, const bool alternative)
{
	if (p->conditional_len == p->conditional_cap)
	{
		bool* grown = cp_grow(p->scratch, p->conditionals, p->conditional_len, &p->conditional_cap, sizeof(bool),
		                      _Alignof(bool));
		if (grown == NULL)
		{
			p->failed = true;
			return;
		}
		p->conditionals = grown;
	}
	p->conditionals[p->conditional_len++] = alternative;
}

static void cp_push_scope(cp_parser* p, const dd_string name, const rt_symbol_kind kind, const size_t symbol_index,
                          const bool is_typedef, const dd_string typedef_tag)
{
	if (p->scope_len == p->scope_cap)
	{
		cp_scope* grown = cp_grow(p->scratch, p->scopes, p->scope_len, &p->scope_cap, sizeof(cp_scope),
		                          _Alignof(cp_scope));
		if (grown == NULL)
		{
			p->failed = true;
			return;
		}
		p->scopes = grown;
	}
	cp_scope* scope = &p->scopes[p->scope_len++];
	scope->kind = kind;
	scope->depth = p->depth;
	scope->symbol_index = symbol_index;
	scope->is_typedef = is_typedef;
	cp_set(p, &scope->name, name);
	cp_set(p, &scope->typedef_tag, typedef_tag);
}

static rt_symbol_kind cp_enclosing_kind(const cp_parser* p)
{
	return p->scope_len == 0 ? RT_SYM_UNKNOWN : p->scopes[p->scope_len - 1].kind;
}

static bool cp_in_alternative_branch(const cp_parser* p)
{
	for (size_t i = 0; i < p->conditional_len; ++i)
		if (p->conditionals[i]) return true;
	return false;
}

/* The names of the open scopes joined by "::", then extra. */
static dd_string cp_scope_text(cp_parser* p, const dd_string extra)
{
	p->scope_name.len = 0;
	for (size_t i = 0; i < p->scope_len; ++i)
	{
		const cp_scope* scope = &p->scopes[i];
		if (scope->name.len == 0) continue;
		if (p->scope_name.len != 0) cp_add(p, &p->scope_name, dd_string_cstr("::"));
		cp_add(p, &p->scope_name, cp_buf_text(&scope->name));
	}
	if (extra.len != 0)
	{
		if (p->scope_name.len != 0) cp_add(p, &p->scope_name, dd_string_cstr("::"));
		cp_add(p, &p->scope_name, extra);
	}
	return cp_buf_text(&p->scope_name);
}

static size_t cp_emit(cp_parser* p, const dd_string name, const dd_string extra_scope, const rt_symbol_kind kind,
                      const uint32_t offset, const uint32_t line, const uint32_t column, const uint8_t flags)
{
	if (name.len == 0) return SIZE_MAX;

	rt_symbol s;
	memset(&s, 0, sizeof s);
	s.name = cp_intern(p, name);
	s.scope = cp_intern(p, cp_scope_text(p, extra_scope));
	s.file = p->file;
	s.offset = offset;
	s.line = line;
	s.end_line = line;
	s.column = (uint16_t)(column < 65535u ? column : 65535u);
	s.kind = (uint8_t)kind;
	s.flags = (uint8_t)(flags | (cp_in_alternative_branch(p) ? RT_SYMBOL_ALTERNATIVE_BRANCH : 0));
	return cp_push_symbol(p, &s);
}

static void cp_reset_declaration(cp_parser* p)
{
	p->pending.len = 0;
	p->qualifier.len = 0;
	p->tag_name.len = 0;
	p->alias_name.len = 0;
	p->typedef_tag.len = 0;
	p->tag_kind = RT_SYM_UNKNOWN;
	p->expect_tag_name = false;
	p->in_base_clause = false;
	p->is_function = false;
	p->pointer_declarator = false;
	p->seen_assign = false;
	p->is_using = false;
	p->is_typedef = false;
	p->is_concept = false;
	p->extern_linkage = false;
	p->pending_tilde = false;
	p->operator_pending = false;
	p->operator_pair.len = 0;
	p->access_specifier = false;
	p->in_ctor_initializers = false;
	p->expect_initializer = false;
	p->in_requires = false;
	p->requires_expr_brace = false;
	p->after_arrow = false;
	p->token_count = 0;
}

static void cp_set_pending(cp_parser* p, const dd_string text, const uint32_t offset, const uint32_t line,
                           const uint32_t column)
{
	cp_set(p, &p->pending, text);
	p->pending_offset = offset;
	p->pending_line = line;
	p->pending_column = column;
}

/* A parenthesis after one of these is an attribute or an operator, never a parameter list, so it must not name a function. */
static bool cp_is_transparent_call(const dd_string name)
{
	static const char* const words[] = {"alignas",       "alignof",  "decltype", "noexcept", "sizeof",
	                                    "static_assert", "explicit", "throw",    "requires", "if",
	                                    "while",         "switch",   "for",      "return"};
	if (name.len >= 2 && name.p[0] == '_' && name.p[1] == '_') return true;
	for (size_t i = 0; i < sizeof words / sizeof words[0]; ++i)
		if (cp_text_is(name, words[i])) return true;
	return false;
}

/* Looks ahead past attributes, alignas/__declspec and 'final' to see whether a tag body ('{' or ':') follows. Stops at once on '('
   unless an attribute or transparent macro precedes it, so `struct Foo create() {}` is never a class definition. */
static bool cp_lookahead_is_tag_definition(const dd_string text, rt_lexer la)
{
	int32_t depth = 0;
	int32_t ident_count = 0;
	bool allow_paren = false;
	for (int32_t steps = 0; steps < 32; ++steps)
	{
		rt_token tok = {0};
		if (!rt_lex_next(&la, &tok)) return false;
		if (tok.kind == RT_TOK_COMMENT || tok.in_directive) continue;
		if (cp_punct_is(text, &tok, "["))
		{
			++depth;
			allow_paren = false;
			continue;
		}
		if (cp_punct_is(text, &tok, "("))
		{
			if (depth == 0 && !allow_paren) return false;
			++depth;
			allow_paren = false;
			continue;
		}
		if (cp_punct_is(text, &tok, ")") || cp_punct_is(text, &tok, "]"))
		{
			if (depth > 0) --depth;
			continue;
		}
		if (depth > 0) continue;
		if (cp_punct_is(text, &tok, "{") || cp_punct_is(text, &tok, ":")) return true;
		if (cp_punct_is(text, &tok, ";") || cp_punct_is(text, &tok, "=") || cp_punct_is(text, &tok, ",") ||
		    cp_punct_is(text, &tok, "}"))
			return false;
		if (tok.kind == RT_TOK_IDENTIFIER)
		{
			const dd_string id = rt_token_text(text, &tok);
			if (cp_is_transparent_call(id) || tok.keyword == RT_KW_ALIGNAS)
			{
				allow_paren = true;
				continue;
			}
			allow_paren = false;
			if (cp_text_is(id, "final")) continue;
			if (++ident_count > 2) return false;
		}
		else allow_paren = false;
	}
	return false;
}

/* The last "::" of s, as its offset; SIZE_MAX when there is none. */
static size_t cp_last_scope_separator(const dd_string s)
{
	for (size_t i = s.len; i > 1; --i)
		if (s.p[i - 2] == ':' && s.p[i - 1] == ':') return i - 2;
	return SIZE_MAX;
}

static rt_block_metrics cp_skip_block(cp_parser* p, const uint32_t open_line)
{
	rt_block_metrics bm = rt_lex_skip_block(&p->lex, p->on_ident, p->ident_ctx);
	if (p->depth > 0) --p->depth;
	bm.end_line = cp_max(open_line, bm.end_line);
	return bm;
}

static bool cp_next_code(rt_lexer* lexer, rt_token* token)
{
	while (rt_lex_next(lexer, token))
		if (token->kind != RT_TOK_COMMENT) return !token->in_directive;
	return false;
}

// In Result (*callback)(Args), the name is inside the parentheses, not the return type before them.
// Look ahead without consuming tokens: the identifier index still needs the parameter and type names.
static bool cp_pointer_name(cp_parser* p)
{
	rt_lexer la = p->lex;
	rt_token t;
	if (!cp_next_code(&la, &t) || !cp_punct_is(la.text, &t, "*")) return false;
	do
	{
		if (!cp_next_code(&la, &t)) return false;
	} while (cp_punct_is(la.text, &t, "*") || t.keyword == RT_KW_CONST ||
	         cp_text_is(rt_token_text(la.text, &t), "volatile") || cp_text_is(rt_token_text(la.text, &t), "restrict"));
	if (t.kind != RT_TOK_IDENTIFIER || t.keyword != RT_KW_NONE) return false;
	const rt_token name = t;
	if (!cp_next_code(&la, &t) || !cp_punct_is(la.text, &t, ")") || !cp_next_code(&la, &t) ||
	    (!cp_punct_is(la.text, &t, "(") && !cp_punct_is(la.text, &t, "[")))
		return false;
	p->tag_kind = RT_SYM_UNKNOWN;
	p->qualifier.len = 0;
	cp_set_pending(p, rt_token_text(la.text, &name), name.offset, name.line, name.column);
	return true;
}

static void cp_open_paren(cp_parser* p)
{
	if (p->is_function || p->seen_assign || p->pointer_declarator) return;
	if (cp_pointer_name(p))
	{
		p->pointer_declarator = true;
		return;
	}
	if (p->pending.len == 0 || p->tag_kind != RT_SYM_UNKNOWN) return;

	if (cp_is_transparent_call(cp_buf_text(&p->pending)))
	{
		p->pending.len = 0;
		return;
	}

	p->is_function = true;
	cp_set(p, &p->func_name, cp_buf_text(&p->pending));
	cp_set(p, &p->func_qualifier, cp_buf_text(&p->qualifier));
	p->func_offset = p->pending_offset;
	p->func_line = p->pending_line;
	p->func_column = p->pending_column;
}

static void cp_open_brace(cp_parser* p, const uint32_t brace_line)
{
	++p->depth;

	// A C++20 requires-expression body is skipped: it is neither a function nor an initializer body.
	if (p->requires_expr_brace)
	{
		(void)cp_skip_block(p, brace_line);
		p->requires_expr_brace = false;
		p->in_requires = false;
		return;
	}

	const rt_symbol_kind tag = p->tag_kind;
	if (tag != RT_SYM_UNKNOWN)
	{
		const bool was_typedef = p->is_typedef && tag != RT_SYM_NAMESPACE;
		size_t idx = SIZE_MAX;
		const dd_string name = cp_buf_text(&p->tag_name);
		dd_string bare_tag = name;
		if (name.len != 0)
		{
			const size_t sep = cp_last_scope_separator(name);
			if (tag != RT_SYM_NAMESPACE && sep != SIZE_MAX)
			{
				bare_tag = ld_string_sub(name, sep + 2, name.len - sep - 2);
				idx = cp_emit(p, bare_tag, ld_string_sub(name, 0, sep), tag, p->tag_offset, p->tag_line, p->tag_column,
				              RT_SYMBOL_DEFINITION);
			}
			else
			{
				idx = cp_emit(p, name, ld_string_make(NULL, 0), tag, p->tag_offset, p->tag_line, p->tag_column,
				              RT_SYMBOL_DEFINITION);
			}
		}
		cp_reset_declaration(p);
		cp_push_scope(p, name, tag, idx, was_typedef, bare_tag);
		p->after_enum_separator = tag == RT_SYM_ENUM;
		return;
	}

	// 'extern "C" { ... }' declares into the enclosing scope, so the scope it opens has no name.
	if (p->extern_linkage && cp_buf_is(&p->pending, "extern"))
	{
		cp_reset_declaration(p);
		cp_push_scope(p, ld_string_make(NULL, 0), RT_SYM_UNKNOWN, SIZE_MAX, false, ld_string_make(NULL, 0));
		return;
	}

	if (p->is_function)
	{
		if (p->in_ctor_initializers && p->expect_initializer)
		{
			(void)cp_skip_block(p, brace_line);
			p->expect_initializer = false;
			return;
		}

		const size_t idx = cp_emit(p, cp_buf_text(&p->func_name), cp_buf_text(&p->func_qualifier), RT_SYM_FUNCTION,
		                           p->func_offset, p->func_line, p->func_column, RT_SYMBOL_DEFINITION);
		const rt_block_metrics bm = cp_skip_block(p, brace_line);
		if (idx < p->symbol_len)
		{
			rt_symbol* sym = &p->symbols[idx];
			sym->end_line = cp_max(sym->line, bm.end_line);
			sym->complexity = bm.complexity;
			sym->max_nesting = bm.max_nesting;
		}
		cp_reset_declaration(p);
		return;
	}

	// Braced initializers are opaque, but their declaration still ends at ';'.
	(void)cp_skip_block(p, brace_line);
	p->seen_assign = true;
}

static void cp_close_brace(cp_parser* p, const uint32_t brace_line)
{
	if (p->depth > 0) --p->depth;

	bool restore_typedef = false;
	p->restore_tag.len = 0;
	while (p->scope_len != 0 && p->scopes[p->scope_len - 1].depth > p->depth)
	{
		const cp_scope* scope = &p->scopes[p->scope_len - 1];
		const size_t idx = scope->symbol_index;
		if (idx < p->symbol_len) p->symbols[idx].end_line = cp_max(p->symbols[idx].line, brace_line);
		if (scope->is_typedef)
		{
			restore_typedef = true;
			cp_set(p, &p->restore_tag, cp_buf_text(&scope->typedef_tag));
		}
		--p->scope_len;
	}

	p->after_enum_separator = cp_enclosing_kind(p) == RT_SYM_ENUM;
	cp_reset_declaration(p);
	if (restore_typedef)
	{
		p->is_typedef = true;
		cp_set(p, &p->typedef_tag, cp_buf_text(&p->restore_tag));
	}
}

static void cp_end_declaration(cp_parser* p)
{
	const dd_string no_scope = ld_string_make(NULL, 0);
	if (p->is_function && p->func_name.len != 0)
	{
		cp_emit(p, cp_buf_text(&p->func_name), cp_buf_text(&p->func_qualifier),
		        p->is_typedef ? RT_SYM_TYPE_ALIAS : RT_SYM_FUNCTION, p->func_offset, p->func_line, p->func_column,
		        p->is_typedef ? RT_SYMBOL_DEFINITION : 0);
	}
	else if (p->is_concept && p->alias_name.len != 0)
	{
		cp_emit(p, cp_buf_text(&p->alias_name), no_scope, RT_SYM_CONCEPT, p->pending_offset, p->pending_line,
		        p->pending_column, RT_SYMBOL_DEFINITION);
	}
	else if (p->is_using && p->seen_assign && p->alias_name.len != 0)
	{
		cp_emit(p, cp_buf_text(&p->alias_name), no_scope, RT_SYM_TYPE_ALIAS, p->pending_offset, p->pending_line,
		        p->pending_column, RT_SYMBOL_DEFINITION);
	}
	else if (p->is_typedef && p->pending.len != 0)
	{
		// Avoid a duplicate for `typedef struct Foo { ... } Foo;`, while indexing `typedef struct { ... } Bar;`.
		if (p->typedef_tag.len == 0 || !dd_string_eq(cp_buf_text(&p->pending), cp_buf_text(&p->typedef_tag)))
		{
			cp_emit(p, cp_buf_text(&p->pending), no_scope, RT_SYM_TYPE_ALIAS, p->pending_offset, p->pending_line,
			        p->pending_column, RT_SYMBOL_DEFINITION);
		}
	}
	else if (!p->is_using && !p->is_typedef && p->tag_kind == RT_SYM_UNKNOWN && p->pending.len != 0 &&
	         p->token_count >= 2 && cp_enclosing_kind(p) != RT_SYM_ENUM)
	{
		cp_emit(p, cp_buf_text(&p->pending), cp_buf_text(&p->qualifier), RT_SYM_VARIABLE, p->pending_offset,
		        p->pending_line, p->pending_column, 0);
	}

	cp_reset_declaration(p);
}

static void cp_keyword_token(cp_parser* p, const rt_token* t)
{
	switch (t->keyword)
	{
	case RT_KW_NAMESPACE:
		p->tag_kind = RT_SYM_NAMESPACE;
		p->expect_tag_name = true;
		break;
	case RT_KW_CLASS:
		if (p->tag_kind != RT_SYM_ENUM) // 'enum class' keeps the enum kind
		{
			p->tag_kind = RT_SYM_CLASS;
			p->expect_tag_name = true;
		}
		break;
	case RT_KW_STRUCT:
		if (p->tag_kind != RT_SYM_ENUM)
		{
			p->tag_kind = RT_SYM_STRUCT;
			p->expect_tag_name = true;
		}
		break;
	case RT_KW_UNION:
		p->tag_kind = RT_SYM_UNION;
		p->expect_tag_name = true;
		break;
	case RT_KW_ENUM:
		p->tag_kind = RT_SYM_ENUM;
		p->expect_tag_name = true;
		break;
	case RT_KW_TEMPLATE: p->skip_template_params = true; break;
	case RT_KW_OPERATOR:
		cp_set_pending(p, dd_string_cstr("operator"), t->offset, t->line, t->column);
		p->operator_pending = true;
		break;
	case RT_KW_USING: p->is_using = true; break;
	case RT_KW_TYPEDEF: p->is_typedef = true; break;
	case RT_KW_CONCEPT: p->is_concept = true; break;
	case RT_KW_PUBLIC:
	case RT_KW_PRIVATE:
	case RT_KW_PROTECTED: p->access_specifier = true; break;
	case RT_KW_EXTERN: cp_set_pending(p, dd_string_cstr("extern"), t->offset, t->line, t->column); break;
	case RT_KW_NONE:
	case RT_KW_OTHER:
	case RT_KW_ALIGNAS:
	case RT_KW_ALIGNOF:
	case RT_KW_AUTO:
	case RT_KW_CONST:
	case RT_KW_CONSTEVAL:
	case RT_KW_CONSTEXPR:
	case RT_KW_CONSTINIT:
	case RT_KW_DECLTYPE:
	case RT_KW_EXPLICIT:
	case RT_KW_EXPORT:
	case RT_KW_FRIEND:
	case RT_KW_INLINE:
	case RT_KW_MUTABLE:
	case RT_KW_NOEXCEPT:
	case RT_KW_REQUIRES:
	case RT_KW_RETURN:
	case RT_KW_STATIC:
	case RT_KW_STATIC_ASSERT:
	case RT_KW_TYPENAME:
	case RT_KW_VIRTUAL: break;
	}
}

/* Whether a keyword starts a declaration of its own, so it ends a declaration a macro call left open. */
static bool cp_starts_declaration(const rt_token* t, const bool after_arrow)
{
	switch (t->keyword)
	{
	case RT_KW_NAMESPACE:
	case RT_KW_TEMPLATE:
	case RT_KW_TYPEDEF:
	case RT_KW_USING:
	case RT_KW_CONCEPT:
	case RT_KW_PUBLIC:
	case RT_KW_PRIVATE:
	case RT_KW_PROTECTED:
	case RT_KW_EXTERN:
	case RT_KW_STATIC:
	case RT_KW_VIRTUAL:
	case RT_KW_INLINE:
	case RT_KW_CONSTEXPR:
	case RT_KW_CONSTEVAL:
	case RT_KW_EXPLICIT:
	case RT_KW_FRIEND: return true;
	case RT_KW_CLASS:
	case RT_KW_STRUCT:
	case RT_KW_UNION:
	case RT_KW_ENUM: return !after_arrow;
	case RT_KW_NONE:
	case RT_KW_OTHER:
	case RT_KW_ALIGNAS:
	case RT_KW_ALIGNOF:
	case RT_KW_AUTO:
	case RT_KW_CONST:
	case RT_KW_CONSTINIT:
	case RT_KW_DECLTYPE:
	case RT_KW_EXPORT:
	case RT_KW_MUTABLE:
	case RT_KW_NOEXCEPT:
	case RT_KW_OPERATOR:
	case RT_KW_REQUIRES:
	case RT_KW_RETURN:
	case RT_KW_STATIC_ASSERT:
	case RT_KW_TYPENAME: return false;
	}
	return false;
}

static void cp_identifier_token(cp_parser* p, const rt_token* t, const bool after_scope)
{
	const dd_string id = rt_token_text(p->lex.text, t);
	if (p->paren > 0 || p->bracket > 0 || p->angle > 0 || p->seen_assign) return;

	if (p->operator_pending)
	{
		cp_add(p, &p->pending, dd_string_cstr(" "));
		cp_add(p, &p->pending, id);
		p->operator_pending = false;
		return;
	}

	if (t->keyword != RT_KW_NONE)
	{
		if (t->keyword == RT_KW_REQUIRES)
		{
			if (p->in_requires) p->requires_expr_brace = true;
			else p->in_requires = true;
			return;
		}
		// A declaration-starting keyword after a macro call that never ends (HWY_BEFORE_NAMESPACE(), JXL_FIELDS_NAME(...))
		// starts a fresh declaration rather than being swallowed.
		if (p->is_function && cp_starts_declaration(t, p->after_arrow))
		{
			cp_reset_declaration(p);
			cp_keyword_token(p, t);
			return;
		}
		if (!p->is_function) cp_keyword_token(p, t);
		p->after_arrow = false;
		return;
	}

	p->after_arrow = false;
	if (p->in_base_clause) return;

	// Attribute, alignment and declspec calls (struct __declspec(dllexport) Foo) come before tag names.
	if (cp_is_transparent_call(id)) return;

	if (p->expect_tag_name)
	{
		if (p->tag_name.len == 0)
		{
			p->tag_offset = t->offset;
			p->tag_line = t->line;
			p->tag_column = t->column;
		}
		cp_add(p, &p->tag_name, id);
		p->expect_tag_name = false;
		cp_set_pending(p, id, t->offset, t->line, t->column);
		return;
	}

	if (p->tag_kind != RT_SYM_UNKNOWN && p->tag_kind != RT_SYM_NAMESPACE)
	{
		if (cp_text_is(id, "final") && (p->tag_kind == RT_SYM_CLASS || p->tag_kind == RT_SYM_STRUCT))
		{
			rt_lexer la = p->lex;
			rt_token next = {0};
			bool more = rt_lex_next(&la, &next);
			while (more && next.kind == RT_TOK_COMMENT) more = rt_lex_next(&la, &next);
			if (more && (cp_punct_is(p->lex.text, &next, "{") || cp_punct_is(p->lex.text, &next, ":"))) return;
		}

		// An export macro between 'class' and the name (class MY_API Foo {): when a tag body follows, this token is the name.
		if (cp_lookahead_is_tag_definition(p->lex.text, p->lex))
		{
			cp_set(p, &p->tag_name, id);
			p->tag_offset = t->offset;
			p->tag_line = t->line;
			p->tag_column = t->column;
			cp_set_pending(p, id, t->offset, t->line, t->column);
			return;
		}

		// A second name declares an object or a function of the tag's type.
		p->tag_kind = RT_SYM_UNKNOWN;
	}

	if (p->is_using && p->alias_name.len == 0) cp_set(p, &p->alias_name, id);
	if (p->is_concept && p->alias_name.len == 0) cp_set(p, &p->alias_name, id);

	if (p->pending_tilde)
	{
		cp_set(p, &p->pending, dd_string_cstr("~"));
		cp_add(p, &p->pending, id);
		p->pending_tilde = false;
		return;
	}

	// 'std::vector<T> f()' declares f, not std::f
	if (!after_scope) p->qualifier.len = 0;

	cp_set_pending(p, id, t->offset, t->line, t->column);

	// An enumerator is the first name after '{' or ','
	if (cp_enclosing_kind(p) == RT_SYM_ENUM && p->after_enum_separator)
	{
		cp_emit(p, id, ld_string_make(NULL, 0), RT_SYM_ENUMERATOR, t->offset, t->line, t->column, RT_SYMBOL_DEFINITION);
		p->after_enum_separator = false;
	}
}

static void cp_punct_token(cp_parser* p, const rt_token* t)
{
	const dd_string s = rt_token_text(p->lex.text, t);

	// 'operator' takes the punctuation after it as part of its name
	if (p->operator_pending)
	{
		if (p->operator_pair.len != 0)
		{
			if (dd_string_eq(s, cp_buf_text(&p->operator_pair)))
			{
				p->operator_pair.len = 0;
				p->operator_pending = false;
			}
			return;
		}

		if (cp_text_is(s, "(") || cp_text_is(s, "["))
		{
			const bool paren = cp_text_is(s, "(");
			cp_add(p, &p->pending, dd_string_cstr(paren ? "()" : "[]"));
			cp_set(p, &p->operator_pair, dd_string_cstr(paren ? ")" : "]"));
			return;
		}

		cp_add(p, &p->pending, s);
		p->operator_pending = false;
		return;
	}

	if (cp_text_is(s, "("))
	{
		if (p->paren == 0 && p->bracket == 0 && p->angle == 0) cp_open_paren(p);
		++p->paren;
		return;
	}

	if (cp_text_is(s, ")"))
	{
		if (p->paren > 0) --p->paren;
		if (p->paren == 0 && p->in_ctor_initializers) p->expect_initializer = false;
		return;
	}

	if (cp_text_is(s, "["))
	{
		++p->bracket;
		return;
	}

	if (cp_text_is(s, "]"))
	{
		if (p->bracket > 0) --p->bracket;
		return;
	}

	if (p->paren > 0 || p->bracket > 0) return;

	if (p->skip_template_params)
	{
		if (cp_text_is(s, "<"))
		{
			++p->angle;
			return;
		}

		if (cp_text_is(s, ">"))
		{
			if (p->angle > 0 && --p->angle == 0) p->skip_template_params = false;
			return;
		}

		if (p->angle > 0) return;
	}

	if (cp_text_is(s, "<") && !p->seen_assign && !p->is_function && p->pending.len != 0)
	{
		++p->angle;
		return;
	}

	if (p->angle > 0)
	{
		if (cp_text_is(s, ">")) --p->angle;
		return;
	}

	if (cp_text_is(s, "{"))
	{
		cp_open_brace(p, t->line);
		return;
	}

	if (cp_text_is(s, "}"))
	{
		cp_close_brace(p, t->line);
		return;
	}

	if (cp_text_is(s, ";"))
	{
		cp_end_declaration(p);
		return;
	}

	if (cp_text_is(s, ","))
	{
		if (cp_enclosing_kind(p) == RT_SYM_ENUM)
		{
			p->after_enum_separator = true;
			p->seen_assign = false;
		}
		else if (p->in_ctor_initializers) p->expect_initializer = true;
		return;
	}

	// The initializer cannot rename its declaration or introduce a scope qualifier.
	if (p->seen_assign) return;

	if (cp_text_is(s, "->"))
	{
		p->after_arrow = true;
		return;
	}

	if (cp_text_is(s, "::"))
	{
		if (p->in_base_clause) return;
		if (p->expect_tag_name || (p->tag_kind != RT_SYM_UNKNOWN && p->tag_name.len != 0))
		{
			cp_add(p, &p->tag_name, dd_string_cstr("::"));
			p->expect_tag_name = true;
		}
		else if (p->pending.len != 0)
		{
			if (p->qualifier.len != 0) cp_add(p, &p->qualifier, dd_string_cstr("::"));
			cp_add(p, &p->qualifier, cp_buf_text(&p->pending));
			p->pending.len = 0;
			p->after_scope_operator = true;
		}
		return;
	}

	if (cp_text_is(s, "="))
	{
		p->seen_assign = true;
		return;
	}

	if (cp_text_is(s, ":"))
	{
		if (p->access_specifier) cp_reset_declaration(p);
		else if (p->is_function)
		{
			p->in_ctor_initializers = true;
			p->expect_initializer = true;
		}
		else if (p->tag_kind != RT_SYM_UNKNOWN) p->in_base_clause = true;

		p->access_specifier = false;
		return;
	}

	if (cp_text_is(s, "~"))
	{
		p->pending_tilde = true;
		p->pending_offset = t->offset;
		p->pending_line = t->line;
		p->pending_column = t->column;
	}
}

static void cp_code_token(cp_parser* p, const rt_token* t)
{
	if (p->paren == 0 && p->bracket == 0) ++p->token_count;

	// Only the name directly after '::' inherits the qualifier
	const bool after_scope = p->after_scope_operator;
	p->after_scope_operator = false;

	if (t->kind == RT_TOK_IDENTIFIER) cp_identifier_token(p, t, after_scope);
	else if (t->kind == RT_TOK_PUNCT) cp_punct_token(p, t);
	else if (t->kind == RT_TOK_STRING && cp_buf_is(&p->pending, "extern")) p->extern_linkage = true;
}

static void cp_directive_token(cp_parser* p, const rt_token* t)
{
	const dd_string text = p->lex.text;
	if (cp_punct_is(text, t, "#") && t->first_on_line)
	{
		p->directive = ld_string_make(NULL, 0);
		p->directive_index = 0;
		p->in_angled_include = false;
		p->angled_include.len = 0;
		return;
	}

	++p->directive_index;

	if (p->directive_index == 1)
	{
		p->directive = rt_token_text(text, t);
		if (cp_text_is(p->directive, "if") || cp_text_is(p->directive, "ifdef") || cp_text_is(p->directive, "ifndef"))
			cp_push_conditional(p, false);
		else if (cp_text_is(p->directive, "else") || cp_text_is(p->directive, "elif"))
		{
			if (p->conditional_len != 0) p->conditionals[p->conditional_len - 1] = true;
		}
		else if (cp_text_is(p->directive, "endif"))
		{
			if (p->conditional_len != 0) --p->conditional_len;
		}
		return;
	}

	// The name is the only part of a macro worth indexing; its body is opaque.
	if (p->directive_index == 2 && cp_text_is(p->directive, "define") && t->kind == RT_TOK_IDENTIFIER)
	{
		cp_emit(p, rt_token_text(text, t), ld_string_make(NULL, 0), RT_SYM_MACRO, t->offset, t->line, t->column,
		        RT_SYMBOL_DEFINITION);
		return;
	}

	if (!cp_text_is(p->directive, "include")) return;

	const dd_string tok = rt_token_text(text, t);
	if (p->directive_index == 2 && t->kind == RT_TOK_STRING && tok.len >= 2 && tok.p[0] == '"' &&
	    tok.p[tok.len - 1] == '"')
	{
		const dd_string inner = ld_string_sub(tok, 1, tok.len - 2);
		if (inner.len != 0) cp_push_include(p, cp_intern(p, inner), t->line, false);
	}
	else if (p->directive_index == 2 && cp_punct_is(text, t, "<"))
	{
		p->in_angled_include = true;
		p->angled_include.len = 0;
		p->angled_include_line = t->line;
	}
	else if (p->in_angled_include)
	{
		if (cp_punct_is(text, t, ">"))
		{
			if (p->angled_include.len != 0)
				cp_push_include(p, cp_intern(p, cp_buf_text(&p->angled_include)), p->angled_include_line, true);
			p->in_angled_include = false;
			p->angled_include.len = 0;
		}
		else cp_add(p, &p->angled_include, tok);
	}
}

static void cp_run(cp_parser* p)
{
	uint32_t last_line = 0;
	rt_token t = {0};
	while (rt_lex_next(&p->lex, &t))
	{
		last_line = t.line;
		if (t.kind == RT_TOK_COMMENT) continue;

		if (p->on_ident != NULL && t.kind == RT_TOK_IDENTIFIER && t.keyword == RT_KW_NONE && t.length >= 2)
			p->on_ident(p->ident_ctx, rt_token_text(p->lex.text, &t));

		if (t.in_directive) cp_directive_token(p, &t);
		else
		{
			p->in_angled_include = false;
			cp_code_token(p, &t);
		}
	}

	// An unclosed scope (a half-typed file) extends to the last token's line.
	for (size_t i = 0; i < p->scope_len; ++i)
	{
		const size_t idx = p->scopes[i].symbol_index;
		if (idx < p->symbol_len && p->symbols[idx].end_line < last_line) p->symbols[idx].end_line = last_line;
	}
}

dd_status rt_cparse_file(dd_string text, uint32_t file, rt_names* names, rt_ident_fn on_ident, void* ident_ctx,
                         dd_arena* scratch, dd_arena* store, rt_parsed_file* out)
{
	if (out == NULL) return DD_INVALID_ARGUMENT;
	*out = (rt_parsed_file){0};
	if (names == NULL || scratch == NULL || store == NULL) return DD_INVALID_ARGUMENT;

	cp_parser p;
	memset(&p, 0, sizeof p);
	rt_lex_init(&p.lex, text);
	p.names = names;
	p.file = file;
	p.scratch = scratch;
	p.on_ident = on_ident;
	p.ident_ctx = ident_ctx;
	cp_run(&p);
	if (p.failed || names->failed) return DD_NO_MEMORY;

	rt_symbol* symbols = NULL;
	if (p.symbol_len != 0)
	{
		symbols = dd_arena_alloc(store, p.symbol_len * sizeof(rt_symbol), _Alignof(rt_symbol));
		if (symbols == NULL) return DD_NO_MEMORY;
		memcpy(symbols, p.symbols, p.symbol_len * sizeof(rt_symbol));
	}
	rt_include* includes = NULL;
	if (p.include_len != 0)
	{
		includes = dd_arena_alloc(store, p.include_len * sizeof(rt_include), _Alignof(rt_include));
		if (includes == NULL) return DD_NO_MEMORY;
		memcpy(includes, p.includes, p.include_len * sizeof(rt_include));
	}
	out->symbols = (rt_symbol_view){symbols, p.symbol_len};
	out->includes = (rt_include_view){includes, p.include_len};
	return DD_OK;
}

// ---- RT_JOB_SYMBOLS: the overlay of open documents (app_state::reindex_open_documents) ---------------------------------

enum
{
	RT_CPARSE_INPUT_MAGIC = 0x49504352u, // "RCPI": the job's input, the documents' paths and texts
	RT_CPARSE_INPUT_VERSION = 1u,
};

// The documents the job parses, back to back: their paths and their texts as they are open.
typedef struct rt_cparse_input_head
{
	dd_block block;
	uint32_t count;
	uint32_t pad;
	dd_ref path_bytes;
	dd_span path_offsets; // count + 1 offsets into path_bytes
	dd_ref text_bytes;
	dd_span text_offsets; // count + 1 uint64 offsets into text_bytes
} rt_cparse_input_head;

typedef struct rt_cparse_document
{
	dd_string path;
	dd_string text;
} rt_cparse_document;

typedef struct rt_cparse_draft
{
	const rt_cparse_document* p;
	size_t len;
} rt_cparse_draft;

static void layout_input(dd_packer* p, const void* d)
{
	const rt_cparse_draft* draft = d;
	size_t path_total = 0;
	size_t text_total = 0;
	for (size_t i = 0; i < draft->len; ++i)
	{
		path_total += draft->p[i].path.len;
		text_total += draft->p[i].text.len;
	}
	const dd_ref head = dd_pack_space(p, sizeof(rt_cparse_input_head), 8);
	const dd_ref path_bytes = dd_pack_space(p, path_total, 1);
	const dd_span path_offsets = dd_pack_array(p, draft->len + 1, sizeof(uint32_t), _Alignof(uint32_t));
	const dd_ref text_bytes = dd_pack_space(p, text_total, 1);
	const dd_span text_offsets = dd_pack_array(p, draft->len + 1, sizeof(uint64_t), _Alignof(uint64_t));

	rt_cparse_input_head* h = dd_packer_at(p, head);
	if (h == NULL)
	{
		return;
	}
	uint32_t* path_at = dd_packer_records(p, path_offsets);
	uint64_t* text_at = dd_packer_records(p, text_offsets);
	uint8_t* paths = dd_packer_at(p, path_bytes);
	uint8_t* texts = dd_packer_at(p, text_bytes);
	size_t path_pos = 0;
	size_t text_pos = 0;
	for (size_t i = 0; i < draft->len; ++i)
	{
		path_at[i] = (uint32_t)path_pos;
		text_at[i] = text_pos;
		if (draft->p[i].path.len != 0)
		{
			memcpy(paths + path_pos, draft->p[i].path.p, draft->p[i].path.len);
		}
		if (draft->p[i].text.len != 0)
		{
			memcpy(texts + text_pos, draft->p[i].text.p, draft->p[i].text.len);
		}
		path_pos += draft->p[i].path.len;
		text_pos += draft->p[i].text.len;
	}
	path_at[draft->len] = (uint32_t)path_pos;
	text_at[draft->len] = text_pos;
	h->count = (uint32_t)draft->len;
	h->path_bytes = path_bytes;
	h->path_offsets = path_offsets;
	h->text_bytes = text_bytes;
	h->text_offsets = text_offsets;
}

// The i-th document of an input block; false when the block is not one or i is past its end.
static bool input_document(const dd_block* input, size_t i, rt_cparse_document* out)
{
	if (input == NULL || input->magic != RT_CPARSE_INPUT_MAGIC)
	{
		return false;
	}
	const rt_cparse_input_head* h = (const rt_cparse_input_head*)input;
	size_t paths = 0;
	size_t texts = 0;
	const uint32_t* path_at = dd_block_array(input, h->path_offsets, sizeof(uint32_t), _Alignof(uint32_t), &paths);
	const uint64_t* text_at = dd_block_array(input, h->text_offsets, sizeof(uint64_t), _Alignof(uint64_t), &texts);
	if (path_at == NULL || text_at == NULL || i >= h->count || i + 1 >= paths || i + 1 >= texts)
	{
		return false;
	}
	const dd_view_u8 path = dd_block_bytes(input,
	                                       (dd_ref){h->path_bytes.off + path_at[i], path_at[i + 1] - path_at[i]});
	const dd_view_u8 text = dd_block_bytes(input, (dd_ref){h->text_bytes.off + (uint32_t)text_at[i],
	                                                       (uint32_t)(text_at[i + 1] - text_at[i])});
	out->path = dd_string_make(path.p, path.len);
	out->text = dd_string_make(text.p, text.len);
	return true;
}

// The job's work on the symbols strand: the documents of its input, parsed in order by the state's worker into one overlay
// block, which is the job's one delivery (null when the parse fails).
static void cparse_job_work(void* ctx, const rt_ticket ticket)
{
	rt_cparse_job* job = ctx;
	const dd_block* input = job->input.block;
	const size_t n = input != NULL && input->magic == RT_CPARSE_INPUT_MAGIC
	                     ? ((const rt_cparse_input_head*)input)->count
	                     : 0;
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	const dd_block* result = NULL;
	dd_status st = DD_NO_MEMORY;
	rt_source* sources = dd_arena_array(&arena, n != 0 ? n : 1, sizeof *sources, _Alignof(rt_source));
	dd_string* texts = dd_arena_array(&arena, n != 0 ? n : 1, sizeof *texts, _Alignof(dd_string));
	if (sources != NULL && texts != NULL)
	{
		size_t count = 0;
		for (size_t i = 0; i < n; ++i)
		{
			rt_cparse_document document;
			if (input_document(input, i, &document))
			{
				sources[count] = (rt_source){.path = document.path, .size = document.text.len};
				texts[count] = document.text;
				++count;
			}
		}
		st = rt_index_overlay_block((rt_source_view){sources, count}, texts, job->worker, &result);
	}
	dd_arena_free(&arena);
	if (st != DD_OK)
	{
		rt_block_free(result);
		result = NULL;
	}
	rt_job_deliver(job->jobs, ticket, result);
}

// An open document's text, its lines joined as the buffer gives them, in arena; false when it cannot be read.
static bool open_text(rt_doc* doc, dd_arena* arena, dd_string* out)
{
	const txt_buffer* buffer = rt_doc_buffer(doc);
	size_t len = 0;
	*out = dd_string_make(NULL, 0);
	if (buffer == NULL)
	{
		return false;
	}
	const dd_status measured = txt_buffer_document(buffer, dd_slice_u8_make(NULL, 0), &len);
	if (measured != DD_OK && measured != DD_TOO_SMALL)
	{
		return false;
	}
	if (len == 0)
	{
		return true;
	}
	if (len > RT_INDEX_MAX_FILE_BYTES)
	{
		return false;
	}
	uint8_t* p = dd_arena_alloc_uninit(arena, len, 1);
	if (p == NULL || txt_buffer_document(buffer, dd_slice_u8_make(p, len), &len) != DD_OK)
	{
		return false;
	}
	*out = dd_string_make(p, len);
	return true;
}

static void replace_overlay(rt_cparse_state* state, const dd_block* block)
{
	rt_block_free(state->symbols);
	state->symbols = block;
}

dd_status rt_cparse_request(void)
{
	rt_app* app = rt_state();
	rt_cparse_state* state = &app->symbols;
	rt_doc* active = rt_docs_active(&app->docs);
	state->asked_doc = active;
	state->asked_revision = active != NULL ? txt_buffer_revision(rt_doc_buffer(active)) : 0;
	rt_cparse_job* job = NULL;
	for (size_t k = 0; k < RT_JOB_QUEUE_MAX && job == NULL; ++k)
	{
		if (rt_input_is_free(&state->jobs[k].input))
		{
			job = &state->jobs[k];
		}
	}
	if (job == NULL)
	{
		// Every job's input is still held, so a job is out: its result makes this request again.
		state->again = true;
		return DD_LIMIT;
	}
	state->again = false;

	// Every open source document that is whole, as reindex_open_documents updates them
	dd_arena arena;
	dd_arena_init_growable(&arena, rt_alloc(), 0);
	rt_cparse_document* documents = dd_arena_array(&arena, RT_RESIDENT_DOCUMENTS, sizeof *documents, 8);
	if (documents == NULL)
	{
		dd_arena_free(&arena);
		return DD_NO_MEMORY;
	}
	size_t count = 0;
	for (size_t slot = 0; slot < RT_RESIDENT_DOCUMENTS; ++slot)
	{
		rt_doc* doc = app->docs.slot[slot];
		if (doc == NULL || rt_doc_encoding(doc) == RT_ENC_BINARY || rt_doc_is_truncated(doc) ||
		    rt_code_language_of(rt_doc_path(doc)) == RT_LANG_NONE)
		{
			continue;
		}
		dd_string text;
		if (!open_text(doc, &arena, &text))
		{
			continue;
		}
		documents[count] = (rt_cparse_document){.path = rt_doc_path(doc), .text = text};
		++count;
	}
	if (count == 0)
	{
		// Nothing open to parse: the overlay is empty at once, and a job still out is outdated (no ticket has generation 0)
		dd_arena_free(&arena);
		state->generation = 0;
		replace_overlay(state, NULL);
		return DD_OK;
	}
	const rt_cparse_draft draft = {documents, count};
	const dd_block* input = rt_pack(layout_input, &draft, RT_CPARSE_INPUT_MAGIC, RT_CPARSE_INPUT_VERSION);
	dd_arena_free(&arena);
	if (input == NULL)
	{
		return DD_NO_MEMORY;
	}
	rt_input_init(&job->input, input);
	job->jobs = &app->jobs;
	job->pool = &app->jobs.pool;
	job->worker = &state->worker;

	const rt_ticket ticket = rt_job_begin(&app->jobs, RT_JOB_SYMBOLS);
	state->generation = ticket.generation;
	const dd_status status = rt_job_run_input(&app->jobs, ticket, &job->input, cparse_job_work, job);
	if (status != DD_OK)
	{
		rt_input_release(&job->input);
		// A full mailbox means jobs are out, and the next result makes this request again.
		if (status == DD_LIMIT) state->again = true;
		return status;
	}
	state->running = true;
	return DD_OK;
}

bool rt_cparse_settled(void)
{
	rt_app* app = rt_state();
	const rt_cparse_state* state = &app->symbols;
	if (state->again || rt_job_running(&app->jobs, RT_JOB_SYMBOLS)) return false;
	rt_doc* active = rt_docs_active(&app->docs);
	const uint64_t revision = active != NULL ? txt_buffer_revision(rt_doc_buffer(active)) : 0;
	return state->asked_doc == active && state->asked_revision == revision;
}

dd_status rt_cparse_refresh(void)
{
	rt_app* app = rt_state();
	const rt_cparse_state* state = &app->symbols;
	rt_doc* active = rt_docs_active(&app->docs);
	const uint64_t revision = active != NULL ? txt_buffer_revision(rt_doc_buffer(active)) : 0;
	if (state->asked_doc == active && state->asked_revision == revision) return DD_OK;
	return rt_cparse_request();
}

void rt_cparse_job_done(rt_ticket ticket, const dd_block* result)
{
	rt_app* app = rt_state();
	rt_cparse_state* state = &app->symbols;
	state->running = rt_job_running(&app->jobs, RT_JOB_SYMBOLS);
	if (result != NULL && rt_job_is_current(&app->jobs, ticket) && ticket.generation == state->generation)
	{
		replace_overlay(state, result);
		rt_flow_invalidate(RT_INVALID_STATUS);
	}
	else rt_block_free(result);
	// A request that found no free job is made now that this job's input is free.
	if (state->again) (void)rt_cparse_request();
}

void rt_cparse_free(void)
{
	rt_cparse_state* state = &rt_state()->symbols;
	replace_overlay(state, NULL);
	rt_index_worker_free(&state->worker);
}
