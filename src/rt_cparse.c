// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The C and C++ declaration parser behind rt_cparse_file. It reads libdesktop's tokens once, front to back, and keeps the
// declaration it is in. A body is read for its braces and its names only. The overlay job is at the end of the file.
//
// Conditional branches: an #if marks the parser's place, and its #else or #elif goes back there, so two branches that each
// open the same brace open it once. A branch under #if 0 declares nothing.
#include "rt_cparse.h"

#include "rt_app.h"
#include "rt_code.h"
#include "rt_keywords.h"

#include <string.h>

typedef struct cp_token
{
	txt_token at;
	dd_string text;
	rt_keyword keyword;
} cp_token;

/* Where a name was read. */
typedef struct cp_place
{
	uint32_t offset;
	uint32_t line;
	uint32_t column;
} cp_place;

/* The texts of a scope and of a declaration are parts of the source, or lie on the arena; none is ever written again. */
typedef struct cp_scope
{
	dd_string name; /* empty for an anonymous or a transparent scope */
	dd_string typedef_tag;
	rt_symbol_kind kind;
	int32_t depth;       /* the brace depth the body opened at */
	size_t symbol_index; /* the tag's or the function's symbol; SIZE_MAX for none */
	bool is_typedef;
} cp_scope;

/* The declaration being read. */
typedef struct cp_decl
{
	dd_string pending; /* the last name read: what is declared, when nothing after it says otherwise */
	cp_place pending_at;
	dd_string qualifier;
	dd_string tag_name;
	cp_place tag_at;
	rt_symbol_kind tag_kind;
	dd_string func_name;
	dd_string func_qualifier;
	cp_place func_at;
	dd_string alias_name;
	dd_string typedef_tag;
	int32_t token_count;  /* outside parentheses and brackets */
	uint8_t operator_end; /* the bracket that ends operator() or operator[] */
	bool expect_tag_name;
	bool in_base_clause;
	bool is_function;
	bool names_first;  /* the function's name began the declaration: a constructor, or a macro's call */
	bool params_read;  /* past the function's parameters */
	bool params_ended; /* they ended at the token before this one */
	bool old_style;    /* C's parameter declarations between the parameters and the body: K&R's definitions */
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
	bool in_requires;
	bool requires_expr_brace;
	bool after_arrow;
} cp_decl;

/* The brackets around it. */
typedef struct cp_nest
{
	int32_t depth;
	int32_t paren;
	int32_t bracket;
	int32_t angle;
	uint32_t body;      /* the braces open in the body being passed over; 0 outside one */
	size_t body_symbol; /* the function it belongs to; SIZE_MAX for none */
	bool skip_template_params;
	bool after_enum_separator;
	bool after_scope_operator;
} cp_nest;

/* The parser's place, to go back to. */
typedef struct cp_mark
{
	cp_decl d;
	cp_nest n;
	cp_scope* scopes;
	size_t scope_len;
	size_t scope_cap;
} cp_mark;

/* An open #if. */
typedef struct cp_conditional
{
	cp_mark start;    /* at the #if */
	cp_mark previous; /* at the end of the last branch with code */
	bool live;        /* this branch is read */
	bool taken;       /* a branch has been read */
	bool settled;     /* a branch whose condition is 1 has been read, so no later one is */
	bool alternative; /* this branch follows one that was read */
	bool has_code;    /* this branch has code */
	bool has_previous;
} cp_conditional;

typedef struct cp_parser
{
	txt_lexer lex;
	rt_names* names;
	uint32_t file;
	dd_arena* scratch;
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
	cp_conditional* conditionals;
	size_t conditional_len;
	size_t conditional_cap;
	uint32_t dead; /* the open conditionals whose branch is not read */

	dd_string directive;
	int32_t directive_index;

	cp_decl d;
	cp_nest n;
} cp_parser;

static uint32_t cp_max(const uint32_t a, const uint32_t b)
{
	return a > b ? a : b;
}

static bool cp_text_is(const dd_string s, const char* word)
{
	return dd_string_eq(s, dd_string_cstr(word));
}

static bool cp_any_of(const dd_string s, const char* const* words, const size_t count)
{
	for (size_t i = 0; i < count; ++i)
		if (cp_text_is(s, words[i])) return true;
	return false;
}

static bool cp_is_word(const cp_token* t)
{
	return t->at.kind == TXT_TOKEN_WORD;
}

static bool cp_punct_is(const cp_token* t, const char* word)
{
	return t->at.kind == TXT_TOKEN_PUNCT && cp_text_is(t->text, word);
}

static cp_place cp_place_of(const cp_token* t)
{
	return (cp_place){(uint32_t)t->at.offset, t->at.line, t->at.column};
}

static cp_token cp_token_of(const txt_lexer* lexer, const txt_token* at)
{
	cp_token t = {.at = *at, .text = txt_token_text(lexer->text, at)};
	if (at->kind == TXT_TOKEN_WORD) t.keyword = rt_keyword_of(lexer->language, t.text);
	return t;
}

/* The next token of code from a copy of the lexer, which looks ahead. False at a directive and at the end. */
static bool cp_next_code(txt_lexer* ahead, cp_token* token)
{
	txt_token at;
	while (txt_lex_next(ahead, &at))
	{
		if (at.kind == TXT_TOKEN_COMMENT) continue;
		*token = cp_token_of(ahead, &at);
		return !at.in_directive;
	}
	*token = (cp_token){0};
	return false;
}

