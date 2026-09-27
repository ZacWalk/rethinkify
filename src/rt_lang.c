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

static bool is_text(const dd_string s, const char* text)
{
	const size_t n = strlen(text);
	return s.len == n && (n == 0 || memcmp(s.p, text, n) == 0);
}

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

static bool word_in(const dd_string word, const dd_string* words, const size_t count)
{
	for (size_t i = 0; i < count; ++i)
		if (dd_string_eq(word, words[i])) return true;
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
// The tokens the parsers read
// ---------------------------------------------------------------------------------------------------------------------

typedef enum lang_kind
{
	LT_END,
	LT_WORD,
	LT_STRING,
	LT_PUNCT,
	LT_HOLE,
	LT_OTHER,
} lang_kind;

typedef struct lang_tok
{
	dd_string text;
	uint32_t offset;
	uint32_t line;
	uint32_t col;
	lang_kind kind;
	bool first;         // the first token of its line
	bool directive;     // on the line of a preprocessor directive
	bool continued;     // the rest of a string that began on an earlier line
	bool after_comment; // a comment lies between it and the token before
} lang_tok;

static lang_kind kind_of(const txt_token* t)
{
	if (t->kind == TXT_TOKEN_WORD) return LT_WORD;
	if (t->kind == TXT_TOKEN_STRING) return LT_STRING;
	if (t->kind == TXT_TOKEN_PUNCT) return LT_PUNCT;
	if (t->kind == TXT_TOKEN_HOLE) return LT_HOLE;
	return LT_OTHER;
}

// The next token that is no comment; LT_END after the last.
static lang_tok lang_next(txt_lexer* lex)
{
	lang_tok out;
	txt_token t;
	memset(&out, 0, sizeof out);
	while (txt_lex_next(lex, &t))
	{
		if (t.kind == TXT_TOKEN_COMMENT)
		{
			out.after_comment = true;
			continue;
		}
		out.text = txt_token_text(lex->text, &t);
		out.offset = (uint32_t)t.offset;
		out.line = t.line;
		out.col = t.column;
		out.kind = kind_of(&t);
		out.first = t.first_on_line;
		out.directive = t.in_directive;
		out.continued = t.continued;
		return out;
	}
	out.offset = (uint32_t)lex->text.len;
	out.line = lex->line;
	return out;
}

static bool is_punct(const lang_tok* t, const char* text)
{
	return t->kind == LT_PUNCT && is_text(t->text, text);
}

static bool is_word(const lang_tok* t, const char* text)
{
	return t->kind == LT_WORD && is_text(t->text, text);
}

// Skips the braced body whose '{' has just been read, and returns the token that closes it.
static lang_tok skip_body(txt_lexer* lex)
{
	int32_t depth = 1;
	for (;;)
	{
		const lang_tok t = lang_next(lex);
		if (t.kind == LT_END) return t;
		if (is_punct(&t, "{")) ++depth;
		else if (is_punct(&t, "}") && --depth == 0) return t;
	}
}

// The length of the mark before a name that is not part of it: C#'s @class, Rust's r#type and JavaScript's #field.
static size_t mark_of(const dd_string word)
{
	if (word.len > 1 && (word.p[0] == '@' || word.p[0] == '#')) return 1;
	return word.len > 2 && word.p[0] == 'r' && word.p[1] == '#' ? 2 : 0;
}

// A string's text between its quotes, or nothing when it is only part of one.
static dd_string unquoted(const dd_string s)
{
	if (s.len < 2 || s.p[0] != s.p[s.len - 1]) return ld_string_make(NULL, 0);
	return ld_string_sub(s, 1, s.len - 2);
}

// ---------------------------------------------------------------------------------------------------------------------
// The symbols, and the scopes they are in
// ---------------------------------------------------------------------------------------------------------------------

typedef struct lang_scope
{
	uint32_t name; // the scope's name, its offset in the context's pool
	uint32_t len;
	size_t sym;     // the symbol the scope declares, or lang_npos
	int32_t indent; // Python: the indentation of the line that opened it; TypeScript: what the scope holds
} lang_scope;

typedef struct lang_ctx
{
	dd_arena* scratch;
	rt_names* names;
	uint32_t file;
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

static size_t emit(lang_ctx* c, const dd_string scope, const dd_string name, const rt_symbol_kind kind,
                   const lang_tok tok, const bool is_def)
{
	const size_t mark = mark_of(name);
	if (name.len == mark) return lang_npos;
	rt_symbol s;
	memset(&s, 0, sizeof s);
	s.name = rt_names_id(c->names, ld_string_sub(name, mark, name.len - mark));
	s.scope = rt_names_id(c->names, scope);
	s.file = c->file;
	s.offset = tok.offset + (uint32_t)mark;
	s.line = tok.line;
	s.end_line = tok.line;
	s.column = tok.col + mark > UINT16_MAX ? UINT16_MAX : (uint16_t)(tok.col + mark);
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

static void scope_push(lang_ctx* c, const dd_string text, const size_t sym, const int32_t indent)
{
	const size_t mark = mark_of(text);
	const dd_string name = ld_string_sub(text, mark, text.len - mark);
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

// The line a symbol's body or statement ends on.
static void set_end(lang_ctx* c, const size_t idx, const uint32_t line)
{
	if (idx >= c->symbols.len / sizeof(rt_symbol)) return;
	rt_symbol* s = sym_at(c, idx);
	s->end_line = s->line > line ? s->line : line;
}

// A brace that closes a scope at line: the scope's symbol ends there.
static void close_brace(lang_ctx* c, const uint32_t line)
{
	if (c->scopes.len == 0) return;
	set_end(c, scope_at(c, c->scopes.len / sizeof(lang_scope) - 1)->sym, line);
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
	txt_lexer lex;
	rt_symbol_kind pending;
	bool in_impl;
	bool in_use;
	bool in_extern;
	bool expect_name;
	bool saw_where; // the bounds of an impl, which name no target
	bool saw_as;    // the name a use renames its path to
	bool saw_assign;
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
	s->in_extern = false;
	s->expect_name = false;
	s->saw_where = false;
	s->saw_as = false;
	s->saw_assign = false;
	memset(&s->name_tok, 0, sizeof s->name_tok);
	s->impl_target = ld_string_make(NULL, 0);
	s->use_path.len = 0;
	s->angle = 0;
}

static size_t rust_emit(lang_ctx* c, const rust_state* s, const bool is_def)
{
	if (is_text(s->name_tok.text, "_")) return lang_npos;
	return emit_in(c, ld_string_make(NULL, 0), "::", s->name_tok.text, s->pending, s->name_tok, is_def);
}

static void rust_use(lang_ctx* c, rust_state* s)
{
	dd_string path = list_text(&s->use_path);
	if (path.len >= 2 && path.p[path.len - 1] == ':') path.len -= 2;
	if (path.len != 0) include_push(c, path, s->use_line, false);
}

static void rust_open(lang_ctx* c, rust_state* s)
{
	if (s->in_use) rust_use(c, s);
	else if (s->in_impl)
	{
		scope_push(c, s->impl_target, lang_npos, 0);
		rust_reset(s);
		return;
	}
	else if (s->pending == RT_SYM_MODULE || s->pending == RT_SYM_TRAIT)
	{
		const size_t idx = rust_emit(c, s, true);
		scope_push(c, s->name_tok.text, idx, 0);
		rust_reset(s);
		return;
	}
	else if (s->pending == RT_SYM_VARIABLE || s->pending == RT_SYM_TYPE_ALIAS)
	{
		// A value, whose item goes on to its semicolon.
		(void)skip_body(&s->lex);
		return;
	}
	else if (s->pending != RT_SYM_UNKNOWN)
	{
		const size_t idx = rust_emit(c, s, true);
		set_end(c, idx, skip_body(&s->lex).line);
		rust_reset(s);
		return;
	}
	else if (s->in_extern)
	{
		scope_push(c, ld_string_make(NULL, 0), lang_npos, 0);
		rust_reset(s);
		return;
	}
	(void)skip_body(&s->lex);
	rust_reset(s);
}

static void rust_semicolon(lang_ctx* c, rust_state* s, const uint32_t line)
{
	if (s->in_use) rust_use(c, s);
	else if (s->pending == RT_SYM_MODULE && s->name_tok.text.len != 0)
	{
		rust_emit(c, s, false);
		include_push(c, s->name_tok.text, s->name_tok.line, true);
	}
	else if (s->pending != RT_SYM_UNKNOWN)
	{
		const bool is_def = s->pending != RT_SYM_FUNCTION;
		set_end(c, rust_emit(c, s, is_def), line);
	}
	rust_reset(s);
}

static void rust_punct(lang_ctx* c, rust_state* s, const lang_tok t)
{
	const dd_string p = t.text;
	if (is_text(p, "(")) ++s->paren;
	else if (is_text(p, ")")) s->paren -= s->paren > 0;
	else if (is_text(p, "[")) ++s->bracket;
	else if (is_text(p, "]")) s->bracket -= s->bracket > 0;
	else if (s->paren > 0 || s->bracket > 0) return;
	else if (is_text(p, "}"))
	{
		close_brace(c, t.line);
		rust_reset(s);
	}
	else if (is_text(p, ";")) rust_semicolon(c, s, t.line);
	else if (is_text(p, "{") && s->angle > 0) (void)skip_body(&s->lex);
	else if (is_text(p, "{")) rust_open(c, s);
	else if (is_text(p, "<") && !s->saw_assign && (s->in_impl || s->pending != RT_SYM_UNKNOWN)) ++s->angle;
	else if (is_text(p, ">") && s->angle > 0) --s->angle;
	else if (s->angle > 0) return;
	else if (is_text(p, "=")) s->saw_assign = true;
	else if (is_text(p, "::") && s->in_use && s->use_path.len != 0 && !list_append(c->scratch, &s->use_path, p))
		c->failed = true;
}

static bool rust_expect(rust_state* s, const lang_tok t, const char* word, const rt_symbol_kind kind)
{
	if (!is_text(t.text, word)) return false;
	s->pending = kind;
	s->expect_name = true;
	return true;
}

static void rust_word(lang_ctx* c, rust_state* s, const lang_tok t)
{
	if (s->in_use)
	{
		if (is_text(t.text, "as")) s->saw_as = true;
		else if (!s->saw_as && !list_append(c->scratch, &s->use_path, t.text)) c->failed = true;
		return;
	}
	if (s->in_impl)
	{
		static const dd_string no_target[] = {DD_STR("const"), DD_STR("dyn"),  DD_STR("mut"),  DD_STR("unsafe"),
		                                      DD_STR("crate"), DD_STR("self"), DD_STR("super")};
		if (is_text(t.text, "for")) s->impl_target = ld_string_make(NULL, 0);
		else if (is_text(t.text, "where")) s->saw_where = true;
		else if (!s->saw_where && !word_in(t.text, no_target, LANG_COUNT(no_target))) s->impl_target = t.text;
		return;
	}
	if (s->expect_name && s->pending == RT_SYM_VARIABLE)
	{
		// `static mut X`, and `const` before a function: `const unsafe extern "C" fn f`.
		if (is_text(t.text, "mut") || is_text(t.text, "unsafe") || is_text(t.text, "async") ||
		    is_text(t.text, "extern") || rust_expect(s, t, "fn", RT_SYM_FUNCTION))
			return;
	}
	if (s->expect_name)
	{
		s->name_tok = t;
		s->expect_name = false;
		return;
	}
	if (s->pending != RT_SYM_UNKNOWN) return;
	if (rust_expect(s, t, "fn", RT_SYM_FUNCTION) || rust_expect(s, t, "struct", RT_SYM_STRUCT) ||
	    rust_expect(s, t, "enum", RT_SYM_ENUM) || rust_expect(s, t, "trait", RT_SYM_TRAIT) ||
	    rust_expect(s, t, "union", RT_SYM_UNION) || rust_expect(s, t, "mod", RT_SYM_MODULE) ||
	    rust_expect(s, t, "type", RT_SYM_TYPE_ALIAS) || rust_expect(s, t, "const", RT_SYM_VARIABLE) ||
	    rust_expect(s, t, "static", RT_SYM_VARIABLE) || rust_expect(s, t, "macro_rules", RT_SYM_MACRO))
		return;
	if (is_text(t.text, "impl")) s->in_impl = true;
	else if (is_text(t.text, "extern")) s->in_extern = true;
	else if (is_text(t.text, "use"))
	{
		s->in_use = true;
		s->use_line = t.line;
	}
}

static void parse_rust(lang_ctx* c, const dd_string text)
{
	rust_state s;
	memset(&s, 0, sizeof s);
	txt_lex_init(&s.lex, TXT_LANG_RUST, 0, text);
	for (lang_tok t = lang_next(&s.lex); t.kind != LT_END && !c->failed; t = lang_next(&s.lex))
	{
		if (t.kind == LT_PUNCT) rust_punct(c, &s, t);
		else if (t.kind == LT_WORD && s.paren == 0 && s.bracket == 0 && s.angle == 0) rust_word(c, &s, t);
	}
	close_open(c, s.lex.line);
}
// ---------------------------------------------------------------------------------------------------------------------
// C#
// ---------------------------------------------------------------------------------------------------------------------

typedef struct csharp_state
{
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
	uint32_t using_line;
	lang_tok last_ident;
	lang_tok method_tok;
	int32_t paren;
	int32_t bracket;
	int32_t angle;
	int32_t ident_count;
} csharp_state;

// An open #if. Its alternatives each start from what stood before it, so that braces split between them close once.
typedef struct csharp_branch
{
	bool body;     // it opened inside a body that is being skipped
	bool settled;  // the branches still to come are dead
	int32_t depth; // the body's braces when it opened
	size_t scopes; // the length of the scopes list, and the innermost of them
	lang_scope top;
	csharp_state state;
} csharp_branch;

typedef struct csharp_parser
{
	txt_lexer lex;
	csharp_state s;
	lang_list file_namespace;
	lang_list branches; // csharp_branch
	lang_kind before;   // the kind of the token before the current one
	bool before_static; // and whether it was a using's modifier
} csharp_parser;

typedef enum csharp_directive
{
	DIRECTIVE_OTHER,
	DIRECTIVE_IF,
	DIRECTIVE_IF_FALSE,
	DIRECTIVE_ELSE,
	DIRECTIVE_ENDIF,
} csharp_directive;

// Reads the name after a directive's '#', and the condition of an #if as far as the word false.
static csharp_directive csharp_read_directive(txt_lexer* lex)
{
	txt_lexer ahead = *lex;
	lang_tok t = lang_next(&ahead);
	if (t.kind != LT_WORD || !t.directive || t.first) return DIRECTIVE_OTHER;
	*lex = ahead;
	if (is_text(t.text, "endif")) return DIRECTIVE_ENDIF;
	if (is_text(t.text, "else") || is_text(t.text, "elif")) return DIRECTIVE_ELSE;
	if (!is_text(t.text, "if")) return DIRECTIVE_OTHER;
	t = lang_next(&ahead);
	return is_word(&t, "false") ? DIRECTIVE_IF_FALSE : DIRECTIVE_IF;
}

static bool is_directive(const lang_tok* t)
{
	return t->directive && t->first && is_text(t->text, "#");
}

// Skips a dead branch: to its #endif, or with stop_at_else to the alternative before it. Returns which ended it.
static csharp_directive csharp_skip_branch(txt_lexer* lex, const bool stop_at_else)
{
	uint32_t depth = 0;
	for (;;)
	{
		const lang_tok t = lang_next(lex);
		if (t.kind == LT_END) return DIRECTIVE_ENDIF;
		if (!is_directive(&t)) continue;
		const csharp_directive d = csharp_read_directive(lex);
		if (d == DIRECTIVE_IF || d == DIRECTIVE_IF_FALSE) ++depth;
		else if (d == DIRECTIVE_ELSE && depth == 0 && stop_at_else) return d;
		else if (d == DIRECTIVE_ENDIF && depth-- == 0) return d;
	}
}

static csharp_branch* csharp_branch_top(csharp_parser* p)
{
	return p->branches.len == 0 ? NULL : (csharp_branch*)(void*)(p->branches.p + p->branches.len) - 1;
}

// Follows the directive t starts. depth is the open braces of the body being skipped, or NULL outside one.
static void csharp_conditional(lang_ctx* c, csharp_parser* p, int32_t* depth)
{
	csharp_directive d = csharp_read_directive(&p->lex);
	csharp_branch* top = csharp_branch_top(p);
	if (d == DIRECTIVE_IF || d == DIRECTIVE_IF_FALSE)
	{
		csharp_branch b;
		const size_t scopes = c->scopes.len / sizeof(lang_scope);
		memset(&b, 0, sizeof b);
		if (d == DIRECTIVE_IF_FALSE)
		{
			if (csharp_skip_branch(&p->lex, true) == DIRECTIVE_ENDIF) return;
			b.settled = true;
		}
		b.body = depth != NULL;
		b.depth = depth != NULL ? *depth : 0;
		b.scopes = c->scopes.len;
		if (scopes != 0) b.top = *scope_at(c, scopes - 1);
		b.state = p->s;
		if (!list_push(c->scratch, &p->branches, sizeof b, &b)) c->failed = true;
		return;
	}
	if (top == NULL || d == DIRECTIVE_OTHER) return;
	if (d == DIRECTIVE_ELSE)
	{
		// An alternative to a body's own header, or to its end, has been read already.
		if (!top->settled && top->body == (depth != NULL))
		{
			if (depth != NULL)
			{
				*depth = top->depth;
				return;
			}
			c->scopes.len = top->scopes;
			if (top->scopes != 0) *scope_at(c, top->scopes / sizeof(lang_scope) - 1) = top->top;
			p->s = top->state;
			return;
		}
		(void)csharp_skip_branch(&p->lex, false);
	}
	p->branches.len -= sizeof(csharp_branch);
}

// Skips the braced body whose '{' has just been read, and returns the line that closes it.
static uint32_t csharp_skip_body(lang_ctx* c, csharp_parser* p)
{
	int32_t depth = 1;
	while (!c->failed)
	{
		const lang_tok t = lang_next(&p->lex);
		if (t.kind == LT_END) return t.line;
		if (is_directive(&t)) csharp_conditional(c, p, &depth);
		else if (t.directive) continue;
		else if (is_punct(&t, "{")) ++depth;
		else if (is_punct(&t, "}") && --depth == 0) return t.line;
	}
	return 0;
}

static void csharp_reset(csharp_state* s)
{
	const int32_t paren = s->paren;
	const int32_t bracket = s->bracket;
	lang_list ns = s->ns_accum;
	lang_list path = s->using_accum;
	ns.len = 0;
	path.len = 0;
	memset(s, 0, sizeof *s);
	s->paren = paren;
	s->bracket = bracket;
	s->ns_accum = ns;
	s->using_accum = path;
}

static size_t csharp_emit(lang_ctx* c, const csharp_parser* p, const dd_string name, const rt_symbol_kind kind,
                          const lang_tok tok, const bool is_def)
{
	return emit_in(c, list_text(&p->file_namespace), ".", name, kind, tok, is_def);
}

static void csharp_open(lang_ctx* c, csharp_parser* p)
{
	csharp_state* s = &p->s;
	size_t idx = lang_npos;
	if (s->saw_assign || s->saw_arrow)
	{
		// Part of a value, whose member goes on to its semicolon.
		(void)csharp_skip_body(c, p);
		return;
	}
	if (s->tag_kind == RT_SYM_NAMESPACE)
	{
		const dd_string name = list_text(&s->ns_accum);
		idx = csharp_emit(c, p, name, RT_SYM_NAMESPACE, s->tag_tok, true);
		scope_push(c, name, idx, 0);
		csharp_reset(s);
		return;
	}
	if (s->tag_kind != RT_SYM_UNKNOWN)
	{
		idx = csharp_emit(c, p, s->tag_tok.text, s->tag_kind, s->tag_tok, true);
		if (s->tag_kind != RT_SYM_ENUM)
		{
			scope_push(c, s->tag_tok.text, idx, 0);
			csharp_reset(s);
			return;
		}
	}
	else if (s->is_method) idx = csharp_emit(c, p, s->method_tok.text, RT_SYM_FUNCTION, s->method_tok, true);
	else if (s->ident_count >= 1 && c->scopes.len != 0)
		idx = csharp_emit(c, p, s->last_ident.text, RT_SYM_PROPERTY, s->last_ident, true);
	csharp_reset(s);
	set_end(c, idx, csharp_skip_body(c, p));
}

static void csharp_semicolon(lang_ctx* c, csharp_parser* p, const uint32_t line)
{
	csharp_state* s = &p->s;
	size_t idx = lang_npos;
	if (s->tag_kind == RT_SYM_NAMESPACE)
	{
		csharp_emit(c, p, list_text(&s->ns_accum), RT_SYM_NAMESPACE, s->tag_tok, true);
		p->file_namespace.len = 0;
		if (!list_append(c->scratch, &p->file_namespace, list_text(&s->ns_accum))) c->failed = true;
	}
	else if (s->in_using)
	{
		if (s->using_accum.len != 0) include_push(c, list_text(&s->using_accum), s->using_line, false);
	}
	else if (s->tag_kind != RT_SYM_UNKNOWN) idx = csharp_emit(c, p, s->tag_tok.text, s->tag_kind, s->tag_tok, true);
	else if (s->is_delegate) idx = csharp_emit(c, p, s->method_tok.text, RT_SYM_DELEGATE, s->method_tok, true);
	else if (s->is_method)
	{
		// Outside a type, a name and its parentheses are a call among the top-level statements.
		if (c->scopes.len != 0 || s->saw_arrow)
			idx = csharp_emit(c, p, s->method_tok.text, RT_SYM_FUNCTION, s->method_tok, s->saw_arrow);
	}
	else if (s->saw_arrow) idx = csharp_emit(c, p, s->last_ident.text, RT_SYM_PROPERTY, s->last_ident, true);
	set_end(c, idx, line);
	csharp_reset(s);
}

static void csharp_punct(lang_ctx* c, csharp_parser* parser, const lang_tok t)
{
	csharp_state* s = &parser->s;
	const dd_string p = t.text;
	if (is_text(p, "("))
	{
		if (s->paren == 0 && s->bracket == 0 && s->angle == 0 && !s->saw_assign && !s->saw_arrow &&
		    !s->in_base_or_where && s->tag_kind == RT_SYM_UNKNOWN && !s->is_method && s->last_ident.text.len != 0)
		{
			s->is_method = true;
			s->method_tok = s->last_ident;
		}
		++s->paren;
	}
	else if (is_text(p, ")")) s->paren -= s->paren > 0;
	else if (is_text(p, "[")) ++s->bracket;
	else if (is_text(p, "]")) s->bracket -= s->bracket > 0;
	else if (s->paren > 0 || s->bracket > 0) return;
	else if (is_text(p, "{")) csharp_open(c, parser);
	else if (is_text(p, "}"))
	{
		close_brace(c, t.line);
		csharp_reset(s);
	}
	else if (is_text(p, ";")) csharp_semicolon(c, parser, t.line);
	else if (is_text(p, "<") && !s->saw_assign && !s->saw_arrow) ++s->angle;
	else if (is_text(p, ">") && s->angle > 0) --s->angle;
	else if (s->angle > 0) return;
	else if (is_text(p, "."))
	{
		lang_list* path = s->in_using ? &s->using_accum : &s->ns_accum;
		if (path->len != 0 && !list_append(c->scratch, path, p)) c->failed = true;
	}
	else if (is_text(p, "=>")) s->saw_arrow = true;
	else if (is_text(p, "="))
	{
		if (s->in_using) s->using_accum.len = 0; // the name before it is an alias of the path after it
		else s->saw_assign = true;
	}
	else if (is_text(p, ":")) s->in_base_or_where = true;
}

// `operator` and what it defines, up to its parameters: the name of the member.
static lang_tok csharp_operator(csharp_parser* p, lang_tok t)
{
	for (txt_lexer ahead = p->lex;; p->lex = ahead)
	{
		const lang_tok next = lang_next(&ahead);
		if (next.kind == LT_END || is_punct(&next, "(") || is_punct(&next, "{") || is_punct(&next, ";")) return t;
		t.text.len = next.offset + next.text.len - t.offset;
	}
}

static bool csharp_expect(csharp_state* s, const lang_tok t, const char* word, const rt_symbol_kind kind)
{
	if (!is_text(t.text, word)) return false;
	s->tag_kind = kind;
	s->expect_tag = kind != RT_SYM_NAMESPACE;
	return true;
}

static void csharp_word(lang_ctx* c, csharp_parser* p, const lang_tok t)
{
	csharp_state* s = &p->s;
	if (s->in_using)
	{
		if (is_text(t.text, "static") || is_text(t.text, "global") || is_text(t.text, "unsafe")) return;
		if (p->before != LT_WORD || p->before_static)
		{
			if (!list_append(c->scratch, &s->using_accum, t.text)) c->failed = true;
			return;
		}
		// Two names in a row declare a local that is disposed of, among the top-level statements.
		s->in_using = false;
	}
	if (s->tag_kind == RT_SYM_NAMESPACE)
	{
		if (s->ns_accum.len == 0) s->tag_tok = t;
		if (!list_append(c->scratch, &s->ns_accum, t.text)) c->failed = true;
		return;
	}
	if (s->expect_tag)
	{
		if (csharp_expect(s, t, "class", RT_SYM_CLASS) || csharp_expect(s, t, "struct", RT_SYM_STRUCT)) return;
		s->tag_tok = t;
		s->expect_tag = false;
		return;
	}
	if (s->in_base_or_where || s->saw_assign || s->saw_arrow) return;

	if (csharp_expect(s, t, "namespace", RT_SYM_NAMESPACE) || csharp_expect(s, t, "class", RT_SYM_CLASS) ||
	    csharp_expect(s, t, "struct", RT_SYM_STRUCT) || csharp_expect(s, t, "record", RT_SYM_STRUCT) ||
	    csharp_expect(s, t, "interface", RT_SYM_INTERFACE) || csharp_expect(s, t, "enum", RT_SYM_ENUM))
		return;
	if (is_text(t.text, "using") && s->ident_count == 0 && !s->is_method)
	{
		s->in_using = true;
		s->using_line = t.line;
	}
	else if (is_text(t.text, "delegate")) s->is_delegate = true;
	else if (is_text(t.text, "where")) s->in_base_or_where = true;
	else if (is_text(t.text, "operator") || is_text(t.text, "this") ||
	         !word_in(t.text, csharp_keywords, LANG_COUNT(csharp_keywords)))
	{
		s->last_ident = is_text(t.text, "operator") ? csharp_operator(p, t) : t;
		++s->ident_count;
	}
}

static void parse_csharp(lang_ctx* c, const dd_string text)
{
	csharp_parser p;
	memset(&p, 0, sizeof p);
	txt_lex_init(&p.lex, TXT_LANG_CSHARP, 0, text);
	for (lang_tok t = lang_next(&p.lex); t.kind != LT_END && !c->failed; t = lang_next(&p.lex))
	{
		const csharp_state* s = &p.s;
		if (is_directive(&t)) csharp_conditional(c, &p, NULL);
		if (t.directive) continue;
		if (t.kind == LT_PUNCT) csharp_punct(c, &p, t);
		else if (t.kind == LT_WORD && s->paren == 0 && s->bracket == 0 && s->angle == 0) csharp_word(c, &p, t);
		p.before = t.kind;
		p.before_static = is_text(t.text, "using") || is_text(t.text, "static") || is_text(t.text, "unsafe");
	}
	close_open(c, p.lex.line);
}
// ---------------------------------------------------------------------------------------------------------------------
// TypeScript and JavaScript
// ---------------------------------------------------------------------------------------------------------------------

// What a scope holds, in its indent: a namespace's declarations, or members.
enum
{
	TS_NAMESPACE = 0,
	TS_CLASS,
	TS_INTERFACE,
};

typedef struct ts_state
{
	txt_lexer lex;
	rt_symbol_kind kind;
	bool expect_name;
	bool in_import; // or an export from another module
	bool is_method;
	bool is_field;
	bool saw_assign;
	bool saw_function; // the value is a function
	lang_tok name_tok;
	lang_tok last_ident;
	lang_tok before; // the token before the current one
	bool as_const;   // which was the const of `as const`
	int32_t paren;   // open parentheses, brackets and template holes
	int32_t angle;
} ts_state;

static void ts_reset(ts_state* s)
{
	s->kind = RT_SYM_UNKNOWN;
	s->expect_name = false;
	s->in_import = false;
	s->is_method = false;
	s->is_field = false;
	s->saw_assign = false;
	s->saw_function = false;
	memset(&s->name_tok, 0, sizeof s->name_tok);
	memset(&s->last_ident, 0, sizeof s->last_ident);
	s->angle = 0;
}

static size_t ts_emit(lang_ctx* c, const ts_state* s, const rt_symbol_kind kind, const bool is_def)
{
	return emit_in(c, ld_string_make(NULL, 0), ".", s->name_tok.text, kind, s->name_tok, is_def);
}

static int32_t ts_scope(lang_ctx* c)
{
	const size_t scopes = c->scopes.len / sizeof(lang_scope);
	return scopes == 0 ? TS_NAMESPACE : scope_at(c, scopes - 1)->indent;
}

static lang_tok ts_peek(const ts_state* s)
{
	txt_lexer ahead = s->lex;
	return lang_next(&ahead);
}

// The end of a statement that opened no body: its semicolon, or what stands for one.
static void ts_finish(lang_ctx* c, ts_state* s)
{
	size_t idx = lang_npos;
	if (s->kind == RT_SYM_TYPE_ALIAS) idx = ts_emit(c, s, RT_SYM_TYPE_ALIAS, true);
	else if (s->kind == RT_SYM_VARIABLE) idx = ts_emit(c, s, s->saw_function ? RT_SYM_FUNCTION : RT_SYM_VARIABLE, true);
	else if (s->is_field && s->saw_function) idx = ts_emit(c, s, RT_SYM_FUNCTION, true);
	else if (s->kind == RT_SYM_FUNCTION || s->is_method) idx = ts_emit(c, s, RT_SYM_FUNCTION, false);
	set_end(c, idx, s->before.line);
	ts_reset(s);
}

// Whether a value or a type can end with the token before, so that a word on a new line starts a statement.
static bool ts_ends_operand(const ts_state* s)
{
	static const char* const ends[] = {")", "]", "}", ">", "!", "++", "--"};
	static const dd_string values[] = {
		DD_STR("this"),   DD_STR("true"), DD_STR("false"),   DD_STR("null"), DD_STR("undefined"), DD_STR("string"),
		DD_STR("number"), DD_STR("any"),  DD_STR("boolean"), DD_STR("void"), DD_STR("unknown"),   DD_STR("super"),
	};
	const lang_tok* t = &s->before;
	if (t->kind == LT_STRING || t->kind == LT_OTHER || s->as_const) return true;
	if (t->kind == LT_WORD)
		return !word_in(t->text, typescript_keywords, LANG_COUNT(typescript_keywords)) ||
		       word_in(t->text, values, LANG_COUNT(values));
	for (size_t i = 0; i < LANG_COUNT(ends); ++i)
		if (is_punct(t, ends[i])) return true;
	return false;
}

// Whether t, the first token of its line, ends the statement before it as a semicolon would.
static bool ts_starts_statement(lang_ctx* c, const ts_state* s, const lang_tok* t)
{
	static const dd_string goes_on[] = {DD_STR("as"), DD_STR("satisfies"), DD_STR("in"), DD_STR("instanceof"),
	                                    DD_STR("extends")};
	static const dd_string goes_on_outside[] = {DD_STR("from"), DD_STR("of"), DD_STR("is"), DD_STR("implements")};
	if (!t->first || t->continued || s->paren > 0 || s->angle > 0 || !ts_ends_operand(s)) return false;
	if (t->kind == LT_STRING || is_punct(t, "@")) return true;
	return t->kind == LT_WORD && !word_in(t->text, goes_on, LANG_COUNT(goes_on)) &&
	       (ts_scope(c) != TS_NAMESPACE || !word_in(t->text, goes_on_outside, LANG_COUNT(goes_on_outside)));
}

// Skips the braces of a value or a type. The statement goes on after them.
static void ts_skip(ts_state* s)
{
	s->before = skip_body(&s->lex);
}

static void ts_open(lang_ctx* c, ts_state* s)
{
	const lang_tok* before = &s->before;
	const bool type = is_punct(before, ":") || is_punct(before, "|") || is_punct(before, "&") || is_punct(before, "=>");
	if (s->in_import || s->is_field || s->kind == RT_SYM_VARIABLE || s->kind == RT_SYM_TYPE_ALIAS) ts_skip(s);
	else if (s->kind == RT_SYM_CLASS || s->kind == RT_SYM_INTERFACE || s->kind == RT_SYM_NAMESPACE)
	{
		const size_t idx = ts_emit(c, s, s->kind, true);
		scope_push(c, s->name_tok.text, idx,
		           s->kind == RT_SYM_CLASS       ? TS_CLASS
		           : s->kind == RT_SYM_INTERFACE ? TS_INTERFACE
		                                         : TS_NAMESPACE);
		ts_reset(s);
	}
	else if (type && (s->kind == RT_SYM_FUNCTION || s->is_method)) ts_skip(s);
	else if (s->kind == RT_SYM_UNKNOWN && !s->is_method && is_word(before, "global"))
	{
		scope_push(c, ld_string_make(NULL, 0), lang_npos, TS_NAMESPACE);
		ts_reset(s);
	}
	else
	{
		size_t idx = lang_npos;
		if (s->kind == RT_SYM_ENUM || s->kind == RT_SYM_FUNCTION) idx = ts_emit(c, s, s->kind, true);
		else if (s->is_method) idx = ts_emit(c, s, RT_SYM_FUNCTION, true);
		ts_skip(s);
		set_end(c, idx, s->before.line);
		ts_reset(s);
	}
}

// A comma between the variables of one statement. One among the type arguments of a value is not.
static bool ts_next_variable(const ts_state* s)
{
	txt_lexer ahead = s->lex;
	if (!s->saw_assign) return true;
	if (lang_next(&ahead).kind != LT_WORD) return false;
	const lang_tok t = lang_next(&ahead);
	return is_punct(&t, "=") || is_punct(&t, ":") || is_punct(&t, ";");
}

// Skips the name and the arguments of a decorator, whose '@' has just been read.
static void ts_decorator(ts_state* s)
{
	txt_lexer ahead = s->lex;
	int32_t depth = 0;
	bool named = false;
	for (lang_tok t = lang_next(&ahead); t.kind != LT_END; t = lang_next(&ahead))
	{
		if (depth == 0 && t.kind == LT_WORD ? named : depth == 0 && !is_punct(&t, ".") && !is_punct(&t, "(")) return;
		named = t.kind == LT_WORD;
		if (is_punct(&t, "(")) ++depth;
		s->lex = ahead;
		s->before = t;
		if (is_punct(&t, ")") && --depth == 0) return;
	}
}

static void ts_punct(lang_ctx* c, ts_state* s, const lang_tok t)
{
	const dd_string p = t.text;
	const int32_t scope = ts_scope(c);
	const bool bare = s->kind == RT_SYM_UNKNOWN && !s->is_method && !s->is_field;
	if (is_text(p, "(") || is_text(p, "["))
	{
		if (s->paren++ > 0 || s->angle > 0) return;
		if (scope == TS_NAMESPACE || !bare) s->expect_name = false;
		else if (is_text(p, "[")) memset(&s->last_ident, 0, sizeof s->last_ident); // a member with a computed name
		else if (s->last_ident.text.len != 0 && !(scope == TS_INTERFACE && is_text(s->last_ident.text, "new")))
		{
			s->is_method = true;
			s->name_tok = s->last_ident;
		}
		return;
	}
	if (is_text(p, ")") || is_text(p, "]"))
	{
		s->paren -= s->paren > 0;
		return;
	}
	if (s->paren > 0) return;
	if (is_text(p, "{") && s->angle > 0) ts_skip(s);
	else if (is_text(p, "{")) ts_open(c, s);
	else if (is_text(p, "}"))
	{
		ts_finish(c, s);
		close_brace(c, t.line);
	}
	else if (is_text(p, ";")) ts_finish(c, s);
	else if (is_text(p, "<") && ((!s->saw_assign && (scope != TS_NAMESPACE || !bare)) || is_punct(&s->before, "=")))
		++s->angle;
	else if (is_text(p, ">") && s->angle > 0) --s->angle;
	else if (s->angle > 0 || is_text(p, "*")) return;
	else if (is_text(p, "@")) ts_decorator(s);
	else if (is_text(p, "=>")) s->saw_function = s->saw_function || s->saw_assign;
	else if (is_text(p, ","))
	{
		if (s->kind == RT_SYM_VARIABLE && ts_next_variable(s))
		{
			ts_finish(c, s);
			s->kind = RT_SYM_VARIABLE;
			s->expect_name = true;
		}
		else if (scope != TS_NAMESPACE && (s->is_field || s->is_method)) ts_finish(c, s);
	}
	else
	{
		s->expect_name = false;
		if (scope != TS_NAMESPACE && bare && (is_text(p, ":") || is_text(p, "=")))
		{
			s->is_field = true;
			s->name_tok = s->last_ident;
		}
		if (is_text(p, "=")) s->saw_assign = true;
	}
}

// A string: the module of an import, or the name of an ambient one.
static void ts_string(lang_ctx* c, ts_state* s, const lang_tok t)
{
	const dd_string inner = unquoted(t.text);
	if (s->in_import)
	{
		if (inner.len != 0) include_push(c, inner, t.line, false);
		ts_reset(s);
	}
	else if (s->expect_name && s->kind == RT_SYM_NAMESPACE)
	{
		s->name_tok = t;
		s->name_tok.text = inner;
		++s->name_tok.offset;
		++s->name_tok.col;
		s->expect_name = false;
	}
	else memset(&s->last_ident, 0, sizeof s->last_ident);
}

// `require('./a')` and `import('./a')`, wherever they stand outside a body.
static bool ts_module_call(lang_ctx* c, const ts_state* s, const lang_tok t)
{
	txt_lexer ahead = s->lex;
	if (!is_text(t.text, "require") && !is_text(t.text, "import")) return false;
	const lang_tok paren = lang_next(&ahead);
	if (!is_punct(&paren, "(")) return false;
	const lang_tok module = lang_next(&ahead);
	const dd_string inner = module.kind == LT_STRING ? unquoted(module.text) : ld_string_make(NULL, 0);
	if (inner.len != 0) include_push(c, inner, module.line, false);
	return true;
}

// A word that starts a declaration, whose name comes next. Some are names themselves, unless a name follows them.
static bool ts_declaration(ts_state* s, const lang_tok t)
{
	static const struct
	{
		dd_string word;
		rt_symbol_kind kind;
		bool contextual;
	} starts[] = {
		{DD_STR("function"), RT_SYM_FUNCTION, false}, {DD_STR("class"), RT_SYM_CLASS, false},
		{DD_STR("enum"), RT_SYM_ENUM, true},          {DD_STR("interface"), RT_SYM_INTERFACE, true},
		{DD_STR("type"), RT_SYM_TYPE_ALIAS, true},    {DD_STR("namespace"), RT_SYM_NAMESPACE, true},
		{DD_STR("module"), RT_SYM_NAMESPACE, true},   {DD_STR("const"), RT_SYM_VARIABLE, false},
		{DD_STR("let"), RT_SYM_VARIABLE, false},      {DD_STR("var"), RT_SYM_VARIABLE, false},
	};
	for (size_t i = 0; i < LANG_COUNT(starts); ++i)
	{
		if (!dd_string_eq(t.text, starts[i].word)) continue;
		if (starts[i].contextual)
		{
			const lang_tok next = ts_peek(s);
			if (next.kind != LT_WORD && !(next.kind == LT_STRING && is_text(t.text, "module"))) return false;
		}
		s->kind = starts[i].kind;
		s->expect_name = true;
		return true;
	}
	return false;
}

// The word after export, or after `export type`, is followed by names from another module: `export { a } from './a'`.
static bool ts_reexports(const ts_state* s)
{
	txt_lexer ahead = s->lex;
	lang_tok t = lang_next(&ahead);
	if (is_word(&t, "type")) t = lang_next(&ahead);
	return is_punct(&t, "{") || is_punct(&t, "*");
}

static void ts_word(lang_ctx* c, ts_state* s, const lang_tok t)
{
	const bool member = is_punct(&s->before, ".") || is_punct(&s->before, "?.");
	if (s->in_import) return;
	if (s->expect_name)
	{
		if (s->kind == RT_SYM_VARIABLE && is_text(t.text, "enum") && ts_peek(s).kind == LT_WORD)
		{
			s->kind = RT_SYM_ENUM;
			return;
		}
		s->expect_name = false;
		if (!is_text(t.text, "extends") && !is_text(t.text, "implements")) s->name_tok = t;
		return;
	}
	if (s->kind == RT_SYM_NAMESPACE && member)
	{
		s->name_tok.text.len = t.offset + t.text.len - s->name_tok.offset;
		return;
	}
	if (s->saw_assign && !member && is_text(t.text, "function")) s->saw_function = true;
	if (s->kind == RT_SYM_VARIABLE && is_punct(&s->before, "=") && is_text(t.text, "class")) s->kind = RT_SYM_CLASS;
	if (s->kind != RT_SYM_UNKNOWN || s->is_field || s->is_method) return;
	if (ts_scope(c) != TS_NAMESPACE)
	{
		s->last_ident = t;
		return;
	}
	if (member || s->as_const) return;
	if (is_text(t.text, "import") || (is_text(t.text, "export") && ts_reexports(s)))
	{
		const lang_tok next = ts_peek(s);
		s->in_import = !is_punct(&next, ".");
	}
	else (void)ts_declaration(s, t);
}

static void parse_typescript(lang_ctx* c, const dd_string text, const txt_language language)
{
	ts_state s;
	memset(&s, 0, sizeof s);
	s.kind = RT_SYM_UNKNOWN;
	txt_lex_init(&s.lex, language, 0, text);
	for (lang_tok t = lang_next(&s.lex); t.kind != LT_END && !c->failed; t = lang_next(&s.lex))
	{
		if (ts_starts_statement(c, &s, &t)) ts_finish(c, &s);
		s.as_const = is_word(&t, "const") && is_word(&s.before, "as");
		const uint32_t offset = s.before.offset;
		const bool nested = s.paren > 0 || s.angle > 0;
		if (t.kind == LT_PUNCT) ts_punct(c, &s, t);
		else if (t.kind == LT_HOLE) s.paren += is_text(t.text, "}") ? -(s.paren > 0) : 1;
		else if (t.kind == LT_STRING && !nested) ts_string(c, &s, t);
		else if (t.kind == LT_WORD && !ts_module_call(c, &s, t) && !nested) ts_word(c, &s, t);
		if (s.before.offset == offset) s.before = t; // unless braces or a decorator were skipped
	}
	ts_finish(c, &s);
	close_open(c, s.lex.line);
}

// ---------------------------------------------------------------------------------------------------------------------
// Python: the indentation of each line says where a class or a function ends
// ---------------------------------------------------------------------------------------------------------------------

static void python_close(lang_ctx* c, const int32_t indent, const uint32_t end_line)
{
	while (c->scopes.len != 0 && scope_at(c, c->scopes.len / sizeof(lang_scope) - 1)->indent >= indent)
		close_brace(c, end_line);
}

// Whether the line before t's ends in a backslash, which joins the two.
static bool python_joined(const dd_string text, const lang_tok* t)
{
	size_t i = t->offset - t->col;
	if (i == 0 || t->after_comment) return false;
	--i;
	if (i > 0 && text.p[i - 1] == '\r') --i;
	return i > 0 && text.p[i - 1] == '\\';
}

static int32_t python_indent(const dd_string text, const lang_tok* t)
{
	int32_t indent = 0;
	for (size_t i = t->offset - t->col; i < t->offset; ++i) indent += text.p[i] == '\t' ? 4 : 1;
	return indent;
}

// The modules of an import or a from: their dotted names, without the dots that lead a relative one.
static void python_import(lang_ctx* c, txt_lexer ahead, const uint32_t line, const bool from)
{
	dd_string path = {0};
	lang_kind before = LT_PUNCT;
	bool renamed = false;
	for (lang_tok t = lang_next(&ahead);; t = lang_next(&ahead))
	{
		const bool dot = is_punct(&t, ".");
		if (t.kind != LT_END && !t.first && (dot || is_punct(&t, "..."))) before = LT_PUNCT;
		else if (t.kind == LT_WORD && !t.first && before == LT_PUNCT && !renamed &&
		         !(from && is_text(t.text, "import")))
		{
			if (path.len == 0) path = t.text;
			else path.len = (size_t)(t.text.p + t.text.len - path.p);
			before = LT_WORD;
		}
		else if (t.kind == LT_WORD && !t.first && !from) renamed = true;
		else
		{
			if (path.len != 0) include_push(c, path, line, false);
			if (from || t.first || !is_punct(&t, ",")) return;
			path.len = 0;
			before = LT_PUNCT;
			renamed = false;
		}
	}
}

static void python_line(lang_ctx* c, const txt_lexer* lex, lang_tok t, const int32_t indent)
{
	txt_lexer ahead = *lex;
	if (is_text(t.text, "import") || is_text(t.text, "from"))
	{
		python_import(c, ahead, t.line, is_text(t.text, "from"));
		return;
	}
	if (is_text(t.text, "async")) t = lang_next(&ahead);
	const bool is_class = is_word(&t, "class");
	if (!is_class && !is_word(&t, "def")) return;
	const lang_tok name = lang_next(&ahead);
	if (name.kind != LT_WORD) return;
	const size_t idx = emit_in(c, ld_string_make(NULL, 0), ".", name.text, is_class ? RT_SYM_CLASS : RT_SYM_FUNCTION,
	                           name, true);
	scope_push(c, name.text, idx, indent);
}

static void parse_python(lang_ctx* c, const dd_string text)
{
	txt_lexer lex;
	int32_t depth = 0;
	uint32_t last_line = 0;
	txt_lex_init(&lex, TXT_LANG_PYTHON, 0, text);
	for (lang_tok t = lang_next(&lex); t.kind != LT_END && !c->failed; t = lang_next(&lex))
	{
		if (t.first && !t.continued && depth == 0 && !python_joined(text, &t))
		{
			const int32_t indent = python_indent(text, &t);
			python_close(c, indent, last_line);
			if (t.kind == LT_WORD) python_line(c, &lex, t, indent);
		}
		last_line = t.line;
		if (t.kind != LT_PUNCT && t.kind != LT_HOLE) continue;
		const uint8_t last = t.text.p[t.text.len - 1];
		if (last == '(' || last == '[' || last == '{') ++depth;
		else if (last == ')' || last == ']' || last == '}') depth -= depth > 0;
	}
	python_close(c, -1, last_line);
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

dd_status rt_lang_parse(txt_language language, dd_string text, uint32_t file, rt_names* names, dd_arena* scratch,
                        dd_arena* store, rt_parsed_file* out)
{
	lang_ctx c;
	memset(&c, 0, sizeof c);
	c.scratch = scratch;
	c.names = names;
	c.file = file;
	if (language == TXT_LANG_RUST) parse_rust(&c, text);
	else if (language == TXT_LANG_CSHARP) parse_csharp(&c, text);
	else if (language == TXT_LANG_TYPESCRIPT || language == TXT_LANG_JAVASCRIPT) parse_typescript(&c, text, language);
	else if (language == TXT_LANG_PYTHON) parse_python(&c, text);
	else
		return rt_cparse_file(text, language == TXT_LANG_C ? TXT_LANG_C : TXT_LANG_CPP, file, names, scratch, store,
		                      out);
	*out = (rt_parsed_file){0};
	if (c.failed || names->failed) return DD_NO_MEMORY;
	return copy_out(&c, store, out);
}

void rt_lang_names_begin(rt_lang_names* names, const txt_language language, const dd_string text)
{
	memset(names, 0, sizeof *names);
	txt_lex_init(&names->lex, language, 0, text);
}

static void drop_front(txt_token* token, const size_t count)
{
	token->offset += count;
	token->length -= count;
	token->column += (uint32_t)count;
}

// The next name of a tag, whose text is as `<Menu.Item` or `</Menu.Item`. What is left of it stays in names.
static bool tag_name(rt_lang_names* names, txt_token* out)
{
	txt_token* tag = &names->tag;
	const uint8_t* p = names->lex.text.p;
	while (tag->length != 0 && memchr("</.>", p[tag->offset], 4) != NULL) drop_front(tag, 1);
	if (tag->length == 0) return false;
	*out = *tag;
	const uint8_t* dot = memchr(p + tag->offset, '.', tag->length);
	if (dot != NULL) out->length = (size_t)(dot - (p + tag->offset));
	drop_front(tag, out->length);
	return true;
}

bool rt_lang_names_next(rt_lang_names* names, txt_token* out)
{
	if (tag_name(names, out)) return true;
	while (txt_lex_next(&names->lex, out))
	{
		if (out->kind == TXT_TOKEN_TAG)
		{
			names->tag = *out;
			if (tag_name(names, out)) return true;
		}
		if (out->kind != TXT_TOKEN_WORD && out->kind != TXT_TOKEN_KEY) continue;
		drop_front(out, mark_of(txt_token_text(names->lex.text, out)));
		return true;
	}
	return false;
}
