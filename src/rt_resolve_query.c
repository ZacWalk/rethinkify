// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8. The query engine of cpp_resolve.cpp: a name's answer from its tokens, the index and the include tables, with every
// temporary in the query's scratch arena.

#include "rt_resolve.h"
#include "rt_lex.h"
#include "rt_util.h"

#include <string.h>

#define RQ_NPOS SIZE_MAX
#define RQ_MAX_VISIBLE 6000
#define RQ_MAX_LOCAL_SCAN (1024 * 1024)
#define RQ_MAX_LAMBDA_DEPTH 8

enum
{
	PK_NONE = 0,
	PK_PARAMETERS,
	PK_CONDITION,
	PK_OTHER,
};

// ---------------------------------------------------------------------------------------------------------------------
// Growable lists in the query's arena
// ---------------------------------------------------------------------------------------------------------------------

typedef struct rq_list
{
	uint8_t* p;
	size_t len; // bytes
	size_t cap; // bytes
} rq_list;

static bool rq_push(dd_arena* arena, rq_list* list, const size_t size, const void* item)
{
	if (list->cap - list->len < size)
	{
		size_t cap = list->cap != 0 ? list->cap * 2 : 1024;
		if (cap < list->len + size) cap = list->len + size;
		uint8_t* grown = dd_arena_grow(arena, list->p, list->cap, cap, 8);
		if (grown == NULL) return false;
		list->p = grown;
		list->cap = cap;
	}
	memcpy(list->p + list->len, item, size);
	list->len += size;
	return true;
}

#define RQ_COUNT(list, T) ((list).len / sizeof(T))
#define RQ_AT(list, T, i) (((T*)(list).p)[i])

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

static bool one_of(const dd_string s, const char* const* words)
{
	for (size_t i = 0; words[i] != NULL; ++i)
		if (is_text(s, words[i])) return true;
	return false;
}

static const char* const smart_pointers[] = {"unique_ptr",    "shared_ptr", "weak_ptr", "observer_ptr",
                                             "intrusive_ptr", "ComPtr",     "com_ptr",  "scoped_refptr",
                                             "ref_ptr",       "optional",   NULL};
static const char* const sequences[] = {"vector",           "array", "deque",         "span",     "list",
                                        "forward_list",     "set",   "unordered_set", "multiset", "small_vector",
                                        "initializer_list", NULL};
static const char* const maps[] = {"map", "unordered_map", "multimap", "unordered_multimap", "flat_map", NULL};
static const char* const standard_members[] = {"size",
                                               "empty",
                                               "begin",
                                               "end",
                                               "cbegin",
                                               "cend",
                                               "rbegin",
                                               "rend",
                                               "data",
                                               "c_str",
                                               "str",
                                               "get",
                                               "reset",
                                               "release",
                                               "swap",
                                               "push_back",
                                               "emplace_back",
                                               "pop_back",
                                               "push_front",
                                               "emplace_front",
                                               "pop_front",
                                               "front",
                                               "back",
                                               "insert",
                                               "emplace",
                                               "erase",
                                               "clear",
                                               "find",
                                               "count",
                                               "contains",
                                               "at",
                                               "resize",
                                               "reserve",
                                               "capacity",
                                               "substr",
                                               "append",
                                               "starts_with",
                                               "ends_with",
                                               "length",
                                               "first",
                                               "second",
                                               "lock",
                                               "use_count",
                                               "value",
                                               "has_value",
                                               "value_or",
                                               "load",
                                               "store",
                                               "exchange",
                                               "fetch_add",
                                               "fetch_sub",
                                               "join",
                                               "detach",
                                               "try_emplace",
                                               "insert_or_assign",
                                               "lower_bound",
                                               "upper_bound",
                                               "assign",
                                               "compare",
                                               "replace",
                                               "rfind",
                                               "find_first_of",
                                               "find_last_of",
                                               "find_first_not_of",
                                               "find_last_not_of",
                                               "shrink_to_fit",
                                               "remove_prefix",
                                               "remove_suffix",
                                               "what",
                                               "emplace_hint",
                                               "extract",
                                               "merge",
                                               "notify_one",
                                               "notify_all",
                                               "wait",
                                               NULL};
static const char* const builtin_types[] = {"auto",    "int",      "char",     "bool",   "float",    "double",
                                            "void",    "long",     "short",    "signed", "unsigned", "wchar_t",
                                            "char8_t", "char16_t", "char32_t", NULL};
static const char* const decl_specifiers[] = {"const",    "static",       "constexpr", "inline", "volatile",
                                              "mutable",  "thread_local", "register",  "extern", "constinit",
                                              "typename", "struct",       "class",     "enum",   "union",
                                              "unsigned", "signed",       "long",      "short",  NULL};
static const char* const attribute_words[] = {"virtual", "explicit", "friend", "nodiscard", "noexcept", NULL};
static const char* const access_words[] = {"public", "protected", "private", "virtual", NULL};
static const char* const control_words[] = {"for", "if", "while", "switch", NULL};
static const char* const alias_qualified_casts[] = {"static_cast", "dynamic_cast",        "reinterpret_cast",
                                                    "const_cast",  "static_pointer_cast", "dynamic_pointer_cast",
                                                    "make_unique", "make_shared",         "allocate_shared",
                                                    NULL};
static const char* const operator_ops[] = {"&&", "||", "==", "!=", "<=", ">=", "?", "+",
                                           "-",  "/",  "%",  "!",  ".",  "->", "=", NULL};

static bool is_smart_pointer(const dd_string s)
{
	return one_of(s, smart_pointers);
}

static bool is_sequence(const dd_string s)
{
	return one_of(s, sequences);
}

static bool is_map(const dd_string s)
{
	return one_of(s, maps);
}

static bool is_builtin(const dd_string s)
{
	return one_of(s, builtin_types);
}

static bool is_decl_specifier(const dd_string s)
{
	return one_of(s, decl_specifiers);
}

static bool is_standard_member(const dd_string s)
{
	return one_of(s, standard_members);
}

static bool is_class_kind(const rt_symbol_kind kind)
{
	return kind == RT_SYM_CLASS || kind == RT_SYM_STRUCT || kind == RT_SYM_UNION;
}

