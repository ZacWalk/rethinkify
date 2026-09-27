// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The declarations and imports the parsers of rt_lang read, and the names a lexical reference can be.

#include "rt_lang.h"

#include "rt_test_support.h"

#include <string.h>

static bool expect(rt_test_run* run, const bool value, const char* message)
{
	return rt_test_expect_true(run, value, dd_string_cstr(message));
}

static bool expect_size(rt_test_run* run, const size_t expected, const size_t actual, const char* message)
{
	return rt_test_expect_equal_size(run, expected, actual, dd_string_cstr(message));
}

typedef struct lang_case
{
	dd_arena names_arena;
	rt_names names;
	dd_arena scratch;
	dd_arena store;
	rt_parsed_file parsed;
} lang_case;

static void lang_case_init(lang_case* c)
{
	memset(c, 0, sizeof *c);
	dd_arena_init_growable(&c->names_arena, rt_alloc(), 0);
	dd_arena_init_growable(&c->scratch, rt_alloc(), 0);
	dd_arena_init_growable(&c->store, rt_alloc(), 0);
	(void)rt_names_init(&c->names, &c->names_arena);
}

static void lang_case_free(lang_case* c)
{
	dd_arena_free(&c->store);
	dd_arena_free(&c->scratch);
	dd_arena_free(&c->names_arena);
}

static bool parse_as(rt_test_run* run, lang_case* c, const txt_language lang, const char* text)
{
	const dd_status status = rt_lang_parse(lang, dd_string_cstr(text), 0, &c->names, &c->scratch, &c->store,
	                                       &c->parsed);
	return expect_size(run, (size_t)DD_OK, (size_t)status, "the parse succeeds");
}

static dd_string name_of(const lang_case* c, const rt_symbol* s)
{
	return rt_names_text(&c->names, s->name);
}

static const rt_symbol* symbol_named(const lang_case* c, const char* name)
{
	const dd_string want = dd_string_cstr(name);
	for (size_t i = 0; i < c->parsed.symbols.len; ++i)
		if (dd_string_eq(name_of(c, &c->parsed.symbols.p[i]), want)) return &c->parsed.symbols.p[i];
	return NULL;
}

// Whether a symbol called name, in scope, has a body that ends after the line it starts on.
static bool bodied_in(const lang_case* c, const char* name, const char* scope)
{
	const dd_string want = dd_string_cstr(name);
	const dd_string in = dd_string_cstr(scope);
	for (size_t i = 0; i < c->parsed.symbols.len; ++i)
	{
		const rt_symbol* s = &c->parsed.symbols.p[i];
		if (dd_string_eq(name_of(c, s), want) && dd_string_eq(rt_names_text(&c->names, s->scope), in) &&
		    s->end_line > s->line)
			return true;
	}
	return false;
}

static bool include_named(const lang_case* c, const char* name, const bool angled)
{
	const dd_string want = dd_string_cstr(name);
	for (size_t i = 0; i < c->parsed.includes.len; ++i)
	{
		const rt_include* inc = &c->parsed.includes.p[i];
		if (dd_string_eq(rt_names_text(&c->names, inc->name), want) && (inc->angled != 0) == angled) return true;
	}
	return false;
}

static const char rust_text[] = "/* outer /* nested */ comment fn fake_fn() {} */\n"
								"mod engine;\n"
								"use crate::core::Config;\n"
								"pub trait Runner<'a> {\n"
								"\tfn start(&self, cfg: &'a Config);\n"
								"}\n"
								"pub struct Worker {\n"
								"\tid: u32,\n"
								"}\n"
								"impl<'a> Runner<'a> for Worker {\n"
								"\tfn start(&self, _cfg: &'a Config) {\n"
								"\t\tlet s = r#\"fn not_a_func() {}\"#;\n"
								"\t\tlet _ = s;\n"
								"\t}\n"
								"}\n";