/* a and b as one text. The arena holds it when both have bytes. */
static dd_string cp_join(cp_parser* p, const dd_string a, const dd_string b)
{
	if (a.len == 0) return b;
	if (b.len == 0) return a;
	uint8_t* joined = dd_arena_alloc(p->scratch, a.len + b.len, 1);
	if (joined == NULL)
	{
		p->failed = true;
		return a;
	}
	memcpy(joined, a.p, a.len);
	memcpy(joined + a.len, b.p, b.len);
	return ld_string_make(joined, a.len + b.len);
}

/* a::b, or the one that is not empty. */
static dd_string cp_qualify(cp_parser* p, const dd_string a, const dd_string b)
{
	if (a.len == 0) return b;
	if (b.len == 0) return a;
	return cp_join(p, cp_join(p, a, dd_string_cstr("::")), b);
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
	if (next < 16) next = 16;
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

static bool cp_scopes_hold(cp_parser* p, cp_scope** scopes, const size_t len, size_t* cap, const size_t want)
{
	while (*cap < want)
	{
		cp_scope* grown = cp_grow(p->scratch, *scopes, len, cap, sizeof(cp_scope), _Alignof(cp_scope));
		if (grown == NULL)
		{
			p->failed = true;
			return false;
		}
		*scopes = grown;
	}
	return true;
}

static void cp_push_scope(cp_parser* p, const dd_string name, const rt_symbol_kind kind, const size_t symbol_index,
                          const bool is_typedef, const dd_string typedef_tag)
{
	if (!cp_scopes_hold(p, &p->scopes, p->scope_len, &p->scope_cap, p->scope_len + 1)) return;
	p->scopes[p->scope_len++] = (cp_scope){name, typedef_tag, kind, p->n.depth, symbol_index, is_typedef};
}

/* Remembers the parser's place in mark, which keeps the storage it has. */
static void cp_mark_set(cp_parser* p, cp_mark* mark)
{
	if (!cp_scopes_hold(p, &mark->scopes, 0, &mark->scope_cap, p->scope_len)) return;
	mark->d = p->d;
	mark->n = p->n;
	mark->scope_len = p->scope_len;
	if (p->scope_len != 0) memcpy(mark->scopes, p->scopes, p->scope_len * sizeof *mark->scopes);
}

static void cp_extend(cp_parser* p, const size_t symbol, const uint32_t line)
{
	if (symbol < p->symbol_len) p->symbols[symbol].end_line = cp_max(p->symbols[symbol].end_line, line);
}

/* Goes back to mark. What the branch left open ends at line. */
static void cp_mark_return(cp_parser* p, const cp_mark* mark, const uint32_t line)
{
	if (p->n.body != 0) cp_extend(p, p->n.body_symbol, line);
	for (size_t i = mark->scope_len; i < p->scope_len; ++i) cp_extend(p, p->scopes[i].symbol_index, line);
	if (!cp_scopes_hold(p, &p->scopes, p->scope_len, &p->scope_cap, mark->scope_len)) return;
	p->d = mark->d;
	p->n = mark->n;
	p->scope_len = mark->scope_len;
	if (mark->scope_len != 0) memcpy(p->scopes, mark->scopes, mark->scope_len * sizeof *p->scopes);
}

static rt_symbol_kind cp_enclosing_kind(const cp_parser* p)
{
	return p->scope_len == 0 ? RT_SYM_UNKNOWN : p->scopes[p->scope_len - 1].kind;
}

static bool cp_in_alternative_branch(const cp_parser* p)
{
	for (size_t i = 0; i < p->conditional_len; ++i)
		if (p->conditionals[i].alternative) return true;
	return false;
}

/* The names of the open scopes joined by "::", then extra. */
static dd_string cp_scope_text(cp_parser* p, const dd_string extra)
{
	size_t len = extra.len;
	for (size_t i = 0; i < p->scope_len; ++i) len += p->scopes[i].name.len + 2;
	uint8_t* text = dd_arena_alloc(p->scratch, len + 1, 1);
	if (text == NULL)
	{
		p->failed = true;
		return ld_string_make(NULL, 0);
	}
	size_t n = 0;
	for (size_t i = 0; i <= p->scope_len; ++i)
	{
		const dd_string part = i < p->scope_len ? p->scopes[i].name : extra;
		if (part.len == 0) continue;
		if (n != 0)
		{
			text[n++] = ':';
			text[n++] = ':';
		}
		memcpy(text + n, part.p, part.len);
		n += part.len;
	}
	return ld_string_make(text, n);
}

static size_t cp_emit(cp_parser* p, const dd_string name, const dd_string extra_scope, const rt_symbol_kind kind,
                      const cp_place at, const uint8_t flags)
{
	if (name.len == 0) return SIZE_MAX;

	rt_symbol s;
	memset(&s, 0, sizeof s);
	s.name = cp_intern(p, name);
	s.scope = cp_intern(p, cp_scope_text(p, extra_scope));
	s.file = p->file;
	s.offset = at.offset;
	s.line = at.line;
	s.end_line = at.line;
	s.column = (uint16_t)(at.column < 65535u ? at.column : 65535u);
	s.kind = (uint8_t)kind;
	s.flags = (uint8_t)(flags | (cp_in_alternative_branch(p) ? RT_SYMBOL_ALTERNATIVE_BRANCH : 0));
	return cp_push_symbol(p, &s);
}

static void cp_reset_declaration(cp_parser* p)
{
	p->d = (cp_decl){0};
}

static void cp_set_pending(cp_parser* p, const dd_string text, const cp_place at)
{
	p->d.pending = text;
	p->d.pending_at = at;
}

/* A parenthesis after one of these is an attribute or an operator, never a parameter list, so it must not name a function. */
static bool cp_is_transparent_call(const dd_string name)
{
	static const char* const words[] = {"alignas",  "alignof", "decltype", "noexcept",     "sizeof", "static_assert",
	                                    "explicit", "throw",   "requires", "if",           "while",  "switch",
	                                    "for",      "return",  "typeof",   "typeof_unqual"};
	static const char* const reserved[] = {"_Alignas", "_Alignof",       "_Atomic",      "_BitInt",
	                                       "_Bool",    "_Complex",       "_Generic",     "_Noreturn",
	                                       "_Pragma",  "_Static_assert", "_Thread_local"};
	if (name.len >= 2 && name.p[0] == '_' && name.p[1] == '_') return true;
	return cp_any_of(name, words, sizeof words / sizeof words[0]) ||
	       cp_any_of(name, reserved, sizeof reserved / sizeof reserved[0]);
}

/* Looks ahead past attributes, alignas/__declspec and 'final' to see whether a tag body ('{' or ':') follows. Stops at once on '('
   unless an attribute or transparent macro precedes it, so `struct Foo create() {}` is never a class definition. */
static bool cp_lookahead_is_tag_definition(txt_lexer la)
{
	int32_t depth = 0;
	int32_t ident_count = 0;
	bool allow_paren = false;
	for (int32_t steps = 0; steps < 32; ++steps)
	{
		cp_token tok;
		if (!cp_next_code(&la, &tok) && !tok.at.in_directive) return false;
		if (tok.at.in_directive) continue;
		if (cp_punct_is(&tok, "["))
		{
			++depth;
			allow_paren = false;
			continue;
		}
		if (cp_punct_is(&tok, "("))
		{
			if (depth == 0 && !allow_paren) return false;
			++depth;
			allow_paren = false;
			continue;
		}
		if (cp_punct_is(&tok, ")") || cp_punct_is(&tok, "]"))
		{
			if (depth > 0) --depth;
			continue;
		}
		if (depth > 0) continue;
		if (cp_punct_is(&tok, "{") || cp_punct_is(&tok, ":")) return true;
		if (cp_punct_is(&tok, ";") || cp_punct_is(&tok, "=") || cp_punct_is(&tok, ",") || cp_punct_is(&tok, "}"))
			return false;
		if (cp_is_word(&tok))
		{
			if (cp_is_transparent_call(tok.text) || tok.keyword == RT_KW_ALIGNAS)
			{
				allow_paren = true;
				continue;
			}
			allow_paren = false;
			if (cp_text_is(tok.text, "final")) continue;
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

/* From here to the brace that closes the one just read, only braces and names matter. symbol's last line is that brace's. */
static void cp_enter_body(cp_parser* p, const size_t symbol)
{
	p->n.body = 1;
	p->n.body_symbol = symbol;
}

static void cp_body_token(cp_parser* p, const txt_token* at)
{
	if (at->kind != TXT_TOKEN_PUNCT || at->length != 1) return;
	const uint8_t c = p->lex.text.p[at->offset];
	if (c == '{') ++p->n.body;
	else if (c == '}' && --p->n.body == 0)
	{
		if (p->n.depth > 0) --p->n.depth;
		cp_extend(p, p->n.body_symbol, at->line);
	}
}

/* The bracket that closes the one just read from the lookahead. False when a directive or the end comes first. */
static bool cp_pass_group(txt_lexer* la)
{
	cp_token t;
	int32_t depth = 1;
	for (int32_t steps = 0; steps < 512 && cp_next_code(la, &t); ++steps)
	{
		if (cp_punct_is(&t, "(") || cp_punct_is(&t, "[")) ++depth;
		else if ((cp_punct_is(&t, ")") || cp_punct_is(&t, "]")) && --depth == 0) return true;
	}
	return false;
}

/* In Result (*callback)(Args) the name is inside the parentheses, not the return type before them, and so it is in
   Result (*find(int key))(Args), which is a function. Looks ahead without consuming tokens: the identifier index still needs
   the parameter and type names. */
static bool cp_pointer_name(cp_parser* p)
{
	txt_lexer la = p->lex;
	cp_token t;
	if (!cp_next_code(&la, &t)) return false;
	/* A calling convention, or the class of a pointer to its member. */
	for (int32_t steps = 0; steps < 8 && (cp_is_word(&t) || cp_punct_is(&t, "::")); ++steps)
		if (t.keyword != RT_KW_NONE || !cp_next_code(&la, &t)) return false;
	if (!cp_punct_is(&t, "*")) return false;
	do
	{
		if (!cp_next_code(&la, &t)) return false;
	} while (cp_punct_is(&t, "*") || t.keyword == RT_KW_CONST || cp_text_is(t.text, "volatile") ||
	         cp_text_is(t.text, "restrict"));
	if (!cp_is_word(&t) || t.keyword != RT_KW_NONE) return false;
	const cp_token name = t;
	if (!cp_next_code(&la, &t)) return false;
	const bool function = cp_punct_is(&t, "(");
	while (cp_punct_is(&t, "[") || (function && cp_punct_is(&t, "(")))
		if (!cp_pass_group(&la) || !cp_next_code(&la, &t)) return false;
	if (!cp_punct_is(&t, ")") || !cp_next_code(&la, &t) || (!cp_punct_is(&t, "(") && !cp_punct_is(&t, "[")))
		return false;

	p->d.tag_kind = RT_SYM_UNKNOWN;
	p->d.qualifier.len = 0;
	cp_set_pending(p, name.text, cp_place_of(&name));
	if (function)
	{
		p->d.is_function = true;
		p->d.func_name = name.text;
		p->d.func_qualifier.len = 0;
		p->d.func_at = cp_place_of(&name);
	}
	else p->d.pointer_declarator = true;
	return true;
}

static void cp_open_paren(cp_parser* p)
{
	if (p->d.is_function || p->d.seen_assign || p->d.pointer_declarator) return;
	if (cp_pointer_name(p)) return;
	if (p->d.pending.len == 0 || p->d.tag_kind != RT_SYM_UNKNOWN) return;

	if (cp_is_transparent_call(p->d.pending))
	{
		p->d.pending.len = 0;
		return;
	}

	p->d.is_function = true;
	p->d.names_first = p->d.token_count == 2;
	p->d.func_name = p->d.pending;
	p->d.func_qualifier = p->d.qualifier;
	p->d.func_at = p->d.pending_at;
}

static void cp_open_brace(cp_parser* p)
{
	const dd_string none = ld_string_make(NULL, 0);
	cp_decl* d = &p->d;
	++p->n.depth;

	/* A requires-expression is neither a function's body nor an initializer. */
	if (d->requires_expr_brace)
	{
		d->requires_expr_brace = false;
		d->in_requires = false;
		cp_enter_body(p, SIZE_MAX);
		return;
	}

	const rt_symbol_kind tag = d->tag_kind;
	if (tag != RT_SYM_UNKNOWN)
	{
		const bool was_typedef = d->is_typedef && tag != RT_SYM_NAMESPACE;
		const dd_string name = d->tag_name;
		const size_t sep = tag != RT_SYM_NAMESPACE ? cp_last_scope_separator(name) : SIZE_MAX;
		const dd_string scope = sep != SIZE_MAX ? ld_string_sub(name, 0, sep) : none;
		const dd_string bare = sep != SIZE_MAX ? ld_string_sub(name, sep + 2, name.len - sep - 2) : name;
		const size_t symbol = cp_emit(p, bare, scope, tag, d->tag_at, RT_SYMBOL_DEFINITION);
		cp_reset_declaration(p);
		cp_push_scope(p, name, tag, symbol, was_typedef, bare);
		p->n.after_enum_separator = tag == RT_SYM_ENUM;
		return;
	}

	/* 'extern "C" { ... }' declares into the enclosing scope, so the scope it opens has no name. */
	if (d->extern_linkage && cp_text_is(d->pending, "extern"))
	{
		cp_reset_declaration(p);
		cp_push_scope(p, none, RT_SYM_UNKNOWN, SIZE_MAX, false, none);
		return;
	}

	if (d->is_function)
	{
		if (d->in_ctor_initializers && d->expect_initializer)
		{
			d->expect_initializer = false;
			cp_enter_body(p, SIZE_MAX);
			return;
		}
		const size_t symbol = cp_emit(p, d->func_name, d->func_qualifier, RT_SYM_FUNCTION, d->func_at,
		                              RT_SYMBOL_DEFINITION);
		cp_reset_declaration(p);
		cp_enter_body(p, symbol);
		return;
	}

	/* An initializer's declaration still ends at its ';'. A brace that initializes nothing, as a function's catch does, ends
	   whatever led to it. */
	if (d->pending.len == 0 && !d->seen_assign) cp_reset_declaration(p);
	else d->seen_assign = true;
	cp_enter_body(p, SIZE_MAX);
}

static void cp_close_brace(cp_parser* p, const uint32_t brace_line)
{
	if (p->n.depth > 0) --p->n.depth;

	bool restore_typedef = false;
	bool tag = false;
	dd_string typedef_tag = {0};
	while (p->scope_len != 0 && p->scopes[p->scope_len - 1].depth > p->n.depth)
	{
		const cp_scope* scope = &p->scopes[p->scope_len - 1];
		cp_extend(p, scope->symbol_index, brace_line);
		tag = scope->kind != RT_SYM_UNKNOWN && scope->kind != RT_SYM_NAMESPACE;
		if (scope->is_typedef)
		{
			restore_typedef = true;
			typedef_tag = scope->typedef_tag;
		}
		--p->scope_len;
	}

	p->n.after_enum_separator = cp_enclosing_kind(p) == RT_SYM_ENUM;
	cp_reset_declaration(p);
	p->d.token_count = tag ? 1 : 0; /* the body is the type of what follows it */
	p->d.is_typedef = restore_typedef;
	p->d.typedef_tag = typedef_tag;
}

static void cp_emit_declaration(cp_parser* p)
{
	const cp_decl* d = &p->d;
	const dd_string none = ld_string_make(NULL, 0);
	if (d->is_function && d->func_name.len != 0)
		cp_emit(p, d->func_name, d->func_qualifier, d->is_typedef ? RT_SYM_TYPE_ALIAS : RT_SYM_FUNCTION, d->func_at,
		        d->is_typedef ? RT_SYMBOL_DEFINITION : 0);
	else if (d->is_concept && d->alias_name.len != 0)
		cp_emit(p, d->alias_name, none, RT_SYM_CONCEPT, d->pending_at, RT_SYMBOL_DEFINITION);
	else if (d->is_using && d->seen_assign && d->alias_name.len != 0)
		cp_emit(p, d->alias_name, none, RT_SYM_TYPE_ALIAS, d->pending_at, RT_SYMBOL_DEFINITION);
	else if (d->is_typedef && d->pending.len != 0)
	{
		/* `typedef struct Foo { ... } Foo;` has declared Foo; `typedef struct { ... } Bar;` has not declared Bar. */
		if (d->typedef_tag.len == 0 || !dd_string_eq(d->pending, d->typedef_tag))
			cp_emit(p, d->pending, none, RT_SYM_TYPE_ALIAS, d->pending_at, RT_SYMBOL_DEFINITION);
	}
	else if (!d->is_using && !d->is_typedef && d->tag_kind == RT_SYM_UNKNOWN && d->pending.len != 0 &&
	         d->token_count >= 2 && cp_enclosing_kind(p) != RT_SYM_ENUM)
		cp_emit(p, d->pending, d->qualifier, RT_SYM_VARIABLE, d->pending_at, 0);
}

static void cp_end_declaration(cp_parser* p)
{
	cp_emit_declaration(p);
	cp_reset_declaration(p);
}

/* A comma between declarators, which share their specifiers. After an initializer C++ may still be inside a template's
   arguments (`a = b<c, d>()`), so only C goes on there. */
static void cp_next_declarator(cp_parser* p)
{
	const cp_decl* d = &p->d;
	if (d->token_count < 3 || d->is_using || d->is_concept || d->tag_kind != RT_SYM_UNKNOWN) return;
	if (d->seen_assign && p->lex.language != TXT_LANG_C) return;
	cp_emit_declaration(p);
	const bool is_typedef = d->is_typedef;
	const dd_string typedef_tag = d->typedef_tag;
	cp_reset_declaration(p);
	p->d.token_count = 2;
	p->d.is_typedef = is_typedef;
	p->d.typedef_tag = typedef_tag;
}

static void cp_expect_tag(cp_parser* p, const rt_symbol_kind kind)
{
	p->d.tag_kind = kind;
	p->d.expect_tag_name = true;
}

static void cp_keyword_token(cp_parser* p, const cp_token* t)
{
	cp_decl* d = &p->d;
	switch (t->keyword)
	{
	case RT_KW_NAMESPACE: cp_expect_tag(p, RT_SYM_NAMESPACE); break;
	case RT_KW_CLASS:
		if (d->tag_kind != RT_SYM_ENUM) cp_expect_tag(p, RT_SYM_CLASS); /* 'enum class' keeps the enum kind */
		break;
	case RT_KW_STRUCT:
		if (d->tag_kind != RT_SYM_ENUM) cp_expect_tag(p, RT_SYM_STRUCT);
		break;
	case RT_KW_UNION: cp_expect_tag(p, RT_SYM_UNION); break;
	case RT_KW_ENUM: cp_expect_tag(p, RT_SYM_ENUM); break;
	case RT_KW_TEMPLATE: p->n.skip_template_params = true; break;
	case RT_KW_OPERATOR:
		cp_set_pending(p, t->text, cp_place_of(t));
		d->operator_pending = true;
		break;
	case RT_KW_USING: d->is_using = true; break;
	case RT_KW_TYPEDEF: d->is_typedef = true; break;
	case RT_KW_CONCEPT: d->is_concept = true; break;
	case RT_KW_PUBLIC:
	case RT_KW_PRIVATE:
	case RT_KW_PROTECTED: d->access_specifier = true; break;
	case RT_KW_EXTERN: cp_set_pending(p, t->text, cp_place_of(t)); break;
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
static bool cp_starts_declaration(const cp_token* t, const bool after_arrow)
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

/* t is the first token after a function's parameters. Whether C's old parameter declarations begin at it: the body's brace then
   follows a ';', as it does nowhere else. */
static bool cp_is_old_style(const cp_parser* p, const cp_token* t)
{
	if (p->lex.language != TXT_LANG_C || !cp_is_word(t) || cp_is_transparent_call(t->text)) return false;
	txt_lexer la = p->lex;
	cp_token next;
	bool semicolon = false;
	for (int32_t steps = 0; steps < 512 && cp_next_code(&la, &next); ++steps)
	{
		if (cp_punct_is(&next, "{")) return semicolon;
		if (cp_punct_is(&next, "=") || cp_punct_is(&next, "}")) return false;
		semicolon = cp_punct_is(&next, ";");
	}
	return false;
}

/* t is the first token after what may be a function's parameters. Whether they were a macro's arguments, and the macro's line ends
   there without a ';': `DECLARE_THING(name)` and then a declaration on the next line. */
static bool cp_is_macro_call(const cp_parser* p, const cp_token* t)
{
	static const char* const trailing[] = {"const",    "noexcept", "override", "final",  "volatile",
	                                       "requires", "try",      "throw",    "mutable"};
	if (!p->d.names_first || !cp_is_word(t) || !t->at.first_on_line ||
	    cp_any_of(t->text, trailing, sizeof trailing / sizeof trailing[0]))
		return false;
	txt_lexer la = p->lex;
	cp_token next;
	if (!cp_next_code(&la, &next)) return false;
	/* An attribute: it begins the next declaration when a word follows it, and ends this one otherwise. */
	if (cp_is_transparent_call(t->text))
	{
		int32_t depth = 0;
		do
		{
			if (cp_punct_is(&next, "(")) ++depth;
			else if (cp_punct_is(&next, ")")) --depth;
			else if (depth == 0) break;
		} while (cp_next_code(&la, &next));
		return cp_is_word(&next) && !cp_any_of(next.text, trailing, sizeof trailing / sizeof trailing[0]);
	}
	return !cp_punct_is(&next, "{") && !cp_punct_is(&next, ";") && !cp_punct_is(&next, ":");
}

static void cp_identifier_token(cp_parser* p, const cp_token* t, const bool after_scope)
{
	cp_decl* d = &p->d;
	const dd_string id = t->text;
	if (p->n.paren > 0 || p->n.bracket > 0 || p->n.angle > 0 || d->seen_assign) return;

	if (d->operator_pending)
	{
		/* operator new, operator""_suffix, operator std::string */
		const uint8_t last = d->pending.p[d->pending.len - 1];
		if (last != ':' && last != '"') d->pending = cp_join(p, d->pending, dd_string_cstr(" "));
		d->pending = cp_join(p, d->pending, id);
		d->operator_pending = false;
		return;
	}

	if (t->keyword != RT_KW_NONE)
	{
		if (t->keyword == RT_KW_REQUIRES)
		{
			if (d->in_requires) d->requires_expr_brace = true;
			else d->in_requires = true;
			return;
		}
		/* A declaration-starting keyword after a macro call that never ends (HWY_BEFORE_NAMESPACE(), JXL_FIELDS_NAME(...))
		   starts a fresh declaration rather than being swallowed. */
		if (d->is_function && cp_starts_declaration(t, d->after_arrow))
		{
			cp_reset_declaration(p);
			cp_keyword_token(p, t);
			return;
		}
		if (!d->is_function) cp_keyword_token(p, t);
		d->after_arrow = false;
		return;
	}

	d->after_arrow = false;
	if (d->in_base_clause) return;

	/* Attribute, alignment and declspec calls (struct __declspec(dllexport) Foo) come before tag names. */
	if (cp_is_transparent_call(id)) return;

	if (d->expect_tag_name)
	{
		if (d->tag_name.len == 0) d->tag_at = cp_place_of(t);
		d->tag_name = cp_join(p, d->tag_name, id);
		d->expect_tag_name = false;
		cp_set_pending(p, id, cp_place_of(t));
		return;
	}

	if (d->tag_kind != RT_SYM_UNKNOWN && d->tag_kind != RT_SYM_NAMESPACE)
	{
		if (cp_text_is(id, "final") && (d->tag_kind == RT_SYM_CLASS || d->tag_kind == RT_SYM_STRUCT))
		{
			txt_lexer la = p->lex;
			cp_token next;
			if (cp_next_code(&la, &next) && (cp_punct_is(&next, "{") || cp_punct_is(&next, ":"))) return;
		}

		/* An export macro between 'class' and the name (class MY_API Foo {): when a tag body follows, this token is the name. */
		if (cp_lookahead_is_tag_definition(p->lex))
		{
			d->tag_name = id;
			d->tag_at = cp_place_of(t);
			cp_set_pending(p, id, cp_place_of(t));
			return;
		}

		/* A second name declares an object or a function of the tag's type. */
		d->tag_kind = RT_SYM_UNKNOWN;
	}

	if ((d->is_using || d->is_concept) && d->alias_name.len == 0) d->alias_name = id;

	if (d->pending_tilde)
	{
		d->pending = cp_join(p, dd_string_cstr("~"), id);
		d->pending_tilde = false;
		return;
	}

	/* 'std::vector<T> f()' declares f, not std::f */
	if (!after_scope) d->qualifier.len = 0;

	cp_set_pending(p, id, cp_place_of(t));

	/* An enumerator is the first name after '{' or ',' */
	if (cp_enclosing_kind(p) == RT_SYM_ENUM && p->n.after_enum_separator)
	{
		cp_emit(p, id, ld_string_make(NULL, 0), RT_SYM_ENUMERATOR, cp_place_of(t), RT_SYMBOL_DEFINITION);
		p->n.after_enum_separator = false;
	}
}

/* 'operator' takes the punctuation after it as part of its name. */
static void cp_operator_token(cp_parser* p, const cp_token* t)
{
	cp_decl* d = &p->d;
	if (d->operator_end != 0)
	{
		if (t->text.p[0] == d->operator_end)
		{
			d->operator_end = 0;
			d->operator_pending = false;
		}
		return;
	}
	if (cp_punct_is(t, "(") || cp_punct_is(t, "["))
	{
		const bool paren = t->text.p[0] == '(';
		d->pending = cp_join(p, d->pending, dd_string_cstr(paren ? "()" : "[]"));
		d->operator_end = paren ? ')' : ']';
		return;
	}
	d->pending = cp_join(p, d->pending, t->text);
	d->operator_pending = false;
}

static void cp_scope_operator(cp_parser* p)
{
	cp_decl* d = &p->d;
	const dd_string colons = dd_string_cstr("::");
	if (d->in_base_clause) return;
	if (d->expect_tag_name || (d->tag_kind != RT_SYM_UNKNOWN && d->tag_name.len != 0))
	{
		d->tag_name = cp_join(p, d->tag_name, colons);
		d->expect_tag_name = true;
	}
	else if (d->pending.len > 9 && memcmp(d->pending.p, "operator ", 9) == 0)
	{
		d->pending = cp_join(p, d->pending, colons);
		d->operator_pending = true;
	}
	else if (d->pending.len != 0)
	{
		d->qualifier = cp_qualify(p, d->qualifier, d->pending);
		d->pending.len = 0;
		p->n.after_scope_operator = true;
	}
}

static void cp_punct_token(cp_parser* p, const cp_token* t)
{
	cp_decl* d = &p->d;
	cp_nest* n = &p->n;
	const dd_string s = t->text;

	if (d->operator_pending)
	{
		cp_operator_token(p, t);
		return;
	}

	if (cp_text_is(s, "("))
	{
		if (n->paren == 0 && n->bracket == 0 && n->angle == 0) cp_open_paren(p);
		++n->paren;
		return;
	}
	if (cp_text_is(s, ")"))
	{
		if (n->paren > 0) --n->paren;
		if (n->paren != 0 || n->bracket != 0 || n->angle != 0) return;
		if (d->in_ctor_initializers) d->expect_initializer = false;
		if (d->is_function && !d->params_read)
		{
			d->params_read = true;
			d->params_ended = true;
		}
		return;
	}
	if (cp_text_is(s, "["))
	{
		++n->bracket;
		return;
	}
	if (cp_text_is(s, "]"))
	{
		if (n->bracket > 0) --n->bracket;
		return;
	}
	if (n->paren > 0 || n->bracket > 0) return;

	/* No template's parameters or arguments go past these: what looked like one was a comparison, or is half typed. */
	if (cp_text_is(s, ";") || cp_text_is(s, "}"))
	{
		n->angle = 0;
		n->skip_template_params = false;
		if (s.p[0] == ';') cp_end_declaration(p);
		else cp_close_brace(p, t->at.line);
		return;
	}

	if (cp_text_is(s, "<") && p->lex.language != TXT_LANG_C &&
	    (n->skip_template_params || (!d->seen_assign && !d->is_function && d->pending.len != 0)))
	{
		++n->angle;
		return;
	}
	if (n->angle > 0)
	{
		if (cp_text_is(s, ">") && --n->angle == 0) n->skip_template_params = false;
		else if (cp_text_is(s, "{"))
		{
			++n->depth;
			cp_enter_body(p, SIZE_MAX);
		}
		return;
	}

	if (cp_text_is(s, "{"))
	{
		cp_open_brace(p);
		return;
	}

	if (cp_text_is(s, ","))
	{
		if (cp_enclosing_kind(p) == RT_SYM_ENUM)
		{
			n->after_enum_separator = true;
			d->seen_assign = false;
		}
		else if (d->in_ctor_initializers) d->expect_initializer = true;
		else cp_next_declarator(p);
		return;
	}

	/* The initializer cannot rename its declaration or introduce a scope qualifier. */
	if (d->seen_assign) return;

	if (cp_text_is(s, "->")) d->after_arrow = true;
	else if (cp_text_is(s, "::")) cp_scope_operator(p);
	else if (cp_text_is(s, "=")) d->seen_assign = true;
	else if (cp_text_is(s, ":"))
	{
		if (d->access_specifier) cp_reset_declaration(p);
		else if (d->is_function)
		{
			d->in_ctor_initializers = true;
			d->expect_initializer = true;
		}
		else if (d->tag_kind != RT_SYM_UNKNOWN) d->in_base_clause = true;
	}
	else if (cp_text_is(s, "~"))
	{
		d->pending_tilde = true;
		d->pending_at = cp_place_of(t);
	}
	/* operator>> is two tokens, as the end of two templates is. */
	else if (cp_text_is(s, ">") && cp_text_is(d->pending, "operator>") && p->lex.text.p[t->at.offset - 1] == '>')
		d->pending = cp_join(p, d->pending, s);
}

static void cp_code_token(cp_parser* p, const cp_token* t)
{
	if (p->n.body != 0)
	{
		cp_body_token(p, &t->at);
		return;
	}
	if (p->d.old_style && !cp_punct_is(t, "{")) return;
	if (p->d.params_ended)
	{
		p->d.params_ended = false;
		p->d.old_style = cp_is_old_style(p, t);
		if (p->d.old_style) return;
		if (cp_is_macro_call(p, t)) cp_reset_declaration(p);
	}

	if (p->n.paren == 0 && p->n.bracket == 0) ++p->d.token_count;

	/* Only the name directly after '::' inherits the qualifier */
	const bool after_scope = p->n.after_scope_operator;
	p->n.after_scope_operator = false;

	if (cp_is_word(t)) cp_identifier_token(p, t, after_scope);
	else if (t->at.kind == TXT_TOKEN_PUNCT) cp_punct_token(p, t);
	else if (t->at.kind == TXT_TOKEN_STRING)
	{
		if (p->d.operator_pending) p->d.pending = cp_join(p, p->d.pending, t->text);
		else if (cp_text_is(p->d.pending, "extern")) p->d.extern_linkage = true;
	}
}

typedef enum cp_condition
{
	CP_CONDITION_FALSE,
	CP_CONDITION_TRUE,
	CP_CONDITION_UNKNOWN,
} cp_condition;

/* What the condition after an #if or an #elif says of itself: 0 and 1 are known, a macro is not. */
static cp_condition cp_read_condition(txt_lexer la)
{
	cp_token t;
	(void)cp_next_code(&la, &t);
	const bool zero = cp_text_is(t.text, "0");
	if (!t.at.in_directive || (!zero && !cp_text_is(t.text, "1"))) return CP_CONDITION_UNKNOWN;
	(void)cp_next_code(&la, &t);
	const bool alone = !t.at.in_directive || cp_punct_is(&t, "#");
	if (zero) return alone || cp_punct_is(&t, "&&") ? CP_CONDITION_FALSE : CP_CONDITION_UNKNOWN;
	return alone || cp_punct_is(&t, "||") ? CP_CONDITION_TRUE : CP_CONDITION_UNKNOWN;
}

static void cp_begin_conditional(cp_parser* p, const cp_condition condition)
{
	if (p->conditional_len == p->conditional_cap)
	{
		cp_conditional* grown = cp_grow(p->scratch, p->conditionals, p->conditional_len, &p->conditional_cap,
		                                sizeof(cp_conditional), _Alignof(cp_conditional));
		if (grown == NULL)
		{
			p->failed = true;
			return;
		}
		p->conditionals = grown;
	}
	cp_conditional* c = &p->conditionals[p->conditional_len++];
	const bool reachable = p->dead == 0;
	c->live = reachable && condition != CP_CONDITION_FALSE;
	c->settled = !reachable || condition == CP_CONDITION_TRUE;
	c->taken = c->live;
	c->alternative = false;
	c->has_code = false;
	c->has_previous = false;
	if (reachable) cp_mark_set(p, &c->start);
	if (!c->live) ++p->dead;
}

static void cp_leave_branch(cp_parser* p, cp_conditional* c)
{
	if (!c->live) --p->dead;
	else if (c->has_code)
	{
		cp_mark_set(p, &c->previous);
		c->has_previous = true;
	}
}

static void cp_next_branch(cp_parser* p, const cp_condition condition, const uint32_t line)
{
	if (p->conditional_len == 0) return;
	cp_conditional* c = &p->conditionals[p->conditional_len - 1];
	cp_leave_branch(p, c);
	c->live = !c->settled && condition != CP_CONDITION_FALSE;
	c->has_code = false;
	if (!c->live)
	{
		++p->dead;
		return;
	}
	if (c->taken) cp_mark_return(p, &c->start, line);
	c->alternative = c->taken;
	c->taken = true;
	c->settled = condition == CP_CONDITION_TRUE;
}

/* The code after the #endif goes on from the last branch that had any: an #else may hold only an #error. */
static void cp_end_conditional(cp_parser* p, const uint32_t line)
{
	if (p->conditional_len == 0) return;
	cp_conditional* c = &p->conditionals[p->conditional_len - 1];
	cp_leave_branch(p, c);
	if (c->has_previous && !c->has_code) cp_mark_return(p, &c->previous, line);
	--p->conditional_len;
	if (p->conditional_len != 0 && (c->has_code || c->has_previous))
		p->conditionals[p->conditional_len - 1].has_code = true;
}

/* first is whether only comments come before t on its line. */
static void cp_directive_token(cp_parser* p, const cp_token* t, const bool first)
{
	if (first && cp_punct_is(t, "#"))
	{
		p->directive = ld_string_make(NULL, 0);
		p->directive_index = 0;
		return;
	}

	if (++p->directive_index == 1)
	{
		p->directive = t->text;
		const uint32_t line = t->at.line;
		if (cp_text_is(t->text, "if")) cp_begin_conditional(p, cp_read_condition(p->lex));
		else if (cp_text_is(t->text, "ifdef") || cp_text_is(t->text, "ifndef"))
			cp_begin_conditional(p, CP_CONDITION_UNKNOWN);
		else if (cp_text_is(t->text, "elif")) cp_next_branch(p, cp_read_condition(p->lex), line);
		else if (cp_text_is(t->text, "elifdef") || cp_text_is(t->text, "elifndef"))
			cp_next_branch(p, CP_CONDITION_UNKNOWN, line);
		else if (cp_text_is(t->text, "else")) cp_next_branch(p, CP_CONDITION_TRUE, line);
		else if (cp_text_is(t->text, "endif")) cp_end_conditional(p, line);
		return;
	}
	if (p->directive_index != 2 || p->dead != 0) return;

	/* The name is the only part of a macro worth indexing; its body is opaque. */
	if (cp_text_is(p->directive, "define") && cp_is_word(t))
		cp_emit(p, t->text, ld_string_make(NULL, 0), RT_SYM_MACRO, cp_place_of(t), RT_SYMBOL_DEFINITION);
	else if (cp_text_is(p->directive, "include") && t->at.kind == TXT_TOKEN_STRING && t->text.len > 2)
		cp_push_include(p, cp_intern(p, ld_string_sub(t->text, 1, t->text.len - 2)), t->at.line, t->text.p[0] == '<');
}

static void cp_run(cp_parser* p)
{
	uint32_t last_line = 0;
	uint32_t code_line = UINT32_MAX;
	txt_token at;
	while (txt_lex_next(&p->lex, &at))
	{
		last_line = at.line;
		if (at.kind == TXT_TOKEN_COMMENT) continue;
		const cp_token t = cp_token_of(&p->lex, &at);
		const bool first = at.line != code_line;
		code_line = at.line;

		if (at.in_directive) cp_directive_token(p, &t, first);
		else if (p->dead == 0)
		{
			if (p->conditional_len != 0) p->conditionals[p->conditional_len - 1].has_code = true;
			cp_code_token(p, &t);
		}
	}

	/* What a half-typed file leaves open ends with the file. */
	if (p->n.body != 0) cp_extend(p, p->n.body_symbol, last_line);
	for (size_t i = 0; i < p->scope_len; ++i) cp_extend(p, p->scopes[i].symbol_index, last_line);
}

dd_status rt_cparse_file(const dd_string text, const txt_language language, const uint32_t file, rt_names* names,
                         dd_arena* scratch, dd_arena* store, rt_parsed_file* out)
{
	if (out == NULL) return DD_INVALID_ARGUMENT;
	*out = (rt_parsed_file){0};
	if (names == NULL || scratch == NULL || store == NULL) return DD_INVALID_ARGUMENT;

	cp_parser p;
	memset(&p, 0, sizeof p);
	txt_lex_init(&p.lex, language, 0, text);
	p.names = names;
	p.file = file;
	p.scratch = scratch;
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
		if (rt_doc_text_copy(doc, RT_INDEX_MAX_FILE_BYTES, &arena, &text) != DD_OK)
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