static bool is_name_byte(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tokens of a scan, and the bracket and name helpers over them
// ---------------------------------------------------------------------------------------------------------------------

typedef struct rq_tok
{
	dd_string text;
	uint32_t line;
	uint32_t column;
	rt_token_kind kind;
	rt_keyword kw;
	bool in_directive;
} rq_tok;

typedef struct rtoks
{
	const rq_tok* p;
	size_t n;
} rtoks;

static bool is_punct(const rq_tok* t, const char* text)
{
	return t->kind == RT_TOK_PUNCT && is_text(t->text, text);
}

static bool is_name_tok(const rq_tok* t)
{
	return t->kind == RT_TOK_IDENTIFIER;
}

static bool is_declarator_part(const rq_tok* t)
{
	return is_punct(t, "*") || is_punct(t, "&") || is_punct(t, "&&") || t->kw == RT_KW_CONST ||
	       is_text(t->text, "volatile");
}

// The bracket matching t[at], forward from an opening one; RQ_NPOS for none.
static size_t matching(const rtoks* t, const size_t at, const size_t limit)
{
	if (at >= t->n) return RQ_NPOS;
	const dd_string open = t->p[at].text;
	const char* pair = is_text(open, "(")   ? ")"
	                   : is_text(open, "[") ? "]"
	                   : is_text(open, "{") ? "}"
	                   : is_text(open, "<") ? ">"
	                                        : NULL;
	if (pair == NULL) return RQ_NPOS;
	int32_t depth = 0;
	for (size_t i = at; i < limit && i < t->n; ++i)
	{
		if (t->p[i].kind != RT_TOK_PUNCT) continue;
		if (dd_string_eq(t->p[i].text, open)) ++depth;
		else if (is_text(t->p[i].text, pair) && --depth == 0) return i;
	}
	return RQ_NPOS;
}

// The bracket matching t[at], back from a closing one; RQ_NPOS for none.
static size_t matching_back(const rtoks* t, const size_t at)
{
	if (at >= t->n) return RQ_NPOS;
	const dd_string close = t->p[at].text;
	const char* pair = is_text(close, ")")   ? "("
	                   : is_text(close, "]") ? "["
	                   : is_text(close, "}") ? "{"
	                   : is_text(close, ">") ? "<"
	                                         : NULL;
	if (pair == NULL) return RQ_NPOS;
	int32_t depth = 0;
	for (size_t i = at + 1; i-- > 0;)
	{
		if (t->p[i].kind != RT_TOK_PUNCT) continue;
		if (dd_string_eq(t->p[i].text, close)) ++depth;
		else if (is_text(t->p[i].text, pair) && --depth == 0) return i;
	}
	return RQ_NPOS;
}

static size_t token_at(const rtoks* t, const uint32_t line, const uint32_t column)
{
	for (size_t i = 0; i < t->n; ++i)
		if (t->p[i].line == line && t->p[i].column == column && is_name_tok(&t->p[i])) return i;
	return RQ_NPOS;
}

// How many arguments the call whose ( is at t[open] passes, or -1 where it cannot be told.
static int32_t argument_count(const rtoks* t, const size_t open)
{
	const size_t close = matching(t, open, t->n);
	if (close == RQ_NPOS) return -1;
	if (close == open + 1) return 0;
	int32_t count = 1;
	int32_t nest = 0;
	for (size_t k = open + 1; k < close; ++k)
	{
		if (is_punct(&t->p[k], "(") || is_punct(&t->p[k], "[") || is_punct(&t->p[k], "{")) ++nest;
		else if (is_punct(&t->p[k], ")") || is_punct(&t->p[k], "]") || is_punct(&t->p[k], "}")) --nest;
		else if (is_punct(&t->p[k], ",") && nest == 0) ++count;
	}
	return count;
}

// ---------------------------------------------------------------------------------------------------------------------
// The query: its environment, its caches and the index's readers
// ---------------------------------------------------------------------------------------------------------------------

typedef struct rq_text
{
	uint32_t file;
	dd_string text;
	const size_t* starts;
	size_t count;
} rq_text;

typedef struct rq_vis
{
	uint32_t file;
	uint64_t* bits;
	size_t nbits;
	size_t count;
	rq_list extra; // the overlay's files, by id, as uint32_t
} rq_vis;

typedef struct rq_shape
{
	dd_string cls;
	rq_list params; // dd_string
	rq_list bases;  // rq_type
} rq_shape;

typedef struct rq
{
	const rt_resolve_env* env;
	dd_arena* arena;
	const rt_resolve_index* ix;
	dd_string home;
	const dd_block* tables;
	bool tables_ready;
	rq_list texts;   // rq_text
	rq_list visible; // rq_vis
	rq_list shapes;  // rq_shape
	bool failed;
} rq;

typedef struct rq_type rq_type;
struct rq_type
{
	dd_string name;
	dd_string qualifier;
	const rq_type* args;
	size_t arg_count;
	bool pointer;
	dd_string scope;
	bool written;
	uint32_t file;
};

typedef struct rq_ctx
{
	uint32_t file;
	dd_string scope;
	dd_string cls;
	const rtoks* toks;
	size_t begin;
} rq_ctx;

typedef struct local_scan
{
	size_t found;
	bool at_site;
} local_scan;

static dd_string name_text(const rq* q, const uint32_t id)
{
	return q->ix->name(q->ix->ctx, id);
}

static dd_string path_of(const rq* q, const uint32_t file)
{
	return q->ix->file_path(q->ix->ctx, file);
}

static rt_language lang_of(const rq* q, const uint32_t file)
{
	return q->ix->language(q->ix->ctx, file);
}

static dd_string scope_of(const rq* q, const rt_symbol* s)
{
	return name_text(q, s->scope);
}

static dd_string name_of(const rq* q, const rt_symbol* s)
{
	return name_text(q, s->name);
}

static dd_string concat(rq* q, const dd_string a, const dd_string b)
{
	uint8_t* p = dd_arena_alloc_uninit(q->arena, a.len + b.len, 1);
	if (p == NULL)
	{
		q->failed = true;
		return ld_string_make(NULL, 0);
	}
	if (a.len != 0) memcpy(p, a.p, a.len);
	if (b.len != 0) memcpy(p + a.len, b.p, b.len);
	return ld_string_make(p, a.len + b.len);
}

// The name a symbol is known by: its scope and its name, joined with . for C#, TypeScript and Python, else ::.
static dd_string qualified_name(rq* q, const rt_symbol* s)
{
	const dd_string scope = scope_of(q, s);
	const dd_string name = name_of(q, s);
	if (scope.len == 0) return name;
	const rt_language lang = lang_of(q, s->file);
	const dd_string sep = lang == RT_LANG_CSHARP || lang == RT_LANG_TYPESCRIPT || lang == RT_LANG_PYTHON
	                          ? dd_string_cstr(".")
	                          : dd_string_cstr("::");
	return concat(q, concat(q, scope, sep), name);
}

static bool same_basename(const dd_string path, const dd_string key)
{
	size_t i = path.len;
	while (i > 0 && path.p[i - 1] != '/' && path.p[i - 1] != '\\') --i;
	const size_t n = path.len - i;
	if (n != key.len) return false;
	for (size_t k = 0; k < n; ++k)
	{
		uint8_t c = path.p[i + k];
		uint8_t d = key.p[k];
		if (c >= 'A' && c <= 'Z') c = (uint8_t)(c - 'A' + 'a');
		if (d >= 'A' && d <= 'Z') d = (uint8_t)(d - 'A' + 'a');
		if (c != d) return false;
	}
	return true;
}

// The symbols called name, the overlay's first, copied into the query's list.
static rq_list find(rq* q, const dd_string name)
{
	rq_list out;
	memset(&out, 0, sizeof out);
	rt_symbol_view found;
	found.p = NULL;
	found.len = 0;
	if (q->ix->find(q->ix->ctx, name, q->arena, &found) != DD_OK)
	{
		q->failed = true;
		return out;
	}
	for (size_t i = 0; i < found.len; ++i)
		if (!rq_push(q->arena, &out, sizeof(rt_symbol), &found.p[i]))
		{
			q->failed = true;
			break;
		}
	return out;
}

static void sym_add(rq* q, rq_list* list, const rt_symbol* s)
{
	if (!rq_push(q->arena, list, sizeof(rt_symbol), s)) q->failed = true;
}

static const rt_symbol* sym_at(const rq_list* list, const size_t i)
{
	return (const rt_symbol*)list->p + i;
}

static size_t sym_count(const rq_list* list)
{
	return list->len / sizeof(rt_symbol);
}

// The frozen include tables: the index's RRSV when the state holds one, else built in the query's scratch from the index's
// readers, which answers the same.
static const dd_block* query_tables(rq* q)
{
	if (q->tables_ready) return q->tables;
	q->tables_ready = true;
	if (q->env->tables != NULL)
	{
		q->tables = q->env->tables;
		return q->tables;
	}
	const size_t n = q->ix->frozen_count(q->ix->ctx);
	rt_source* sources = dd_arena_array(q->arena, n + 1, sizeof(rt_source), _Alignof(rt_source));
	uint32_t* sym_off = dd_arena_array(q->arena, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* inc_off = dd_arena_array(q->arena, n + 1, sizeof(uint32_t), _Alignof(uint32_t));
	if (sources == NULL || sym_off == NULL || inc_off == NULL)
	{
		q->failed = true;
		return NULL;
	}
	size_t total = 0;
	for (size_t f = 0; f < n; ++f) total += q->ix->includes(q->ix->ctx, (uint32_t)f).len;
	rt_include* incs = dd_arena_array(q->arena, total + 1, sizeof(rt_include), _Alignof(rt_include));
	if (incs == NULL)
	{
		q->failed = true;
		return NULL;
	}
	size_t at = 0;
	sym_off[0] = 0;
	inc_off[0] = 0;
	for (size_t f = 0; f < n; ++f)
	{
		sources[f].path = path_of(q, (uint32_t)f);
		sources[f].size = 0;
		sym_off[f + 1] = sym_off[f] + (uint32_t)q->ix->in_file(q->ix->ctx, (uint32_t)f).len;
		const rt_include_view inc = q->ix->includes(q->ix->ctx, (uint32_t)f);
		for (size_t k = 0; k < inc.len; ++k) incs[at + k] = inc.p[k];
		at += inc.len;
		inc_off[f + 1] = (uint32_t)at;
	}
	rt_resolve_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.files.p = sources;
	draft.files.len = n;
	draft.name = q->ix->name;
	draft.name_ctx = q->ix->ctx;
	draft.symbol_offsets.p = sym_off;
	draft.symbol_offsets.len = n + 1;
	draft.includes.p = incs;
	draft.includes.len = total;
	draft.include_offsets.p = inc_off;
	draft.include_offsets.len = n + 1;
	if (rt_resolve_build_scratch(&draft, q->arena, &q->tables) != DD_OK)
	{
		q->failed = true;
		q->tables = NULL;
	}
	return q->tables;
}

static bool src_find_exact(const void* ctx, const dd_string path, uint32_t* file)
{
	const rq* q = ctx;
	return q->ix->find_file(q->ix->ctx, path, file);
}

static dd_string src_path(const void* ctx, const uint32_t file)
{
	return path_of(ctx, file);
}

// The files whose basename is key, in lookup order: the frozen ones from the tables, then the overlay's.
static rt_u32_view src_named(const void* ctx, const dd_string key, dd_arena* scratch)
{
	const rq* q = ctx;
	const rt_u32_view frozen = rt_resolve_named(q->tables, key);
	const rt_u32_view overlay = q->ix->overlay_files(q->ix->ctx, scratch);
	rt_u32_view view = {NULL, 0};
	uint32_t* out = dd_arena_array(scratch, frozen.len + overlay.len + 1, sizeof(uint32_t), _Alignof(uint32_t));
	if (out == NULL) return view;
	size_t n = 0;
	for (size_t i = 0; i < frozen.len; ++i) out[n++] = frozen.p[i];
	for (size_t i = 0; i < overlay.len; ++i)
		if (same_basename(path_of(q, overlay.p[i]), key)) out[n++] = overlay.p[i];
	view.p = out;
	view.len = n;
	return view;
}

static bool overlay_name_hit(rq* q, const dd_string name)
{
	const rt_u32_view overlay = q->ix->overlay_files(q->ix->ctx, q->arena);
	for (size_t i = 0; i < overlay.len; ++i)
		if (same_basename(path_of(q, overlay.p[i]), name)) return true;
	return false;
}

// A file's include, as its target: the tables when the file is frozen and no overlay file shares the name, else the lookup.
static uint32_t include_target(rq* q, const uint32_t from, const size_t k, const rt_include inc)
{
	const dd_string name = name_text(q, inc.name);
	const dd_block* tables = query_tables(q);
	if (from < q->ix->frozen_count(q->ix->ctx) && !overlay_name_hit(q, name)) return rt_resolve_target(tables, from, k);
	const rt_resolve_src src = {q, src_find_exact, src_path, src_named};
	return rt_resolve_include_from(&src, q->arena, from, name);
}

static rq_text file_text(rq* q, const uint32_t file)
{
	rq_text out;
	memset(&out, 0, sizeof out);
	for (size_t i = 0; i < RQ_COUNT(q->texts, rq_text); ++i)
		if (RQ_AT(q->texts, rq_text, i).file == file) return RQ_AT(q->texts, rq_text, i);
	out.file = file;
	out.text = q->env->text.text(q->env->text.ctx, file, q->arena);
	size_t count = 1;
	for (size_t i = 0; i < out.text.len; ++i)
		if (out.text.p[i] == '\n') ++count;
	size_t* starts = dd_arena_array(q->arena, count, sizeof(size_t), _Alignof(size_t));
	if (starts == NULL)
	{
		q->failed = true;
		return out;
	}
	size_t at = 1;
	starts[0] = 0;
	for (size_t i = 0; i < out.text.len; ++i)
		if (out.text.p[i] == '\n') starts[at++] = i + 1;
	out.starts = starts;
	out.count = count;
	if (!rq_push(q->arena, &q->texts, sizeof out, &out)) q->failed = true;
	return out;
}

// The tokens of a file from line first up to byte end, without comments; their lines are the file's own.
static rtoks scan(rq* q, const rq_text* file, const uint32_t first, const size_t end)
{
	rtoks out;
	memset(&out, 0, sizeof out);
	if (first >= file->count) return out;
	const size_t begin = file->starts[first];
	const size_t stop = end < file->text.len ? end : file->text.len;
	if (stop <= begin) return out;
	const dd_string sub = ld_string_make(file->text.p + begin, stop - begin);
	rt_lexer lexer;
	rt_token tok;
	rq_list list;
	memset(&list, 0, sizeof list);
	rt_lex_init(&lexer, sub);
	while (rt_lex_next(&lexer, &tok))
	{
		if (tok.kind == RT_TOK_COMMENT) continue;
		rq_tok t;
		t.text = rt_token_text(sub, &tok);
		t.line = tok.line + first;
		t.column = tok.column;
		t.kind = tok.kind;
		t.kw = tok.keyword;
		t.in_directive = tok.in_directive;
		if (!rq_push(q->arena, &list, sizeof t, &t))
		{
			q->failed = true;
			break;
		}
	}
	out.p = (const rq_tok*)list.p;
	out.n = list.len / sizeof(rq_tok);
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Visibility: the files a file sees through its #includes
// ---------------------------------------------------------------------------------------------------------------------

static bool vis_has(const rq_vis* v, const uint32_t file)
{
	if (file < v->nbits) return ((v->bits[file / 64] >> (file % 64)) & 1u) != 0;
	for (size_t i = 0; i < RQ_COUNT(v->extra, uint32_t); ++i)
		if (RQ_AT(v->extra, uint32_t, i) == file) return true;
	return false;
}

static bool vis_insert(rq* q, rq_vis* v, const uint32_t file)
{
	if (vis_has(v, file)) return false;
	if (file < v->nbits) v->bits[file / 64] |= (uint64_t)1 << (file % 64);
	else if (!rq_push(q->arena, &v->extra, sizeof(uint32_t), &file))
	{
		q->failed = true;
		return false;
	}
	++v->count;
	return true;
}

// The index of file's visible set in q->visible, or SIZE_MAX when the set cannot be made.
// This breadth-first walk over the includes is bounded as cpp_resolve.cpp bounds it.
static size_t visible_index(rq* q, const uint32_t file)
{
	for (size_t i = 0; i < RQ_COUNT(q->visible, rq_vis); ++i)
		if (RQ_AT(q->visible, rq_vis, i).file == file) return i;
	rq_vis v;
	memset(&v, 0, sizeof v);
	v.file = file;
	v.nbits = q->ix->frozen_count(q->ix->ctx);
	v.bits = dd_arena_array(q->arena, v.nbits / 64 + 1, sizeof(uint64_t), _Alignof(uint64_t));
	if (v.bits == NULL || !rq_push(q->arena, &q->visible, sizeof v, &v))
	{
		q->failed = true;
		return SIZE_MAX;
	}
	const size_t index = RQ_COUNT(q->visible, rq_vis) - 1;
	vis_insert(q, &RQ_AT(q->visible, rq_vis, index), file);
	rq_list queue;
	memset(&queue, 0, sizeof queue);
	if (!rq_push(q->arena, &queue, sizeof(uint32_t), &file))
	{
		q->failed = true;
		return index;
	}
	for (size_t qi = 0; qi < RQ_COUNT(queue, uint32_t) && RQ_AT(q->visible, rq_vis, index).count < RQ_MAX_VISIBLE; ++qi)
	{
		const uint32_t current = RQ_AT(queue, uint32_t, qi);
		const rt_include_view incs = q->ix->includes(q->ix->ctx, current);
		for (size_t k = 0; k < incs.len; ++k)
		{
			const uint32_t to = include_target(q, current, k, incs.p[k]);
			if (to != RT_RESOLVE_NO_FILE && vis_insert(q, &RQ_AT(q->visible, rq_vis, index), to))
				if (!rq_push(q->arena, &queue, sizeof(uint32_t), &to)) q->failed = true;
		}
	}
	return index;
}

static bool sees(rq* q, const uint32_t file, const uint32_t other)
{
	if (file == other) return true;
	if (file == RT_RESOLVE_NO_FILE) return false;
	const size_t index = visible_index(q, file);
	return index != SIZE_MAX && vis_has(&RQ_AT(q->visible, rq_vis, index), other);
}

// Whether a guess may be in a file: one under the folder the name's file is worked on in.
static bool near(rq* q, const uint32_t file)
{
	if (q->home.len == 0) return true;
	dd_string path;
	if (rt_resolve_normal(path_of(q, file), q->arena, &path) != DD_OK) return false;
	return path.len >= q->home.len && memcmp(path.p, q->home.p, q->home.len) == 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// The qualifier before a name, and the scope a qualifier names
// ---------------------------------------------------------------------------------------------------------------------

dd_status rt_qualifier_before(const dd_string line, const size_t start, bool* member, dd_arena* arena, dd_string* out)
{
	*member = false;
	dd_string parts[64];
	size_t count = 0;
	bool global = false;
	size_t at = start < line.len ? start : line.len;
	for (;;)
	{
		while (at > 0 && (line.p[at - 1] == ' ' || line.p[at - 1] == '\t')) --at;
		if (at < 2 || line.p[at - 1] != ':' || line.p[at - 2] != ':')
		{
			if (count == 0)
				*member = (at >= 1 && line.p[at - 1] == '.') ||
				          (at >= 2 && line.p[at - 1] == '>' && line.p[at - 2] == '-');
			break;
		}
		at -= 2;
		while (at > 0 && (line.p[at - 1] == ' ' || line.p[at - 1] == '\t')) --at;
		if (at > 0 && line.p[at - 1] == '>')
		{
			int32_t depth = 0;
			while (at > 0)
			{
				const uint8_t c = line.p[--at];
				if (c == '>') ++depth;
				else if (c == '<' && --depth == 0) break;
			}
			while (at > 0 && (line.p[at - 1] == ' ' || line.p[at - 1] == '\t')) --at;
		}
		const size_t end = at;
		while (at > 0 && is_name_byte(line.p[at - 1])) --at;
		if (at == end)
		{
			global = true;
			break;
		}
		if (count == 64) break;
		parts[count++] = ld_string_sub(line, at, end - at);
	}

	// The parts run from the name outward: the outermost comes last, and it is written first.
	size_t total = 2;
	for (size_t i = 0; i < count; ++i) total += parts[i].len + 2;
	uint8_t* buf = dd_arena_alloc_uninit(arena, total, 1);
	if (buf == NULL) return DD_NO_MEMORY;
	size_t len = 0;
	if (global)
	{
		buf[len++] = ':';
		buf[len++] = ':';
	}
	for (size_t i = count; i-- > 0;)
	{
		const bool joined = len != 0 && !(global && len == 2);
		if (joined)
		{
			buf[len++] = ':';
			buf[len++] = ':';
		}
		if (parts[i].len != 0) memcpy(buf + len, parts[i].p, parts[i].len);
		len += parts[i].len;
	}
	*out = ld_string_make(buf, len);
	return DD_OK;
}

bool rt_scope_matches(const dd_string scope, const dd_string qualifier)
{
	if (starts_with(qualifier, "::")) return dd_string_eq(scope, ld_string_sub(qualifier, 2, qualifier.len - 2));
	if (dd_string_eq(scope, qualifier)) return true;
	if (scope.len <= qualifier.len + 2 || scope.len < qualifier.len) return false;
	const dd_string tail = ld_string_sub(scope, scope.len - qualifier.len, qualifier.len);
	return dd_string_eq(tail, qualifier) && is_text(ld_string_sub(scope, scope.len - qualifier.len - 2, 2), "::");
}

// Whether code in scope is inside outer: the global scope holds everything, a::b holds a::b::c but not a::bc.
static bool is_within(const dd_string scope, const dd_string outer)
{
	return outer.len == 0 || dd_string_eq(scope, outer) ||
	       (scope.len > outer.len + 1 && starts_with(scope, "") && memcmp(scope.p, outer.p, outer.len) == 0 &&
	        scope.p[outer.len] == ':' && scope.p[outer.len + 1] == ':');
}

static dd_string last_part(const dd_string qualified)
{
	for (size_t i = qualified.len; i >= 2; --i)
		if (qualified.p[i - 2] == ':' && qualified.p[i - 1] == ':')
			return ld_string_sub(qualified, i, qualified.len - i);
	return qualified;
}

static dd_string qualifier_part(const dd_string qualified)
{
	for (size_t i = qualified.len; i >= 2; --i)
		if (qualified.p[i - 2] == ':' && qualified.p[i - 1] == ':') return ld_string_sub(qualified, 0, i - 2);
	return ld_string_make(NULL, 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Types as they are written: their names, template arguments and pointers
// ---------------------------------------------------------------------------------------------------------------------

static rq_type make_type(const dd_string name, const dd_string qualifier)
{
	rq_type t;
	memset(&t, 0, sizeof t);
	t.name = name;
	t.qualifier = qualifier;
	return t;
}

static rq_type written_in(rq* q, rq_type type, const dd_string scope, const uint32_t file)
{
	type.scope = scope;
	type.file = file;
	type.written = true;
	if (type.arg_count != 0)
	{
		rq_type* args = dd_arena_array(q->arena, type.arg_count, sizeof(rq_type), _Alignof(rq_type));
		if (args == NULL)
		{
			q->failed = true;
			type.arg_count = 0;
			type.args = NULL;
			return type;
		}
		for (size_t i = 0; i < type.arg_count; ++i) args[i] = written_in(q, type.args[i], scope, file);
		type.args = args;
	}
	return type;
}

static rq_type parse_type(rq* q, const rtoks* t, size_t* i, const size_t end, const int32_t depth);

// A template's arguments, from the < at t[open] to its matching >, each one a type.
static const rq_type* parse_arguments(rq* q, const rtoks* t, const size_t open, const size_t close, const int32_t depth,
                                      size_t* count)
{
	rq_list out;
	memset(&out, 0, sizeof out);
	size_t i = open + 1;
	while (i < close)
	{
		const size_t from = i;
		const rq_type arg = parse_type(q, t, &i, close, depth + 1);
		if (!rq_push(q->arena, &out, sizeof arg, &arg)) q->failed = true;
		int32_t nest = 0;
		for (; i < close; ++i)
		{
			if (is_punct(&t->p[i], "(") || is_punct(&t->p[i], "<") || is_punct(&t->p[i], "[")) ++nest;
			else if (is_punct(&t->p[i], ")") || is_punct(&t->p[i], ">") || is_punct(&t->p[i], "]")) --nest;
			else if (is_punct(&t->p[i], ",") && nest == 0) break;
		}
		if (i < close && is_punct(&t->p[i], ",")) ++i;
		if (i == from) ++i;
	}
	*count = RQ_COUNT(out, rq_type);
	return (const rq_type*)out.p;
}

// The type written forward from t[*i] up to end: cv and elaborations, a qualified name with its template's arguments, then * and &.
static rq_type parse_type(rq* q, const rtoks* t, size_t* i, const size_t end, const int32_t depth)
{
	rq_type out = make_type(ld_string_make(NULL, 0), ld_string_make(NULL, 0));
	while (*i < end && is_name_tok(&t->p[*i]) && is_decl_specifier(t->p[*i].text) && !is_builtin(t->p[*i].text)) ++*i;
	if (*i < end && is_punct(&t->p[*i], "::")) ++*i;
	while (*i < end && is_name_tok(&t->p[*i]))
	{
		if (out.name.len != 0)
		{
			if (out.qualifier.len != 0) out.qualifier = concat(q, out.qualifier, dd_string_cstr("::"));
			out.qualifier = concat(q, out.qualifier, out.name);
		}
		out.name = t->p[*i].text;
		out.args = NULL;
		out.arg_count = 0;
		++*i;
		if (*i < end && is_punct(&t->p[*i], "<") && depth < 6)
		{
			const size_t close = matching(t, *i, end);
			if (close == RQ_NPOS) break;
			out.args = parse_arguments(q, t, *i, close, depth, &out.arg_count);
			*i = close + 1;
		}
		if (*i + 1 < end && is_punct(&t->p[*i], "::") && is_name_tok(&t->p[*i + 1]))
		{
			++*i;
			continue;
		}
		break;
	}
	while (*i < end && is_declarator_part(&t->p[*i]))
	{
		if (is_punct(&t->p[*i], "*")) out.pointer = true;
		++*i;
	}
	return out;
}

// The names of a template's parameters, between the < at t[open] and the > at t[close]: template <class T, int N = 3> names T and N.
static rq_list template_parameters(rq* q, const rtoks* t, const size_t open, const size_t close)
{
	rq_list out;
	memset(&out, 0, sizeof out);
	for (size_t k = open + 1; k < close; ++k)
	{
		const bool ends = k + 1 == close || is_punct(&t->p[k + 1], ",") || is_punct(&t->p[k + 1], "=");
		if (is_name_tok(&t->p[k]) && t->p[k].kw == RT_KW_NONE && ends)
			if (!rq_push(q->arena, &out, sizeof(dd_string), &t->p[k].text)) q->failed = true;
		if (k + 1 < close && is_punct(&t->p[k + 1], "="))
			for (int32_t nest = 0; k + 1 < close; ++k)
			{
				if (is_punct(&t->p[k + 1], "<") || is_punct(&t->p[k + 1], "(")) ++nest;
				else if (is_punct(&t->p[k + 1], ">") || is_punct(&t->p[k + 1], ")")) --nest;
				else if (nest == 0 && is_punct(&t->p[k + 1], ",")) break;
			}
	}
	return out;
}

// Where a type's template parameters stand, what it was made with for them.
static rq_type substitute(rq* q, rq_type type, const rq_list* params, const rq_type* given, const size_t given_count)
{
	if (type.qualifier.len == 0 && type.arg_count == 0)
	{
		size_t k = 0;
		const size_t count = RQ_COUNT(*params, dd_string);
		while (k < count && !dd_string_eq(RQ_AT(*params, dd_string, k), type.name)) ++k;
		if (k < count && k < given_count)
		{
			const bool pointer = type.pointer;
			type = given[k];
			type.pointer = type.pointer || pointer;
			return type;
		}
	}
	if (type.arg_count != 0)
	{
		rq_type* args = dd_arena_array(q->arena, type.arg_count, sizeof(rq_type), _Alignof(rq_type));
		if (args == NULL)
		{
			q->failed = true;
			return type;
		}
		for (size_t i = 0; i < type.arg_count; ++i) args[i] = substitute(q, type.args[i], params, given, given_count);
		type.args = args;
	}
	return type;
}

// Whether what lies between t[open] and t[close] reads as a template's arguments rather than a comparison.
static bool looks_like_template_arguments(const rtoks* t, const size_t open, const size_t close)
{
	size_t nest = 0;
	for (size_t k = open + 1; k < close; ++k)
	{
		if (is_punct(&t->p[k], "(")) ++nest;
		else if (is_punct(&t->p[k], ")") && nest > 0) --nest;
		else if (nest == 0 && t->p[k].kind == RT_TOK_PUNCT && one_of(t->p[k].text, operator_ops)) return false;
	}
	return true;
}

// Where the type of the name at t[d] starts; RQ_NPOS where nothing before it is a type.
static size_t type_start(const rtoks* t, const size_t d)
{
	if (d == 0 || d == RQ_NPOS || d >= t->n) return RQ_NPOS;
	size_t j = d - 1;
	while (j > 0 && is_declarator_part(&t->p[j])) --j;
	if (is_punct(&t->p[j], ">"))
	{
		const size_t open = matching_back(t, j);
		if (open == RQ_NPOS || open == 0 || !looks_like_template_arguments(t, open, j)) return RQ_NPOS;
		j = open - 1;
	}
	if (!is_name_tok(&t->p[j]) || (t->p[j].kw != RT_KW_NONE && !is_builtin(t->p[j].text))) return RQ_NPOS;
	while (j >= 2 && is_punct(&t->p[j - 1], "::") && is_name_tok(&t->p[j - 2])) j -= 2;
	if (j >= 1 && is_punct(&t->p[j - 1], "::")) --j;
	return j;
}

// Whether the name at t[i] is declared there: a local, a parameter, a structured binding, or a type declared in the function.
static bool declares(const rtoks* t, const size_t i, const int32_t inside, const bool after_comma)
{
	if (t->p[i].kind != RT_TOK_IDENTIFIER || t->p[i].kw != RT_KW_NONE || i == 0 || i + 1 >= t->n) return false;
	const rq_tok* next = &t->p[i + 1];
	if (next->kind != RT_TOK_PUNCT) return false;
	const rq_tok* prev = &t->p[i - 1];
	if ((is_punct(prev, "[") || is_punct(prev, ",")) && (is_punct(next, ",") || is_punct(next, "]")))
	{
		for (size_t k = i - 1; k > 0; --k)
		{
			if (is_punct(&t->p[k], "["))
				return t->p[k - 1].kw == RT_KW_AUTO || is_punct(&t->p[k - 1], "&") || is_punct(&t->p[k - 1], "&&");
			if (t->p[k].kind != RT_TOK_IDENTIFIER && !is_punct(&t->p[k], ",")) break;
		}
	}
	bool follows;
	if (inside == PK_PARAMETERS)
		follows = is_text(next->text, ",") || is_text(next->text, ")") || is_text(next->text, "=") ||
		          is_text(next->text, "[");
	else if (inside == PK_CONDITION)
		follows = is_text(next->text, "=") || is_text(next->text, "{") || is_text(next->text, ":") ||
		          is_text(next->text, ";");
	else
		follows = is_text(next->text, "=") || is_text(next->text, ";") || is_text(next->text, ",") ||
		          is_text(next->text, "{") || is_text(next->text, "(") || is_text(next->text, "[");
	if (!follows) return false;
	if (prev->kw == RT_KW_USING || prev->kw == RT_KW_STRUCT || prev->kw == RT_KW_CLASS || prev->kw == RT_KW_ENUM ||
	    prev->kw == RT_KW_UNION)
		return inside == PK_NONE;
	if (is_punct(prev, "[")) return false;
	if (is_punct(prev, ",")) return after_comma && inside == PK_NONE;
	const size_t start = type_start(t, i);
	if (start == RQ_NPOS) return false;
	if (inside != PK_PARAMETERS && t->p[start].kw != RT_KW_AUTO)
		for (size_t k = start + 1; k < i; ++k)
			if (is_punct(&t->p[k], "&&")) return false;
	size_t k = start;
	while (k > 0 && is_name_tok(&t->p[k - 1]) && is_decl_specifier(t->p[k - 1].text)) --k;
	if (k == 0) return inside == PK_NONE;
	const rq_tok* before = &t->p[k - 1];
	if (is_punct(before, "(") || is_punct(before, ",")) return inside == PK_PARAMETERS || inside == PK_CONDITION;
	if (is_punct(before, ";")) return inside == PK_NONE || inside == PK_CONDITION;
	if (is_punct(before, "{") || is_punct(before, "}") || is_punct(before, ":")) return inside == PK_NONE;
	return false;
}

// The declaration of name in scope at t[site]: blocks hide what they declare once they close, and what a for, an if, a while, a
// catch or a lambda declares in its parentheses belongs to the block after them.
typedef struct sl_decl
{
	size_t token;
	int32_t depth;
} sl_decl;

typedef struct sl_frame
{
	size_t paren_base;
	bool declaring;
} sl_frame;

static local_scan scan_locals(rq* q, const rtoks* t, const size_t begin, const size_t site, const dd_string name)
{
	local_scan out;
	out.found = RQ_NPOS;
	out.at_site = false;
	rq_list visible;
	rq_list pending;
	rq_list frames;
	rq_list parens;
	memset(&visible, 0, sizeof visible);
	memset(&pending, 0, sizeof pending);
	memset(&frames, 0, sizeof frames);
	memset(&parens, 0, sizeof parens);
	bool pending_ready = false;
	int32_t depth = 0;
	bool in_signature = true;
	bool parameters_done = false;
	const sl_frame first = {0, false};
	if (!rq_push(q->arena, &frames, sizeof first, &first))
	{
		q->failed = true;
		return out;
	}
	for (size_t i = begin; i <= site && i < t->n; ++i)
	{
		const rq_tok* tok = &t->p[i];
		if (tok->in_directive) continue;
		const size_t fi = RQ_COUNT(frames, sl_frame) - 1;
		const size_t pcount = RQ_COUNT(parens, uint8_t) - RQ_AT(frames, sl_frame, fi).paren_base;
		if (tok->kind == RT_TOK_PUNCT)
		{
			if (is_text(tok->text, "("))
			{
				uint8_t kind = PK_OTHER;
				if (in_signature && !parameters_done && RQ_COUNT(frames, sl_frame) == 1 && pcount == 0)
					kind = PK_PARAMETERS;
				else if (i > 0 && (is_punct(&t->p[i - 1], "]") || is_text(t->p[i - 1].text, "catch")))
					kind = PK_PARAMETERS;
				else if (i > 0 && one_of(t->p[i - 1].text, control_words)) kind = PK_CONDITION;
				if (!rq_push(q->arena, &parens, 1, &kind)) q->failed = true;
			}
			else if (is_text(tok->text, ")"))
			{
				if (pcount == 0) continue;
				const uint8_t kind = RQ_AT(parens, uint8_t, RQ_COUNT(parens, uint8_t) - 1);
				parens.len -= 1;
				if (in_signature && !parameters_done && RQ_COUNT(frames, sl_frame) == 1 && pcount == 1)
					parameters_done = true;
				else if (kind != PK_OTHER && RQ_COUNT(pending, sl_decl) != 0) pending_ready = true;
			}
			else if (is_text(tok->text, "{"))
			{
				++depth;
				if (RQ_COUNT(frames, sl_frame) == 1 && pcount == 0) in_signature = false;
				RQ_AT(frames, sl_frame, fi).declaring = false;
				const sl_frame nested = {RQ_COUNT(parens, uint8_t), false};
				if (!rq_push(q->arena, &frames, sizeof nested, &nested)) q->failed = true;
				if (pending_ready)
				{
					const size_t n = RQ_COUNT(pending, sl_decl);
					for (size_t k = 0; k < n; ++k)
					{
						sl_decl d = RQ_AT(pending, sl_decl, k);
						d.depth = depth;
						if (!rq_push(q->arena, &visible, sizeof d, &d)) q->failed = true;
					}
					pending.len = 0;
					pending_ready = false;
				}
			}
			else if (is_text(tok->text, "}"))
			{
				size_t kept = 0;
				for (size_t k = 0; k < RQ_COUNT(visible, sl_decl); ++k)
				{
					const sl_decl d = RQ_AT(visible, sl_decl, k);
					if (d.depth != depth)
					{
						RQ_AT(visible, sl_decl, kept) = d;
						++kept;
					}
				}
				visible.len = kept * sizeof(sl_decl);
				if (RQ_COUNT(frames, sl_frame) > 1)
				{
					const sl_frame popped = RQ_AT(frames, sl_frame, RQ_COUNT(frames, sl_frame) - 1);
					frames.len -= sizeof(sl_frame);
					parens.len = popped.paren_base;
				}
				if (depth > 0) --depth;
				RQ_AT(frames, sl_frame, RQ_COUNT(frames, sl_frame) - 1).declaring = false;
				if (pending_ready)
				{
					pending.len = 0;
					pending_ready = false;
				}
			}
			else if (is_text(tok->text, ";") && pcount == 0)
			{
				RQ_AT(frames, sl_frame, fi).declaring = false;
				if (pending_ready)
				{
					pending.len = 0;
					pending_ready = false;
				}
			}
			continue;
		}
		if (tok->kind != RT_TOK_IDENTIFIER || tok->kw != RT_KW_NONE) continue;

		const int32_t inside = pcount == 0 ? PK_NONE : RQ_AT(parens, uint8_t, RQ_COUNT(parens, uint8_t) - 1);
		const bool after_comma = RQ_AT(frames, sl_frame, fi).declaring && pcount == 0 && is_punct(&t->p[i - 1], ",");
		if (!declares(t, i, inside, after_comma)) continue;
		if (pcount == 0) RQ_AT(frames, sl_frame, fi).declaring = true;
		if (!dd_string_eq(tok->text, name)) continue;
		if (i == site)
		{
			out.found = i;
			out.at_site = true;
			return out;
		}
		const sl_decl d = {i, depth};
		if (in_signature && !parameters_done && RQ_COUNT(frames, sl_frame) == 1 && pcount == 1)
		{
			const sl_decl param = {i, 0};
			if (!rq_push(q->arena, &visible, sizeof param, &param)) q->failed = true;
		}
		else if (pcount != 0)
		{
			if (!rq_push(q->arena, &pending, sizeof d, &d)) q->failed = true;
		}
		else if (!rq_push(q->arena, &visible, sizeof d, &d)) q->failed = true;
	}
	for (size_t k = 0; k < RQ_COUNT(visible, sl_decl); ++k)
	{
		const sl_decl d = RQ_AT(visible, sl_decl, k);
		if (out.found == RQ_NPOS || d.token > out.found) out.found = d.token;
	}
	for (size_t k = 0; k < RQ_COUNT(pending, sl_decl); ++k)
	{
		const sl_decl d = RQ_AT(pending, sl_decl, k);
		if (out.found == RQ_NPOS || d.token > out.found) out.found = d.token;
	}
	return out;
}

// Where the postfix expression ending at t[last] starts: names joined by . -> and ::, calls with their template arguments, and
// subscripts; RQ_NPOS where it is not one.
static size_t chain_start(const rtoks* t, const size_t last)
{
	if (last == RQ_NPOS || last >= t->n) return RQ_NPOS;
	size_t j = last;
	for (;;)
	{
		if (is_punct(&t->p[j], ")") || is_punct(&t->p[j], "]"))
		{
			const size_t open = matching_back(t, j);
			if (open == RQ_NPOS || open == 0) return RQ_NPOS;
			j = open - 1;
			if (is_punct(&t->p[j], ">"))
			{
				const size_t angle = matching_back(t, j);
				if (angle == RQ_NPOS || angle == 0) return RQ_NPOS;
				j = angle - 1;
			}
			if (!is_name_tok(&t->p[j]) && !is_punct(&t->p[j], ")") && !is_punct(&t->p[j], "]")) return open;
			continue;
		}
		if (!is_name_tok(&t->p[j])) return RQ_NPOS;
		if (j >= 2 && (is_punct(&t->p[j - 1], ".") || is_punct(&t->p[j - 1], "->") || is_punct(&t->p[j - 1], "::")))
		{
			if (is_punct(&t->p[j - 1], "::") && !is_name_tok(&t->p[j - 2]) && !is_punct(&t->p[j - 2], ">"))
				return j - 1;
			j -= 2;
			continue;
		}
		return j;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes, their members and bases, and what a type names
// ---------------------------------------------------------------------------------------------------------------------

static bool declared_type(rq* q, const rt_symbol* s, int32_t depth, rq_list* parameters, rq_type* out);
static bool expression_type(rq* q, const rq_ctx* c, size_t from, size_t end, int32_t depth, rq_type* out);
static bool evaluate(rq* q, const rq_ctx* c, size_t from, size_t to, int32_t depth, rq_type* out);
static bool local_type(rq* q, const rq_ctx* c, size_t d, int32_t depth, rq_type* out);
static bool binding_type(rq* q, const rq_ctx* c, size_t d, int32_t depth, rq_type* out);
static rq_list unqualified(rq* q, const rq_ctx* c, dd_string name, rt_resolve_basis* basis);
static rq_list qualified(rq* q, const rq_ctx* c, dd_string qualifier, dd_string name, rt_resolve_basis* basis);

static bool contains_text(const dd_string s, const char* sub)
{
	const size_t n = strlen(sub);
	if (n == 0) return true;
	for (size_t i = 0; i + n <= s.len; ++i)
		if (memcmp(s.p + i, sub, n) == 0) return true;
	return false;
}

static rq_list in_scope(rq* q, const dd_string scope, const dd_string name)
{
	rq_list out;
	memset(&out, 0, sizeof out);
	const rq_list all = find(q, name);
	for (size_t i = 0; i < sym_count(&all); ++i)
		if (dd_string_eq(scope_of(q, sym_at(&all, i)), scope)) sym_add(q, &out, sym_at(&all, i));
	return out;
}

static size_t shape_index(rq* q, const dd_string cls)
{
	for (size_t i = 0; i < RQ_COUNT(q->shapes, rq_shape); ++i)
		if (dd_string_eq(RQ_AT(q->shapes, rq_shape, i).cls, cls)) return i;
	rq_shape shape;
	memset(&shape, 0, sizeof shape);
	shape.cls = cls;
	const rq_list found = find(q, last_part(cls));
	for (size_t k = 0; k < sym_count(&found); ++k)
	{
		const rt_symbol* s = sym_at(&found, k);
		if (!is_class_kind(s->kind) || (s->flags & RT_SYMBOL_DEFINITION) == 0 ||
		    !dd_string_eq(qualified_name(q, s), cls))
			continue;
		const rq_text ft = file_text(q, s->file);
		if (ft.text.len == 0 || s->line >= ft.count) continue;
		const uint32_t first = s->line >= 4 ? s->line - 4 : 0u;
		const size_t end_line = (size_t)s->line + 8 < ft.count ? (size_t)s->line + 8 : ft.count;
		const rtoks toks = scan(q, &ft, first, end_line < ft.count ? ft.starts[end_line] : ft.text.len);
		size_t i = token_at(&toks, s->line, s->column);
		if (i == RQ_NPOS) continue;
		if (i >= 2 && (toks.p[i - 1].kw == RT_KW_CLASS || toks.p[i - 1].kw == RT_KW_STRUCT) &&
		    is_punct(&toks.p[i - 2], ">"))
		{
			const size_t open = matching_back(&toks, i - 2);
			if (open != RQ_NPOS && open > 0 && toks.p[open - 1].kw == RT_KW_TEMPLATE)
				shape.params = template_parameters(q, &toks, open, i - 2);
		}
		for (++i; i < toks.n && !is_punct(&toks.p[i], ":") && !is_punct(&toks.p[i], "{") && !is_punct(&toks.p[i], ";");
		     ++i)
		{
		}
		if (i < toks.n && is_punct(&toks.p[i], ":"))
		{
			const dd_string own_scope = scope_of(q, s);
			for (++i; i < toks.n && !is_punct(&toks.p[i], "{");)
			{
				while (i < toks.n && one_of(toks.p[i].text, access_words)) ++i;
				rq_type base = parse_type(q, &toks, &i, toks.n, 0);
				if (base.name.len != 0)
				{
					base = written_in(q, base, own_scope, s->file);
					if (!rq_push(q->arena, &shape.bases, sizeof base, &base)) q->failed = true;
				}
				while (i < toks.n && !is_punct(&toks.p[i], ",") && !is_punct(&toks.p[i], "{")) ++i;
				if (i < toks.n && is_punct(&toks.p[i], ",")) ++i;
			}
		}
		break;
	}
	if (!rq_push(q->arena, &q->shapes, sizeof shape, &shape)) q->failed = true;
	return RQ_COUNT(q->shapes, rq_shape) - 1;
}

// The class a type names, as its qualified name: looked up from where the type was written, else from site_file, and the scope
// holds first, then the candidate sharing most of its path.
static bool class_named(rq* q, rq_type type, const uint32_t site_file, dd_string scope, dd_string* out)
{
	const uint32_t file = type.written ? type.file : site_file;
	if (type.written) scope = type.scope;
	dd_string here = ld_string_make(NULL, 0);
	if (file != RT_RESOLVE_NO_FILE && rt_resolve_normal(path_of(q, file), q->arena, &here) != DD_OK)
	{
		q->failed = true;
		return false;
	}
	bool found = false;
	int32_t best_score = -1;
	const rq_list all = find(q, type.name);
	for (size_t k = 0; k < sym_count(&all); ++k)
	{
		const rt_symbol* s = sym_at(&all, k);
		if (!is_class_kind(s->kind)) continue;
		const dd_string s_scope = scope_of(q, s);
		if (type.qualifier.len != 0 && !rt_scope_matches(s_scope, type.qualifier)) continue;
		int32_t score = (s->flags & RT_SYMBOL_DEFINITION) != 0 ? 10 : 0;
		if (sees(q, file, s->file)) score += 40;
		else if (site_file != RT_RESOLVE_NO_FILE && sees(q, site_file, s->file)) score += 30;
		if (is_within(scope, s_scope)) score += s_scope.len == 0 ? 10 : 20;
		dd_string path;
		if (rt_resolve_normal(path_of(q, s->file), q->arena, &path) != DD_OK)
		{
			q->failed = true;
			return false;
		}
		size_t shared = 0;
		while (shared < path.len && shared < here.len && path.p[shared] == here.p[shared]) ++shared;
		int32_t slashes = 0;
		for (size_t i = 0; i < shared; ++i)
			if (path.p[i] == '/') ++slashes;
		score += slashes < 9 ? slashes : 9;
		if (score > best_score)
		{
			best_score = score;
			*out = qualified_name(q, s);
			found = true;
		}
	}
	return found;
}

// The class a member is looked for in, reaching through what is written: a pointer or smart pointer by ->, a class by .
static bool class_for_access(rq* q, rq_type written, const bool arrow, const uint32_t file, dd_string scope,
                             int32_t depth, dd_string* out);

// A type with the aliases it is written through taken away.
static rq_type unalias(rq* q, rq_type type, const uint32_t site_file, const dd_string site_scope, const int32_t depth)
{
	for (int32_t step = 0; step < 4 && depth < 8; ++step)
	{
		const uint32_t file = type.written ? type.file : site_file;
		const dd_string scope = type.written ? type.scope : site_scope;
		const rq_list found = find(q, type.name);
		const rt_symbol* alias = NULL;
		int32_t best_score = -1;
		for (size_t k = 0; k < sym_count(&found); ++k)
		{
			const rt_symbol* s = sym_at(&found, k);
			if (s->kind != RT_SYM_TYPE_ALIAS || (!sees(q, file, s->file) && !sees(q, site_file, s->file))) continue;
			const dd_string s_scope = scope_of(q, s);
			if (type.qualifier.len != 0 && !rt_scope_matches(s_scope, type.qualifier)) continue;
			const int32_t score = is_within(scope, s_scope) ? 2 : 0;
			if (score > best_score)
			{
				best_score = score;
				alias = s;
			}
		}
		if (alias == NULL) return type;
		rq_type target;
		if (!declared_type(q, alias, depth + 1, NULL, &target)) return type;
		if (dd_string_eq(target.name, type.name) && dd_string_eq(target.qualifier, type.qualifier)) return type;
		target.pointer = target.pointer || type.pointer;
		type = target;
	}
	return type;
}

static bool class_for_access(rq* q, rq_type written, const bool arrow, const uint32_t file, dd_string scope,
                             int32_t depth, dd_string* out)
{
	if (depth > 4) return false;
	rq_type type = unalias(q, written, file, scope, depth);
	if (arrow)
	{
		if (type.pointer)
		{
			type.pointer = false;
			return class_named(q, type, file, scope, out);
		}
		if (is_smart_pointer(type.name) && type.arg_count != 0)
			return class_for_access(q, type.args[0], false, file, scope, depth + 1, out);
		return false;
	}
	if (type.pointer || is_smart_pointer(type.name)) return false;
	return class_named(q, type, file, scope, out);
}

// The members of a class by a name, its bases searched where it declares none; a base named after one of the template's
// parameters is what the class was made with for it.
static rq_list members_of(rq* q, const dd_string cls, const dd_string name, const int32_t depth, const rq_type* args,
                          const size_t nargs)
{
	rq_list out = in_scope(q, cls, name);
	if (sym_count(&out) != 0 || depth >= 6) return out;
	const size_t si = shape_index(q, cls);
	const rq_shape shape = RQ_AT(q->shapes, rq_shape, si);
	const size_t nb = RQ_COUNT(shape.bases, rq_type);
	for (size_t b = 0; b < nb; ++b)
	{
		rq_type base = RQ_AT(shape.bases, rq_type, b);
		if (base.qualifier.len == 0)
		{
			size_t k = 0;
			const size_t np = RQ_COUNT(shape.params, dd_string);
			while (k < np && !dd_string_eq(RQ_AT(shape.params, dd_string, k), base.name)) ++k;
			if (k < np)
			{
				if (k >= nargs) continue;
				base = args[k];
			}
		}
		dd_string qualified_base;
		if (!class_named(q, base, RT_RESOLVE_NO_FILE, ld_string_make(NULL, 0), &qualified_base)) continue;
		if (dd_string_eq(qualified_base, cls)) continue;
		out = members_of(q, qualified_base, name, depth + 1, base.args, base.arg_count);
		if (sym_count(&out) != 0) return out;
	}
	return out;
}

// The type a symbol is declared with: a variable's or a member's, what a function returns, what an alias names; and, where asked,
// the parameters of the template a function is.
static bool declared_type(rq* q, const rt_symbol* s, const int32_t depth, rq_list* parameters, rq_type* out)
{
	if (depth > 8) return false;
	const rq_text ft = file_text(q, s->file);
	if (ft.text.len == 0 || s->line >= ft.count) return false;
	const uint32_t first = s->line >= 3 ? s->line - 3 : 0u;
	const size_t end_line = (size_t)s->line + 6 < ft.count ? (size_t)s->line + 6 : ft.count;
	const rtoks t = scan(q, &ft, first, end_line < ft.count ? ft.starts[end_line] : ft.text.len);
	const size_t d = token_at(&t, s->line, s->column);
	if (d == RQ_NPOS) return false;
	const dd_string decl_scope = scope_of(q, s);

	if (s->kind == RT_SYM_TYPE_ALIAS)
	{
		if (d + 1 < t.n && is_punct(&t.p[d + 1], "="))
		{
			size_t i = d + 2;
			const rq_type type = parse_type(q, &t, &i, t.n, 0);
			if (type.name.len == 0 || is_text(type.name, "auto")) return false;
			*out = written_in(q, type, decl_scope, s->file);
			return true;
		}
		for (size_t k = d; k-- > 0;)
		{
			if (t.p[k].kw == RT_KW_TYPEDEF)
			{
				size_t i = k + 1;
				const rq_type type = parse_type(q, &t, &i, d, 0);
				if (type.name.len == 0 || is_text(type.name, "auto")) return false;
				*out = written_in(q, type, decl_scope, s->file);
				return true;
			}
			if (is_punct(&t.p[k], ";") || is_punct(&t.p[k], "{") || is_punct(&t.p[k], "}")) break;
		}
		return false;
	}

	size_t qpos = d;
	while (qpos >= 2 && is_punct(&t.p[qpos - 1], "::") && is_name_tok(&t.p[qpos - 2])) qpos -= 2;
	const size_t start = type_start(&t, qpos);
	if (start == RQ_NPOS) return false;
	if (parameters != NULL)
	{
		size_t k = start;
		while (k > 0)
		{
			const rq_tok* p = &t.p[k - 1];
			if (is_name_tok(p) && (is_decl_specifier(p->text) || one_of(p->text, attribute_words))) --k;
			else if (is_punct(p, "]"))
			{
				const size_t open = matching_back(&t, k - 1);
				if (open == RQ_NPOS) break;
				k = open;
			}
			else break;
		}
		if (k > 1 && is_punct(&t.p[k - 1], ">"))
		{
			const size_t open = matching_back(&t, k - 1);
			if (open != RQ_NPOS && open > 0 && t.p[open - 1].kw == RT_KW_TEMPLATE)
				*parameters = template_parameters(q, &t, open, k - 1);
		}
	}
	size_t i = start;
	rq_type type = parse_type(q, &t, &i, qpos, 0);
	if (is_text(type.name, "auto") && s->kind == RT_SYM_FUNCTION && d + 1 < t.n && is_punct(&t.p[d + 1], "("))
	{
		const size_t close = matching(&t, d + 1, t.n);
		if (close == RQ_NPOS) return false;
		for (i = close + 1; i < t.n && !is_punct(&t.p[i], "->") && !is_punct(&t.p[i], "{") && !is_punct(&t.p[i], ";");
		     ++i)
		{
		}
		if (i < t.n && is_punct(&t.p[i], "->"))
		{
			++i;
			const rq_type ret = parse_type(q, &t, &i, t.n, 0);
			if (ret.name.len == 0 || is_text(ret.name, "auto")) return false;
			*out = written_in(q, ret, decl_scope, s->file);
			return true;
		}
	}
	if (type.name.len == 0 || is_text(type.name, "auto")) return false;
	*out = written_in(q, type, decl_scope, s->file);
	return true;
}

// How many parameters a function takes: the fewest it must be given and the most it may, or -1 for unknown.
static void parameter_range(rq* q, const rt_symbol* s, int32_t* least, int32_t* most)
{
	*least = -1;
	*most = -1;
	const rq_text ft = file_text(q, s->file);
	if (ft.text.len == 0 || s->line >= ft.count) return;
	const size_t end_line = (size_t)s->line + 12 < ft.count ? (size_t)s->line + 12 : ft.count;
	const rtoks t = scan(q, &ft, s->line, end_line < ft.count ? ft.starts[end_line] : ft.text.len);
	const size_t d = token_at(&t, s->line, s->column);
	if (d == RQ_NPOS || d + 1 >= t.n || !is_punct(&t.p[d + 1], "(")) return;
	const size_t close = matching(&t, d + 1, t.n);
	if (close == RQ_NPOS) return;
	if (close == d + 2 || (close == d + 3 && is_text(t.p[d + 2].text, "void")))
	{
		*least = 0;
		*most = 0;
		return;
	}
	int32_t count = 1;
	int32_t defaults = 0;
	bool defaulted = false;
	bool variadic = false;
	int32_t nest = 0;
	for (size_t k = d + 2; k < close; ++k)
	{
		if (is_punct(&t.p[k], "(") || is_punct(&t.p[k], "[") || is_punct(&t.p[k], "{") || is_punct(&t.p[k], "<"))
			++nest;
		else if (is_punct(&t.p[k], ")") || is_punct(&t.p[k], "]") || is_punct(&t.p[k], "}") || is_punct(&t.p[k], ">"))
			--nest;
		else if (nest == 0 && is_punct(&t.p[k], ","))
		{
			++count;
			defaulted = false;
		}
		else if (nest == 0 && is_punct(&t.p[k], "=") && !defaulted)
		{
			++defaults;
			defaulted = true;
		}
		else if (is_punct(&t.p[k], "...")) variadic = true;
	}
	*least = count - defaults;
	*most = variadic ? INT32_MAX : count;
}

static bool for_another_system(const dd_string path)
{
	static const char* const posix[] = {"/posix/", "/linux/", "/macos/", "/mac/", "/darwin/", "/x11/", NULL};
	static const char* const win[] = {"/win/", "/win32/", "/windows/", NULL};
	const char* const* list = rt_host_is_windows() ? posix : win;
	for (size_t i = 0; list[i] != NULL; ++i)
		if (contains_text(path, list[i])) return true;
	return false;
}

typedef struct rq_scored
{
	rt_symbol s;
	int32_t score;
} rq_scored;

// The likeliest first: an overload taking as many arguments as are given, a definition over a declaration, then what is in the
// file, then what shares most of its path, and a definition for another system last. A stable order, as C++'s stable_sort.
static void rank(rq* q, rq_list* found, const uint32_t file, const int32_t arguments, const bool prefer_definition)
{
	const size_t n = sym_count(found);
	if (n < 2) return;
	dd_string here;
	if (rt_resolve_normal(path_of(q, file), q->arena, &here) != DD_OK)
	{
		q->failed = true;
		return;
	}
	rq_list scored;
	memset(&scored, 0, sizeof scored);
	for (size_t k = 0; k < n; ++k)
	{
		const rt_symbol s = *sym_at(found, k);
		int32_t score = 0;
		if (arguments >= 0 && s.kind == RT_SYM_FUNCTION)
		{
			int32_t least;
			int32_t most;
			parameter_range(q, &s, &least, &most);
			if (least >= 0 && arguments >= least && arguments <= most) score += 1000;
		}
		if (((s.flags & RT_SYMBOL_DEFINITION) != 0) == prefer_definition) score += 100;
		if (s.file == file) score += 20;
		if ((s.flags & RT_SYMBOL_ALTERNATIVE_BRANCH) != 0) score -= 10;
		dd_string path;
		if (rt_resolve_normal(path_of(q, s.file), q->arena, &path) != DD_OK)
		{
			q->failed = true;
			return;
		}
		size_t shared = 0;
		while (shared < path.len && shared < here.len && path.p[shared] == here.p[shared]) ++shared;
		int32_t slashes = 0;
		for (size_t i = 0; i < shared; ++i)
			if (path.p[i] == '/') ++slashes;
		score += slashes < 9 ? slashes : 9;
		if (for_another_system(path)) score -= 30;
		const rq_scored entry = {s, score};
		if (!rq_push(q->arena, &scored, sizeof entry, &entry))
		{
			q->failed = true;
			return;
		}
	}
	for (size_t i = 1; i < n; ++i)
	{
		const rq_scored x = RQ_AT(scored, rq_scored, i);
		size_t j = i;
		while (j > 0 && RQ_AT(scored, rq_scored, j - 1).score < x.score)
		{
			RQ_AT(scored, rq_scored, j) = RQ_AT(scored, rq_scored, j - 1);
			--j;
		}
		RQ_AT(scored, rq_scored, j) = x;
	}
	for (size_t k = 0; k < n; ++k) RQ_AT(*found, rt_symbol, k) = RQ_AT(scored, rq_scored, k).s;
}

// The definitions of what was found declared, which are in sources nothing includes: the same name in the same scope.
static void with_other_halves(rq* q, rq_list* found, const rq_list* all)
{
	const size_t count = sym_count(found);
	for (size_t k = 0; k < sym_count(all); ++k)
	{
		const rt_symbol s = *sym_at(all, k);
		bool same = false;
		for (size_t j = 0; j < sym_count(found) && !same; ++j)
		{
			const rt_symbol* o = sym_at(found, j);
			if (o->file == s.file && o->line == s.line) same = true;
		}
		if (same) continue;
		for (size_t j = 0; j < count; ++j)
		{
			const rt_symbol f = *sym_at(found, j);
			if (f.kind == s.kind && dd_string_eq(scope_of(q, &f), scope_of(q, &s)))
			{
				sym_add(q, found, &s);
				break;
			}
		}
	}
}

static bool spans_scopes(rq* q, const rq_list* found)
{
	if (sym_count(found) == 0) return false;
	const dd_string first = scope_of(q, sym_at(found, 0));
	for (size_t k = 0; k < sym_count(found); ++k)
		if (!dd_string_eq(scope_of(q, sym_at(found, k)), first)) return true;
	return false;
}

// Whether a guess may be in a file: one under the folder the name's file is worked on in.
static bool guess_near(rq* q, const uint32_t file)
{
	return near(q, file);
}

// A name written alone: a member of the class whose method it is in, then what the namespaces the code is in declare, innermost
// first, and the file sees, then anything the file sees, then a guess.
static rq_list unqualified(rq* q, const rq_ctx* c, const dd_string name, rt_resolve_basis* basis)
{
	rq_list empty;
	memset(&empty, 0, sizeof empty);
	if (c->cls.len != 0)
	{
		rq_list members = members_of(q, c->cls, name, 0, NULL, 0);
		if (sym_count(&members) != 0)
		{
			*basis = RT_RESOLVE_MEMBER;
			return members;
		}
	}
	const rq_list all = find(q, name);
	if (sym_count(&all) == 0) return empty;
	dd_string scope = c->scope;
	for (;;)
	{
		rq_list here;
		memset(&here, 0, sizeof here);
		for (size_t k = 0; k < sym_count(&all); ++k)
		{
			const rt_symbol* s = sym_at(&all, k);
			if (dd_string_eq(scope_of(q, s), scope) && sees(q, c->file, s->file)) sym_add(q, &here, s);
		}
		if (sym_count(&here) != 0)
		{
			*basis = RT_RESOLVE_VISIBLE;
			with_other_halves(q, &here, &all);
			return here;
		}
		if (scope.len == 0) break;
		scope = qualifier_part(scope);
	}
	rq_list seen;
	memset(&seen, 0, sizeof seen);
	for (size_t k = 0; k < sym_count(&all); ++k)
		if (sees(q, c->file, sym_at(&all, k)->file)) sym_add(q, &seen, sym_at(&all, k));
	if (sym_count(&seen) != 0)
	{
		*basis = RT_RESOLVE_VISIBLE;
		with_other_halves(q, &seen, &all);
		return seen;
	}
	rq_list guess;
	memset(&guess, 0, sizeof guess);
	const rt_language lang = lang_of(q, c->file);
	for (size_t k = 0; k < sym_count(&all); ++k)
	{
		const rt_symbol* s = sym_at(&all, k);
		if (s->kind != RT_SYM_VARIABLE && s->kind != RT_SYM_NAMESPACE && lang_of(q, s->file) == lang &&
		    guess_near(q, s->file))
			sym_add(q, &guess, s);
	}
	*basis = sym_count(&guess) == 0 ? RT_RESOLVE_NONE : RT_RESOLVE_GUESSED;
	return guess;
}

// A name after a qualifier: a class's member, its bases searched, or what the qualifier's scope declares. std is the standard
// library's, which is never inside another namespace.
static rq_list qualified(rq* q, const rq_ctx* c, dd_string qualifier, const dd_string name, rt_resolve_basis* basis)
{
	rq_list empty;
	memset(&empty, 0, sizeof empty);
	if (is_text(qualifier, "std") || starts_with(qualifier, "std::"))
		qualifier = concat(q, dd_string_cstr("::"), qualifier);
	if (qualifier.len != 0 && !starts_with(qualifier, "::"))
	{
		const rq_type named = make_type(last_part(qualifier), qualifier_part(qualifier));
		dd_string cls;
		if (class_named(q, named, c->file, c->scope, &cls))
		{
			rq_list members = members_of(q, cls, name, 0, NULL, 0);
			if (sym_count(&members) != 0)
			{
				*basis = RT_RESOLVE_MEMBER;
				return members;
			}
		}
	}
	rq_list matching_scope;
	memset(&matching_scope, 0, sizeof matching_scope);
	const rq_list all = find(q, name);
	for (size_t k = 0; k < sym_count(&all); ++k)
		if (rt_scope_matches(scope_of(q, sym_at(&all, k)), qualifier)) sym_add(q, &matching_scope, sym_at(&all, k));
	if (sym_count(&matching_scope) == 0) return empty;
	rq_list seen;
	memset(&seen, 0, sizeof seen);
	for (size_t k = 0; k < sym_count(&matching_scope); ++k)
		if (sees(q, c->file, sym_at(&matching_scope, k)->file)) sym_add(q, &seen, sym_at(&matching_scope, k));
	if (sym_count(&seen) != 0)
	{
		*basis = RT_RESOLVE_VISIBLE;
		with_other_halves(q, &seen, &matching_scope);
		return seen;
	}
	rq_list kept;
	memset(&kept, 0, sizeof kept);
	for (size_t k = 0; k < sym_count(&matching_scope); ++k)
		if (guess_near(q, sym_at(&matching_scope, k)->file)) sym_add(q, &kept, sym_at(&matching_scope, k));
	*basis = sym_count(&kept) == 0 ? RT_RESOLVE_NONE : RT_RESOLVE_GUESSED;
	return kept;
}

// The type of the local declared at t[d]: as written, for auto what it was given, and for a structured binding its part of it.
static bool local_type(rq* q, const rq_ctx* c, const size_t d, const int32_t depth, rq_type* out)
{
	const rtoks* t = c->toks;
	if (d > 0 && (is_punct(&t->p[d - 1], "[") || is_punct(&t->p[d - 1], ","))) return binding_type(q, c, d, depth, out);
	const size_t start = type_start(t, d);
	if (start == RQ_NPOS) return false;
	size_t i = start;
	const rq_type written = parse_type(q, t, &i, d, 0);
	if (!is_text(written.name, "auto"))
	{
		if (written.name.len == 0) return false;
		*out = written_in(q, written, c->scope, c->file);
		return true;
	}
	if (d + 1 >= t->n) return false;
	const bool range_for = is_punct(&t->p[d + 1], ":");
	if (!is_punct(&t->p[d + 1], "=") && !range_for) return false;
	size_t end = d + 2;
	int32_t nest = 0;
	for (; end < t->n; ++end)
	{
		if (is_punct(&t->p[end], "(") || is_punct(&t->p[end], "[") || is_punct(&t->p[end], "{")) ++nest;
		else if (is_punct(&t->p[end], ")") || is_punct(&t->p[end], "]") || is_punct(&t->p[end], "}"))
		{
			if (nest == 0) break;
			--nest;
		}
		else if (nest == 0 && (is_punct(&t->p[end], ";") || is_punct(&t->p[end], ","))) break;
	}
	if (end <= d + 2) return false;
	rq_type value;
	if (!expression_type(q, c, d + 2, end, depth + 1, &value)) return false;
	if (!range_for)
	{
		*out = value;
		return true;
	}
	const rq_type elements = unalias(q, value, c->file, c->scope, depth);
	if (is_sequence(elements.name) && elements.arg_count != 0)
	{
		*out = elements.args[0];
		return true;
	}
	return false;
}

// The k-th name of a structured binding at t[d].
static bool binding_type(rq* q, const rq_ctx* c, const size_t d, const int32_t depth, rq_type* out)
{
	const rtoks* t = c->toks;
	size_t k = 0;
	size_t open = d;
	while (open > 0 && !is_punct(&t->p[open], "["))
	{
		if (is_punct(&t->p[open], ",")) ++k;
		--open;
	}
	const size_t close = matching(t, open, t->n);
	if (close == RQ_NPOS || close + 2 >= t->n) return false;
	const bool range_for = is_punct(&t->p[close + 1], ":");
	if (!range_for && !is_punct(&t->p[close + 1], "=")) return false;
	size_t end = close + 2;
	int32_t nest = 0;
	for (; end < t->n; ++end)
	{
		if (is_punct(&t->p[end], "(") || is_punct(&t->p[end], "[") || is_punct(&t->p[end], "{")) ++nest;
		else if (is_punct(&t->p[end], ")") || is_punct(&t->p[end], "]") || is_punct(&t->p[end], "}"))
		{
			if (nest == 0) break;
			--nest;
		}
		else if (nest == 0 && is_punct(&t->p[end], ";")) break;
	}
	rq_type value;
	if (!expression_type(q, c, close + 2, end, depth + 1, &value)) return false;
	rq_type whole = unalias(q, value, c->file, c->scope, depth);
	if (range_for)
	{
		if (is_map(whole.name) && whole.arg_count > 1)
		{
			if (k >= 2) return false;
			*out = whole.args[k];
			return true;
		}
		if (!is_sequence(whole.name) || whole.arg_count == 0) return false;
		whole = unalias(q, whole.args[0], c->file, c->scope, depth);
	}
	if ((is_text(whole.name, "pair") || is_text(whole.name, "tuple")) && k < whole.arg_count)
	{
		*out = whole.args[k];
		return true;
	}
	return false;
}

// What a pointer or a smart pointer points to.
static bool pointee(rq* q, const rq_type type, const rq_ctx* c, const int32_t depth, rq_type* out)
{
	rq_type target = unalias(q, type, c->file, c->scope, depth);
	if (target.pointer)
	{
		target.pointer = false;
		*out = target;
		return true;
	}
	if (is_smart_pointer(target.name) && target.arg_count != 0)
	{
		*out = target.args[0];
		return true;
	}
	return false;
}

// The type of an expression t[from..end): a postfix chain, *p, std::move(x), or a ? b : c by its branches.
static bool expression_type(rq* q, const rq_ctx* c, const size_t from, const size_t end, const int32_t depth,
                            rq_type* out)
{
	static const char* const move_words[] = {"move", "forward", NULL};
	if (depth > 8 || from >= end) return false;
	const rtoks* t = c->toks;
	size_t question = RQ_NPOS;
	size_t colon = RQ_NPOS;
	int32_t nest = 0;
	for (size_t k = from; k < end; ++k)
	{
		if (is_punct(&t->p[k], "(") || is_punct(&t->p[k], "[") || is_punct(&t->p[k], "{")) ++nest;
		else if ((is_punct(&t->p[k], ")") || is_punct(&t->p[k], "]") || is_punct(&t->p[k], "}")) && nest > 0) --nest;
		else if (nest == 0 && is_punct(&t->p[k], "?") && question == RQ_NPOS) question = k;
		else if (nest == 0 && is_punct(&t->p[k], ":") && question != RQ_NPOS && colon == RQ_NPOS) colon = k;
	}
	if (question != RQ_NPOS && colon != RQ_NPOS)
	{
		if (expression_type(q, c, colon + 1, end, depth + 1, out)) return true;
		return expression_type(q, c, question + 1, colon, depth + 1, out);
	}
	if (end - from > 4 && is_text(t->p[from].text, "std") && is_punct(&t->p[from + 1], "::") &&
	    one_of(t->p[from + 2].text, move_words) && is_punct(&t->p[from + 3], "("))
		return expression_type(q, c, from + 4, end - 1, depth + 1, out);
	if (is_punct(&t->p[from], "*"))
	{
		rq_type value;
		return expression_type(q, c, from + 1, end, depth + 1, &value) && pointee(q, value, c, depth, out);
	}
	if (chain_start(t, end - 1) != from) return false;
	return evaluate(q, c, from, end - 1, depth + 1, out);
}

// A name read as a value: a local, a member of the class the code is in, or what it names.
static bool value_type(rq* q, const rq_ctx* c, const dd_string qualifier, const dd_string name, const size_t at,
                       const int32_t depth, rq_type* out)
{
	if (qualifier.len == 0 && c->toks != NULL && c->begin != RQ_NPOS && at != RQ_NPOS)
	{
		const local_scan local = scan_locals(q, c->toks, c->begin, at, name);
		if (local.found != RQ_NPOS && !local.at_site) return local_type(q, c, local.found, depth, out);
	}
	rt_resolve_basis basis = RT_RESOLVE_NONE;
	const rq_list found = qualifier.len == 0 ? unqualified(q, c, name, &basis)
	                                         : qualified(q, c, qualifier, name, &basis);
	for (size_t k = 0; k < sym_count(&found); ++k)
	{
		const rt_symbol* s = sym_at(&found, k);
		if ((s->kind == RT_SYM_VARIABLE || s->kind == RT_SYM_PROPERTY) && declared_type(q, s, depth + 1, NULL, out))
			return true;
	}
	return false;
}

// The type a call gives: what the function returns, or the class a constructor makes.
static bool call_type(rq* q, const rq_ctx* c, const dd_string qualifier, const dd_string name, const int32_t depth,
                      rq_type* out)
{
	rt_resolve_basis basis = RT_RESOLVE_NONE;
	const rq_list found = qualifier.len == 0 ? unqualified(q, c, name, &basis)
	                                         : qualified(q, c, qualifier, name, &basis);
	for (size_t k = 0; k < sym_count(&found); ++k)
	{
		const rt_symbol* s = sym_at(&found, k);
		if (s->kind == RT_SYM_FUNCTION && declared_type(q, s, depth + 1, NULL, out)) return true;
	}
	for (size_t k = 0; k < sym_count(&found); ++k)
	{
		const rt_symbol* s = sym_at(&found, k);
		if (is_class_kind(s->kind) || s->kind == RT_SYM_TYPE_ALIAS)
		{
			*out = written_in(q, make_type(name, qualifier), c->scope, c->file);
			return true;
		}
	}
	return false;
}

// The type of a member of a class, read as a value or called, with what a template it is was made with, where the call names them.
static bool member_type(rq* q, const dd_string cls, const dd_string name, const bool called, const int32_t depth,
                        const rq_type* given, const size_t given_count, rq_type* out)
{
	const rq_list members = members_of(q, cls, name, 0, NULL, 0);
	for (size_t k = 0; k < sym_count(&members); ++k)
	{
		const rt_symbol* s = sym_at(&members, k);
		const bool right = called ? s->kind == RT_SYM_FUNCTION
		                          : (s->kind == RT_SYM_VARIABLE || s->kind == RT_SYM_PROPERTY);
		if (!right) continue;
		rq_list parameters;
		memset(&parameters, 0, sizeof parameters);
		if (!declared_type(q, s, depth + 1, given_count == 0 ? NULL : &parameters, out)) continue;
		if (given_count != 0) *out = substitute(q, *out, &parameters, given, given_count);
		return true;
	}
	return false;
}

// The type of the postfix expression t[from..to]: a name or this, a call, a cast, the members it reaches and the elements it takes.
static bool evaluate(rq* q, const rq_ctx* c, const size_t from, const size_t to, const int32_t depth, rq_type* out)
{
	static const char* const pointer_casts[] = {"pointer_cast", "_shared", NULL};
	if (depth > 8 || from > to || c->toks == NULL) return false;
	const rtoks* t = c->toks;
	size_t i = from;
	rq_type value;
	memset(&value, 0, sizeof value);
	bool has_value = false;

	if (is_text(t->p[i].text, "this"))
	{
		if (c->cls.len == 0) return false;
		value = make_type(last_part(c->cls), qualifier_part(c->cls));
		value.pointer = true;
		has_value = true;
		++i;
	}
	else if (is_name_tok(&t->p[i]) || is_punct(&t->p[i], "::"))
	{
		dd_string qualifier = ld_string_make(NULL, 0);
		dd_string name = ld_string_make(NULL, 0);
		if (is_punct(&t->p[i], "::"))
		{
			qualifier = dd_string_cstr("::");
			++i;
		}
		size_t arguments = RQ_NPOS;
		while (i <= to && is_name_tok(&t->p[i]))
		{
			if (name.len != 0)
			{
				if (qualifier.len != 0 && !is_text(qualifier, "::"))
					qualifier = concat(q, qualifier, dd_string_cstr("::"));
				qualifier = concat(q, qualifier, name);
			}
			name = t->p[i].text;
			const size_t at = i++;
			arguments = RQ_NPOS;
			if (i <= to && is_punct(&t->p[i], "<"))
			{
				const size_t close = matching(t, i, to + 1);
				if (close != RQ_NPOS && close + 1 <= to && is_punct(&t->p[close + 1], "("))
				{
					arguments = i;
					i = close + 1;
				}
			}
			if (i + 1 <= to && is_punct(&t->p[i], "::") && is_name_tok(&t->p[i + 1]))
			{
				++i;
				continue;
			}
			if (i <= to && is_punct(&t->p[i], "("))
			{
				const size_t close = matching(t, i, to + 1);
				if (close == RQ_NPOS) return false;
				if (arguments != RQ_NPOS && one_of(name, alias_qualified_casts))
				{
					size_t k = arguments + 1;
					const rq_type made = written_in(q, parse_type(q, t, &k, to + 1, 0), c->scope, c->file);
					rq_type* args = dd_arena_array(q->arena, 1, sizeof(rq_type), _Alignof(rq_type));
					if (args == NULL)
					{
						q->failed = true;
						return false;
					}
					args[0] = made;
					if (is_text(name, "make_unique"))
					{
						value = make_type(dd_string_cstr("unique_ptr"), dd_string_cstr("std"));
						value.args = args;
						value.arg_count = 1;
					}
					else if (one_of(name, pointer_casts) ||
					         (name.len > 7 && is_text(ld_string_sub(name, name.len - 7, 7), "_shared")) ||
					         (name.len > 12 && is_text(ld_string_sub(name, name.len - 12, 12), "pointer_cast")))
					{
						value = make_type(dd_string_cstr("shared_ptr"), dd_string_cstr("std"));
						value.args = args;
						value.arg_count = 1;
					}
					else value = made;
					has_value = true;
				}
				else has_value = call_type(q, c, qualifier, name, depth, &value);
				i = close + 1;
			}
			else if (i <= to && is_punct(&t->p[i], "{"))
			{
				const size_t close = matching(t, i, to + 1);
				if (close == RQ_NPOS) return false;
				value = written_in(q, make_type(name, is_text(qualifier, "::") ? ld_string_make(NULL, 0) : qualifier),
				                   c->scope, c->file);
				has_value = true;
				i = close + 1;
			}
			else has_value = value_type(q, c, qualifier, name, at, depth, &value);
			break;
		}
	}
	else if (is_punct(&t->p[i], "("))
	{
		const size_t close = matching(t, i, to + 1);
		if (close == RQ_NPOS) return false;
		has_value = expression_type(q, c, i + 1, close, depth + 1, &value);
		i = close + 1;
	}
	if (!has_value) return false;

	while (has_value && i <= to)
	{
		if ((is_punct(&t->p[i], ".") || is_punct(&t->p[i], "->")) && i + 1 <= to && is_name_tok(&t->p[i + 1]))
		{
			dd_string cls;
			if (!class_for_access(q, value, is_punct(&t->p[i], "->"), c->file, c->scope, 0, &cls)) return false;
			const dd_string member = t->p[i + 1].text;
			i += 2;
			const rq_type* given = NULL;
			size_t given_count = 0;
			if (i <= to && is_punct(&t->p[i], "<"))
			{
				const size_t close = matching(t, i, to + 1);
				if (close == RQ_NPOS || close + 1 > to || !is_punct(&t->p[close + 1], "(")) return false;
				const rq_type* parsed = parse_arguments(q, t, i, close, 0, &given_count);
				rq_type* scoped = dd_arena_array(q->arena, given_count + 1, sizeof(rq_type), _Alignof(rq_type));
				if (scoped == NULL)
				{
					q->failed = true;
					return false;
				}
				for (size_t k = 0; k < given_count; ++k) scoped[k] = written_in(q, parsed[k], c->scope, c->file);
				given = scoped;
				i = close + 1;
			}
			const bool called = i <= to && is_punct(&t->p[i], "(");
			has_value = member_type(q, cls, member, called, depth, given, given_count, &value);
			if (called)
			{
				const size_t close = matching(t, i, to + 1);
				if (close == RQ_NPOS) return false;
				i = close + 1;
			}
		}
		else if (is_punct(&t->p[i], "["))
		{
			const size_t close = matching(t, i, to + 1);
			if (close == RQ_NPOS) return false;
			i = close + 1;
			rq_type container = unalias(q, value, c->file, c->scope, depth);
			if (container.pointer)
			{
				container.pointer = false;
				value = container;
			}
			else if (is_sequence(container.name) && container.arg_count != 0) value = container.args[0];
			else if (is_map(container.name) && container.arg_count > 1) value = container.args[1];
			else
			{
				dd_string cls;
				if (!class_for_access(q, container, false, c->file, c->scope, 0, &cls)) return false;
				has_value = member_type(q, cls, dd_string_cstr("operator[]"), true, depth, NULL, 0, &value);
			}
		}
		else return false;
	}
	if (!has_value) return false;
	*out = value;
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The answer: what the name at a position leads to
// ---------------------------------------------------------------------------------------------------------------------

static bool later_than(const bool has, const rt_symbol* held, const rt_symbol* s)
{
	return !has || s->line > held->line || (s->line == held->line && s->column > held->column);
}

static bool declared_at(rq* q, const uint32_t file, const uint32_t line, const uint32_t column, rt_symbol* out)
{
	const rt_symbol_view symbols = q->ix->in_file(q->ix->ctx, file);
	for (size_t i = 0; i < symbols.len; ++i)
		if (symbols.p[i].line == line && symbols.p[i].column == column)
		{
			*out = symbols.p[i];
			return true;
		}
	return false;
}

static bool is_class_scope(rq* q, const dd_string scope)
{
	if (scope.len == 0) return false;
	dd_string last = scope;
	bool cut = false;
	for (size_t i = scope.len; i >= 2; --i)
		if (scope.p[i - 2] == ':' && scope.p[i - 1] == ':')
		{
			last = ld_string_sub(scope, i, scope.len - i);
			cut = true;
			break;
		}
	if (!cut)
		for (size_t i = scope.len; i >= 1; --i)
			if (scope.p[i - 1] == '.')
			{
				last = ld_string_sub(scope, i, scope.len - i);
				break;
			}
	const rq_list all = find(q, last);
	for (size_t k = 0; k < sym_count(&all); ++k)
	{
		const rt_symbol* s = sym_at(&all, k);
		if ((s->kind == RT_SYM_CLASS || s->kind == RT_SYM_STRUCT || s->kind == RT_SYM_UNION ||
		     s->kind == RT_SYM_TRAIT || s->kind == RT_SYM_INTERFACE) &&
		    dd_string_eq(qualified_name(q, s), scope))
			return true;
	}
	return false;
}

static void finish(rq* q, rt_resolution* res, rq_list* cands, const uint32_t file, const int32_t arguments,
                   const bool qualifies)
{
	if (qualifies)
	{
		size_t kept = 0;
		for (size_t k = 0; k < sym_count(cands); ++k)
		{
			const rt_symbol s = *sym_at(cands, k);
			if (s.kind != RT_SYM_NAMESPACE) RQ_AT(*cands, rt_symbol, kept++) = s;
		}
		cands->len = kept * sizeof(rt_symbol);
	}
	if (sym_count(cands) == 0) res->found = RT_RESOLVE_NONE;
	rank(q, cands, file, arguments, true);
	res->candidates.p = (const rt_symbol*)cands->p;
	res->candidates.len = sym_count(cands);
}

static void resolve_core(rq* q, const uint32_t file, const uint32_t line, const uint32_t column, rt_resolution* res)
{
	memset(res, 0, sizeof *res);
	res->found = RT_RESOLVE_NONE;
	res->candidates.p = NULL;
	res->candidates.len = 0;
	const rq_text ft = file_text(q, file);
	if (ft.text.len == 0 || line >= ft.count || ft.starts[line] + column > ft.text.len) return;
	const size_t at = ft.starts[line] + column;
	size_t end = at;
	while (end < ft.text.len && is_name_byte(ft.text.p[end])) ++end;
	if (end == at || (ft.text.p[at] >= '0' && ft.text.p[at] <= '9')) return;
	const dd_string name = ld_string_sub(ft.text, at, end - at);
	if (is_text(name, "std")) return;

	rt_symbol here;
	if (declared_at(q, file, line, column, &here))
	{
		res->at_declaration = true;
		if (here.kind == RT_SYM_NAMESPACE) return;
		res->found = RT_RESOLVE_VISIBLE;
		const dd_string scope = scope_of(q, &here);
		const bool function = here.kind == RT_SYM_FUNCTION;
		int32_t least = -1;
		int32_t most = -1;
		if (function) parameter_range(q, &here, &least, &most);
		const rq_list all = find(q, name);
		rq_list cands;
		memset(&cands, 0, sizeof cands);
		for (size_t k = 0; k < sym_count(&all); ++k)
		{
			const rt_symbol* s = sym_at(&all, k);
			if ((s->file != here.file || s->line != here.line) && dd_string_eq(scope_of(q, s), scope) &&
			    ((s->kind == RT_SYM_FUNCTION) == function))
				sym_add(q, &cands, s);
		}
		rank(q, &cands, file, function ? most : -1, (here.flags & RT_SYMBOL_DEFINITION) == 0);
		res->candidates.p = (const rt_symbol*)cands.p;
		res->candidates.len = sym_count(&cands);
		return;
	}

	rq_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.file = file;
	ctx.begin = RQ_NPOS;
	ctx.scope = ld_string_make(NULL, 0);
	ctx.cls = ld_string_make(NULL, 0);
	bool has_function = false;
	bool has_inner = false;
	rt_symbol function_sym;
	rt_symbol innermost;
	memset(&function_sym, 0, sizeof function_sym);
	memset(&innermost, 0, sizeof innermost);
	const rt_symbol_view symbols = q->ix->in_file(q->ix->ctx, file);
	for (size_t k = 0; k < symbols.len; ++k)
	{
		const rt_symbol* s = &symbols.p[k];
		if (s->line > line) continue;
		const bool holds = s->end_line > s->line ? line <= s->end_line : (s->line == line && s->column < column);
		if (!holds) continue;
		if (s->kind == RT_SYM_FUNCTION)
		{
			if ((s->flags & RT_SYMBOL_DEFINITION) != 0 && later_than(has_function, &function_sym, s))
			{
				function_sym = *s;
				has_function = true;
			}
		}
		else if ((is_class_kind(s->kind) || s->kind == RT_SYM_NAMESPACE) && later_than(has_inner, &innermost, s))
		{
			innermost = *s;
			has_inner = true;
		}
	}
	if (has_function)
	{
		ctx.scope = scope_of(q, &function_sym);
		if (is_class_scope(q, ctx.scope)) ctx.cls = ctx.scope;
	}
	else if (has_inner)
	{
		ctx.scope = qualified_name(q, &innermost);
		if (is_class_kind(innermost.kind)) ctx.cls = ctx.scope;
	}

	uint32_t first = line > 0 ? line - 1 : 0u;
	if (has_function && function_sym.line <= line &&
	    ft.starts[line] - ft.starts[function_sym.line] <= RQ_MAX_LOCAL_SCAN)
		first = function_sym.line;
	const size_t last = (size_t)line + 3 < ft.count ? (size_t)line + 3 : ft.count;
	const rtoks toks = scan(q, &ft, first, last < ft.count ? ft.starts[last] : ft.text.len);
	const size_t site = token_at(&toks, line, column);
	ctx.toks = &toks;
	if (has_function && first == function_sym.line)
	{
		const size_t begin = token_at(&toks, function_sym.line, function_sym.column);
		if (begin != RQ_NPOS) ctx.begin = begin + 1;
	}
	const int32_t arguments = site != RQ_NPOS && site + 1 < toks.n && is_punct(&toks.p[site + 1], "(")
	                              ? argument_count(&toks, site + 1)
	                              : -1;
	const bool qualifies = site != RQ_NPOS && site + 1 < toks.n && is_punct(&toks.p[site + 1], "::");

	if (site == RQ_NPOS || toks.p[site].in_directive)
	{
		rq_list cands = unqualified(q, &ctx, name, &res->found);
		finish(q, res, &cands, file, arguments, qualifies);
		return;
	}

	if (site >= 2 && (is_punct(&toks.p[site - 1], ".") || is_punct(&toks.p[site - 1], "->")))
	{
		if (is_punct(&toks.p[site - 1], ".") && (is_punct(&toks.p[site - 2], "{") || is_punct(&toks.p[site - 2], ",")))
			return;
		const bool arrow = is_punct(&toks.p[site - 1], "->");
		const size_t start = chain_start(&toks, site - 2);
		if (start != RQ_NPOS)
		{
			rq_type type;
			if (evaluate(q, &ctx, start, site - 2, 0, &type))
			{
				dd_string cls;
				if (class_for_access(q, type, arrow, file, ctx.scope, 0, &cls))
				{
					rq_list members = members_of(q, cls, name, 0, NULL, 0);
					if (sym_count(&members) != 0)
					{
						res->found = RT_RESOLVE_MEMBER;
						const rq_list all = find(q, name);
						with_other_halves(q, &members, &all);
						finish(q, res, &members, file, arguments, qualifies);
						return;
					}
				}
				return;
			}
		}
		if (is_standard_member(name)) return;
		const rt_language lang = lang_of(q, file);
		const rq_list all = find(q, name);
		rq_list cands;
		memset(&cands, 0, sizeof cands);
		for (size_t k = 0; k < sym_count(&all); ++k)
		{
			const rt_symbol* s = sym_at(&all, k);
			if (s->kind != RT_SYM_NAMESPACE && lang_of(q, s->file) == lang && is_class_scope(q, scope_of(q, s)) &&
			    sees(q, file, s->file))
				sym_add(q, &cands, s);
		}
		if (sym_count(&cands) != 0)
		{
			res->found = RT_RESOLVE_GUESSED;
			res->ambiguous = spans_scopes(q, &cands);
			with_other_halves(q, &cands, &all);
		}
		finish(q, res, &cands, file, arguments, qualifies);
		return;
	}

	if (site >= 1 && is_punct(&toks.p[site - 1], "::"))
	{
		const size_t line_end = (size_t)line + 1 < ft.count ? ft.starts[line + 1] : ft.text.len;
		bool member = false;
		dd_string qualifier = ld_string_make(NULL, 0);
		const dd_string line_text = ld_string_sub(ft.text, ft.starts[line], line_end - ft.starts[line]);
		if (rt_qualifier_before(line_text, column, &member, q->arena, &qualifier) != DD_OK)
		{
			q->failed = true;
			return;
		}
		rq_list cands = qualified(q, &ctx, qualifier, name, &res->found);
		finish(q, res, &cands, file, arguments, qualifies);
		return;
	}

	if (ctx.begin != RQ_NPOS)
	{
		const local_scan local = scan_locals(q, &toks, ctx.begin, site, name);
		if (local.found != RQ_NPOS)
		{
			res->found = RT_RESOLVE_LOCAL;
			res->at_declaration = local.at_site;
			res->local_line = toks.p[local.found].line;
			res->local_column = toks.p[local.found].column;
			return;
		}
	}

	rq_list cands = unqualified(q, &ctx, name, &res->found);
	if (res->found == RT_RESOLVE_GUESSED) res->ambiguous = spans_scopes(q, &cands);
	finish(q, res, &cands, file, arguments, qualifies);
}

static void query_init(rq* q, const rt_resolve_env* env)
{
	memset(q, 0, sizeof *q);
	q->env = env;
	q->arena = env->scratch;
	q->ix = &env->index;
	if (env->home.len != 0)
	{
		dd_string home;
		if (rt_resolve_normal(env->home, env->scratch, &home) != DD_OK)
		{
			q->failed = true;
			return;
		}
		if (home.len != 0 && home.p[home.len - 1] != '/') home = concat(q, home, dd_string_cstr("/"));
		q->home = home;
	}
}

dd_status rt_resolve_at(const rt_resolve_env* env, const uint32_t file, const uint32_t line, const uint32_t column,
                        rt_resolution* out)
{
	rq q;
	query_init(&q, env);
	resolve_core(&q, file, line, column, out);
	return q.failed ? DD_NO_MEMORY : DD_OK;
}

bool rt_resolve_name(const rt_resolve_env* env, const uint32_t file, const uint32_t line, const uint32_t column,
                     rt_resolved* out)
{
	memset(out, 0, sizeof *out);
	rt_resolution res;
	if (rt_resolve_at(env, file, line, column, &res) != DD_OK) return false;
	out->basis = res.found;
	if (res.found == RT_RESOLVE_LOCAL)
	{
		out->file = file;
		out->line = res.local_line;
		out->column = res.local_column;
		out->kind = RT_SYM_VARIABLE;
		return true;
	}
	if (res.candidates.len == 0) return false;
	const rt_symbol* c = &res.candidates.p[0];
	out->file = c->file;
	out->line = c->line;
	out->column = c->column;
	out->kind = c->kind;
	return true;
}

uint32_t rt_resolve_include(const rt_resolve_env* env, const uint32_t from, const dd_string name)
{
	rq q;
	query_init(&q, env);
	(void)query_tables(&q);
	const rt_resolve_src src = {&q, src_find_exact, src_path, src_named};
	return rt_resolve_include_from(&src, env->scratch, from, name);
}

dd_string rt_resolve_qualified(const rt_resolve_env* env, const rt_symbol* s)
{
	rq q;
	query_init(&q, env);
	return qualified_name(&q, s);
}

bool rt_resolve_class_scope(const rt_resolve_env* env, const dd_string scope)
{
	rq q;
	query_init(&q, env);
	return is_class_scope(&q, scope);
}