static const char csharp_text[] = "using System.Collections.Generic;\n"
								  "namespace Acme.Storage;\n"
								  "public interface IStore {\n"
								  "\tint Count { get; }\n"
								  "}\n"
								  "public sealed class BlobStore : IStore {\n"
								  "\tpublic int Count { get; private set; }\n"
								  "\tpublic string ReadAll() {\n"
								  "\t\tvar s = @\"class FakeClass {}\";\n"
								  "\t\treturn s;\n"
								  "\t}\n"
								  "}\n"
								  "public record StorageItem(string Key, long Size);\n";

static const char typescript_text[] = "import { Engine } from './engine';\n"
									  "export interface PanelProps { title: string; }\n"
									  "export class PanelView {\n"
									  "\trender() {\n"
									  "\t\treturn `class FakeTs {}`;\n"
									  "\t}\n"
									  "}\n";

static const char python_text[] = "from core import utils\n"
								  "class Pipeline:\n"
								  "    def run(self, x):\n"
								  "        return x + 1\n"
								  "def helper():\n"
								  "    return 0\n";

static void index_four_languages(rt_test_run* run, lang_case* c)
{
	if (!parse_as(run, c, TXT_LANG_RUST, rust_text)) return;
	if (!expect(run, symbol_named(c, "fake_fn") == NULL, "skips Rust nested block comments")) return;
	if (!expect(run, symbol_named(c, "not_a_func") == NULL, "skips Rust raw string literals")) return;
	const rt_symbol* runner = symbol_named(c, "Runner");
	if (!expect(run, runner != NULL && runner->kind == RT_SYM_TRAIT, "indexes Rust trait")) return;
	const rt_symbol* worker = symbol_named(c, "Worker");
	if (!expect(run, worker != NULL && worker->kind == RT_SYM_STRUCT, "indexes Rust struct")) return;
	if (!expect(run, bodied_in(c, "start", "Worker"), "indexes Rust impl method scoped to Worker with end_line"))
		return;
	if (!expect(run, c->parsed.includes.len >= 2, "captures Rust mod and use imports")) return;

	if (!parse_as(run, c, TXT_LANG_CSHARP, csharp_text)) return;
	if (!expect(run, symbol_named(c, "FakeClass") == NULL, "skips C# verbatim string")) return;
	const rt_symbol* store = symbol_named(c, "IStore");
	if (!expect(run, store != NULL && store->kind == RT_SYM_INTERFACE, "indexes C# interface")) return;
	const rt_symbol* blob = symbol_named(c, "BlobStore");
	if (!expect(run,
	            blob != NULL && dd_string_eq(rt_names_text(&c->names, blob->scope), dd_string_cstr("Acme.Storage")),
	            "scopes C# class under file-scoped namespace"))
		return;
	if (!expect(run, bodied_in(c, "ReadAll", "Acme.Storage.BlobStore"),
	            "indexes C# method with enclosing scope and end_line"))
		return;
	if (!expect(run, symbol_named(c, "StorageItem") != NULL, "indexes C# positional record")) return;
	if (!expect(run, c->parsed.includes.len != 0, "captures C# using directive")) return;

	if (!parse_as(run, c, TXT_LANG_TYPESCRIPT, typescript_text)) return;
	if (!expect(run, symbol_named(c, "FakeTs") == NULL, "skips TS template string")) return;
	if (!expect(run, symbol_named(c, "PanelProps") != NULL && symbol_named(c, "PanelView") != NULL,
	            "indexes TS interface and class"))
		return;
	if (!expect(run, c->parsed.includes.len != 0, "captures TS import")) return;

	if (!parse_as(run, c, TXT_LANG_PYTHON, python_text)) return;
	if (!expect(run, symbol_named(c, "Pipeline") != NULL && symbol_named(c, "helper") != NULL,
	            "indexes Python class and function"))
		return;
	const rt_symbol* pipeline = symbol_named(c, "Pipeline");
	const rt_symbol* method = symbol_named(c, "run");
	expect(run,
	       pipeline != NULL && method != NULL && pipeline->end_line >= 3 && method->line <= 3 && method->end_line >= 3,
	       "tracks Python indentation enclosing scopes");
}

static void should_index_rust_csharp_typescript_and_python(rt_test_run* run)
{
	lang_case c;
	lang_case_init(&c);
	index_four_languages(run, &c);
	lang_case_free(&c);
}

static void read_imports(rt_test_run* run, lang_case* c)
{
	if (!parse_as(run, c, TXT_LANG_RUST, rust_text)) return;
	if (!expect(run, include_named(c, "engine", true), "a Rust mod is an angled import")) return;
	if (!expect(run, include_named(c, "crate::core::Config", false), "a Rust use path keeps its segments")) return;

	if (!parse_as(run, c, TXT_LANG_CSHARP, csharp_text)) return;
	if (!expect(run, include_named(c, "System.Collections.Generic", false), "a C# using keeps its dotted name")) return;
	const rt_symbol* ns = symbol_named(c, "Acme.Storage");
	if (!expect(run, ns != NULL && ns->kind == RT_SYM_NAMESPACE && ns->scope == 0,
	            "a file-scoped namespace is a namespace symbol named by its whole name"))
		return;

	if (!parse_as(run, c, TXT_LANG_TYPESCRIPT, "import { Engine } from './engine';\nconst cfg = require('./config');\n"))
		return;
	if (!expect(run, include_named(c, "./engine", false), "a TypeScript import names its module")) return;
	if (!expect(run, include_named(c, "./config", false), "a require names its module")) return;

	if (!parse_as(run, c, TXT_LANG_PYTHON, "import os.path\nfrom .models import Item\n")) return;
	if (!expect(run, include_named(c, "os.path", false), "a Python import keeps its dotted name")) return;
	expect(run, include_named(c, "models", false), "a relative from-import drops its leading dots");
}

static void should_read_the_imports_of_each_language(rt_test_run* run)
{
	lang_case c;
	lang_case_init(&c);
	read_imports(run, &c);
	lang_case_free(&c);
}

static void end_python_block(rt_test_run* run, lang_case* c)
{
	static const char text[] = "def f(x):\n"
							   "    if x:\n"
							   "        return 1\n"
							   "    elif x > 2:\n"
							   "        return 2\n"
							   "    for i in x:\n"
							   "        pass\n";
	if (!parse_as(run, c, TXT_LANG_PYTHON, text)) return;
	const rt_symbol* f = symbol_named(c, "f");
	if (!expect(run, f != NULL && f->kind == RT_SYM_FUNCTION, "indexes a Python def")) return;
	expect_size(run, 6, f->end_line, "a function ends at its last code line");
}

static void should_end_a_python_block_at_its_last_line(rt_test_run* run)
{
	lang_case c;
	lang_case_init(&c);
	end_python_block(run, &c);
	lang_case_free(&c);
}

typedef struct lang_sample
{
	txt_language language;
	const char* text;
	const char* symbols; // "kind:qualified name" of each symbol, in order
	const char* what;
} lang_sample;

// Each once lost the declarations after it, or read some that are not there.
static const lang_sample lang_samples[] = {
	{TXT_LANG_C,
	 "int a(int x)\n"
	 "{\n"
	 "#if A\n"
	 "\tif (x) {\n"
	 "#else\n"
	 "\tif (!x) {\n"
	 "#endif\n"
	 "\t}\n"
	 "\treturn 3;\n"
	 "}\n"
	 "int last(void) {}\n",
	 "function:a function:last",
	 "a brace opened in both branches of a conditional"},
	{TXT_LANG_C,
	 "#if 0\n"
	 "int dead(void) { }\n"
	 "#else\n"
	 "int live(void) { }\n"
	 "#endif\n"
	 "int last(void) {}\n",
	 "function:live function:last",
	 "a branch that is never compiled"},
	{TXT_LANG_C,
	 "int knr(a, b) int a; int b; { return a + b; }\n"
	 "int last(void) {}\n",
	 "function:knr function:last",
	 "a K&R definition"},
	{TXT_LANG_C,
	 "int (*pick(int x))(int) { return 0; }\n"
	 "int last(void) {}\n",
	 "function:pick function:last",
	 "a function that returns a function pointer"},
	{TXT_LANG_C,
	 "_Static_assert(sizeof(int) == 4, \"x\");\n"
	 "int last(void) {}\n",
	 "function:last",
	 "a static assertion"},
	{TXT_LANG_C,
	 "#define MAKE(n) int n(void);\n"
	 "MAKE(foo)\n"
	 "__attribute__((noinline)) int odd(void) { }\n"
	 "[[nodiscard]] int even(void) { }\n"
	 "int last(void) {}\n",
	 "macro:MAKE function:odd function:even function:last",
	 "a macro call with no semicolon, and attributes"},
	{TXT_LANG_C,
	 "int class(void) { }\n"
	 "int use(int new) { return new; }\n"
	 "int last(void) {}\n",
	 "function:class function:use function:last",
	 "C++ keywords that C uses as names"},
	{TXT_LANG_TYPESCRIPT,
	 "const re = /[\"'`{]/g;\n"
	 "function last() {}\n",
	 "variable:re function:last",
	 "quotes and braces in a regular expression"},
	{TXT_LANG_TYPESCRIPT,
	 "const u = /https?:\\/\\//; function same() {}\n"
	 "function last() {}\n",
	 "variable:u function:same function:last",
	 "slashes in a regular expression"},
	{TXT_LANG_TYPESCRIPT,
	 "const t = `a ${b ? `n ${c} {` : 'x'}`;\n"
	 "function last() {}\n",
	 "variable:t function:last",
	 "a template in a template"},
	{TXT_LANG_TYPESCRIPT,
	 "const m = new Map<string, number>()\n"
	 "const enum E { A }\n"
	 "class K {\n"
	 "\t#n = 1\n"
	 "\tgo = () => { }\n"
	 "\tget v() { }\n"
	 "}\n"
	 "function last() {}\n",
	 "variable:m enum:E class:K function:K.go function:K.v function:last",
	 "no semicolons, and class members"},
	{TXT_LANG_JAVASCRIPT,
	 "function J() { return <div>it's {x}</div>; }\n"
	 "function last() {}\n",
	 "function:J function:last",
	 "an apostrophe in the text of an element"},
	{TXT_LANG_CSHARP,
	 "class C {\n"
	 "\tstring a = $\"{(t ? \"a{\" : \"b\")}\";\n"
	 "\tstring r = $$\"\"\"{ \"x\": {{1}} }\"\"\";\n"
	 "\tint Last() { }\n"
	 "}\n",
	 "class:C function:C.Last",
	 "quotes and braces in interpolated and raw strings"},
	{TXT_LANG_CSHARP,
	 "class C {\n"
	 "#region it's {\n"
	 "#endregion\n"
	 "#if X\n"
	 "\tvoid A() {\n"
	 "#else\n"
	 "\tvoid B() {\n"
	 "#endif\n"
	 "\t}\n"
	 "\tint Last() { }\n"
	 "}\n"
	 "class D {}\n",
	 "class:C function:C.A function:C.Last class:D",
	 "a region's title, and a brace opened in both branches"},
	{TXT_LANG_CSHARP,
	 "class C {\n"
	 "\tpublic int this[int i] => i;\n"
	 "\tpublic static C operator +(C a, C b) { }\n"
	 "\tList<C> All { get; } = new() { };\n"
	 "\tint Last() { }\n"
	 "}\n",
	 "class:C property:C.this function:C.operator + property:C.All function:C.Last",
	 "indexers, operators and initializers"},
	{TXT_LANG_RUST,
	 "const fn a() {}\n"
	 "static mut N: u32 = 0;\n"
	 "extern \"C\" {\n"
	 "\tfn b();\n"
	 "}\n"
	 "impl<T> Run for S<T> where T: Copy {\n"
	 "\tfn c() {}\n"
	 "}\n"
	 "fn last() {}\n",
	 "function:a variable:N function:b function:S::c function:last",
	 "qualified functions, foreign blocks and where clauses"},
};

static dd_string dump_symbols(rt_test_run* run, const lang_case* c, const char* sep)
{
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(rt_test_arena(run), 4096));
	for (size_t i = 0; i < c->parsed.symbols.len; ++i)
	{
		const rt_symbol* s = &c->parsed.symbols.p[i];
		const dd_string scope = rt_names_text(&c->names, s->scope);
		if (i != 0) ld_string_buf_add(&out, dd_string_cstr(" "));
		ld_string_buf_add(&out, rt_index_kind_name(s->kind));
		ld_string_buf_add(&out, dd_string_cstr(":"));
		ld_string_buf_add(&out, scope);
		if (scope.len != 0) ld_string_buf_add(&out, dd_string_cstr(sep));
		ld_string_buf_add(&out, name_of(c, s));
	}
	return ld_string_buf_text(&out);
}

static void should_keep_its_place_in_awkward_code(rt_test_run* run)
{
	for (size_t i = 0; i < sizeof lang_samples / sizeof lang_samples[0]; ++i)
	{
		const lang_sample* sample = &lang_samples[i];
		const bool colons = sample->language == TXT_LANG_C || sample->language == TXT_LANG_RUST;
		lang_case c;
		lang_case_init(&c);
		if (parse_as(run, &c, sample->language, sample->text))
			rt_test_expect_equal_string(run, dd_string_cstr(sample->symbols), dump_symbols(run, &c, colons ? "::" : "."),
			                            dd_string_cstr(sample->what));
		lang_case_free(&c);
	}
}

// The names of text, joined by spaces.
static dd_string names_in(rt_test_run* run, const txt_language language, const char* text)
{
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(rt_test_arena(run), 256));
	rt_lang_names names;
	txt_token token;
	rt_lang_names_begin(&names, language, dd_string_cstr(text));
	while (rt_lang_names_next(&names, &token))
	{
		if (ld_string_buf_text(&out).len != 0) ld_string_buf_add(&out, dd_string_cstr(" "));
		ld_string_buf_add(&out, txt_token_text(dd_string_cstr(text), &token));
	}
	return ld_string_buf_text(&out);
}

static void should_read_names_outside_comments_and_strings(rt_test_run* run)
{
	rt_test_expect_equal_string(run, dd_string_cstr("value other"),
	                            names_in(run, TXT_LANG_PYTHON, "value = other('hidden')  # hidden\n"),
	                            dd_string_cstr("Python"));
	rt_test_expect_equal_string(run, dd_string_cstr("const a b"),
	                            names_in(run, TXT_LANG_TYPESCRIPT, "const a = `hidden ${b}`;"),
	                            dd_string_cstr("the values in a template are code"));
	rt_test_expect_equal_string(run, dd_string_cstr("class x"), names_in(run, TXT_LANG_CSHARP, "@class = x;"),
	                            dd_string_cstr("the mark before a C# name is not part of it"));
	rt_test_expect_equal_string(run, dd_string_cstr("a Menu Item on go Menu Item"),
	                            names_in(run, TXT_LANG_JAVASCRIPT, "a = <Menu.Item on={go}>hidden</Menu.Item>;"),
	                            dd_string_cstr("a tag uses the names it is made of"));
}

static void should_index_rust_csharp_typescript_and_python_case(dd_test* t)
{
	rt_test_case(t, should_index_rust_csharp_typescript_and_python);
}

static void should_read_the_imports_of_each_language_case(dd_test* t)
{
	rt_test_case(t, should_read_the_imports_of_each_language);
}

static void should_end_a_python_block_at_its_last_line_case(dd_test* t)
{
	rt_test_case(t, should_end_a_python_block_at_its_last_line);
}

static void should_keep_its_place_in_awkward_code_case(dd_test* t)
{
	rt_test_case(t, should_keep_its_place_in_awkward_code);
}

static void should_read_names_outside_comments_and_strings_case(dd_test* t)
{
	rt_test_case(t, should_read_names_outside_comments_and_strings);
}

static const dd_test_case lang_cases[] = {
	{"should_index_rust_csharp_typescript_and_python", should_index_rust_csharp_typescript_and_python_case},
	{"should_read_the_imports_of_each_language", should_read_the_imports_of_each_language_case},
	{"should_end_a_python_block_at_its_last_line", should_end_a_python_block_at_its_last_line_case},
	{"should_keep_its_place_in_awkward_code", should_keep_its_place_in_awkward_code_case},
	{"should_read_names_outside_comments_and_strings", should_read_names_outside_comments_and_strings_case},
};

const dd_test_suite rt_lang_suite = {"lang", lang_cases, sizeof lang_cases / sizeof lang_cases[0]};
