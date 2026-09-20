// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Owner: WP8. The tests of rt_lang: the declarations and imports the parsers read, and the identifiers the lexical references
// scan (lang_parsers.cpp; tests_cpp.cpp "should index rust csharp typescript and python").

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

static bool parse_as(rt_test_run* run, lang_case* c, const rt_language lang, const char* text)
{
	const dd_status status = rt_lang_parse(lang, dd_string_cstr(text), 0, &c->names, NULL, NULL, &c->scratch, &c->store,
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
	if (!parse_as(run, c, RT_LANG_RUST, rust_text)) return;
	if (!expect(run, symbol_named(c, "fake_fn") == NULL, "skips Rust nested block comments")) return;
	if (!expect(run, symbol_named(c, "not_a_func") == NULL, "skips Rust raw string literals")) return;
	const rt_symbol* runner = symbol_named(c, "Runner");
	if (!expect(run, runner != NULL && runner->kind == RT_SYM_TRAIT, "indexes Rust trait")) return;
	const rt_symbol* worker = symbol_named(c, "Worker");
	if (!expect(run, worker != NULL && worker->kind == RT_SYM_STRUCT, "indexes Rust struct")) return;
	if (!expect(run, bodied_in(c, "start", "Worker"), "indexes Rust impl method scoped to Worker with end_line"))
		return;
	if (!expect(run, c->parsed.includes.len >= 2, "captures Rust mod and use imports")) return;

	if (!parse_as(run, c, RT_LANG_CSHARP, csharp_text)) return;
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

	if (!parse_as(run, c, RT_LANG_TYPESCRIPT, typescript_text)) return;
	if (!expect(run, symbol_named(c, "FakeTs") == NULL, "skips TS template string")) return;
	if (!expect(run, symbol_named(c, "PanelProps") != NULL && symbol_named(c, "PanelView") != NULL,
	            "indexes TS interface and class"))
		return;
	if (!expect(run, c->parsed.includes.len != 0, "captures TS import")) return;

	if (!parse_as(run, c, RT_LANG_PYTHON, python_text)) return;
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
	if (!parse_as(run, c, RT_LANG_RUST, rust_text)) return;
	if (!expect(run, include_named(c, "engine", true), "a Rust mod is an angled import")) return;
	if (!expect(run, include_named(c, "crate::core::Config", false), "a Rust use path keeps its segments")) return;

	if (!parse_as(run, c, RT_LANG_CSHARP, csharp_text)) return;
	if (!expect(run, include_named(c, "System.Collections.Generic", false), "a C# using keeps its dotted name")) return;
	const rt_symbol* ns = symbol_named(c, "Acme.Storage");
	if (!expect(run, ns != NULL && ns->kind == RT_SYM_NAMESPACE && ns->scope == 0,
	            "a file-scoped namespace is a namespace symbol named by its whole name"))
		return;

	if (!parse_as(run, c, RT_LANG_TYPESCRIPT, "import { Engine } from './engine';\nconst cfg = require('./config');\n"))
		return;
	if (!expect(run, include_named(c, "./engine", false), "a TypeScript import names its module")) return;
	if (!expect(run, include_named(c, "./config", false), "a require names its module")) return;

	if (!parse_as(run, c, RT_LANG_PYTHON, "import os.path\nfrom .models import Item\n")) return;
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

static void measure_python(rt_test_run* run, lang_case* c)
{
	static const char text[] = "def f(x):\n"
							   "    if x:\n"
							   "        return 1\n"
							   "    elif x > 2:\n"
							   "        return 2\n"
							   "    for i in x:\n"
							   "        pass\n";
	if (!parse_as(run, c, RT_LANG_PYTHON, text)) return;
	const rt_symbol* f = symbol_named(c, "f");
	if (!expect(run, f != NULL && f->kind == RT_SYM_FUNCTION, "indexes a Python def")) return;
	if (!expect_size(run, 3, f->complexity, "if, elif and for each add one")) return;
	if (!expect_size(run, 1, f->max_nesting, "the statements sit one level deep")) return;
	expect_size(run, 6, f->end_line, "a function ends at its last code line");
}

static void should_measure_python_complexity_and_block_ends(rt_test_run* run)
{
	lang_case c;
	lang_case_init(&c);
	measure_python(run, &c);
	lang_case_free(&c);
}

typedef struct ident_log
{
	dd_string items[64];
	size_t count;
} ident_log;

static void log_ident(void* ctx, const dd_string id)
{
	ident_log* log = (ident_log*)ctx;
	if (log->count < 64) log->items[log->count++] = id;
}

static bool logged(const ident_log* log, const char* text)
{
	const dd_string want = dd_string_cstr(text);
	for (size_t i = 0; i < log->count; ++i)
		if (dd_string_eq(log->items[i], want)) return true;
	return false;
}

static void should_keep_keywords_out_of_the_identifiers_it_feeds(rt_test_run* run)
{
	static const char text[] = "class A {\n"
							   "\tvoid M() {\n"
							   "\t\tvar x = this.Count;\n"
							   "\t}\n"
							   "}\n";
	lang_case c;
	ident_log log;
	lang_case_init(&c);
	memset(&log, 0, sizeof log);
	const dd_status status = rt_lang_parse(RT_LANG_CSHARP, dd_string_cstr(text), 0, &c.names, log_ident, &log,
	                                       &c.scratch, &c.store, &c.parsed);
	if (expect_size(run, (size_t)DD_OK, (size_t)status, "the parse succeeds") &&
	    expect(run, logged(&log, "Count"), "a body's name is fed"))
		expect(run, !logged(&log, "var") && !logged(&log, "this") && !logged(&log, "x"),
		       "a keyword or a one-byte name is not fed");
	lang_case_free(&c);
}

typedef struct scan_log
{
	dd_string text[16];
	uint32_t offset[16];
	uint32_t line[16];
	uint32_t column[16];
	size_t count;
} scan_log;

static void log_scan(void* ctx, const dd_string text, const uint32_t offset, const uint32_t line, const uint32_t column)
{
	scan_log* log = (scan_log*)ctx;
	if (log->count >= 16) return;
	log->text[log->count] = text;
	log->offset[log->count] = offset;
	log->line[log->count] = line;
	log->column[log->count] = column;
	++log->count;
}

static bool scanned(const scan_log* log, const char* text)
{
	const dd_string want = dd_string_cstr(text);
	for (size_t i = 0; i < log->count; ++i)
		if (dd_string_eq(log->text[i], want)) return true;
	return false;
}

static void should_scan_identifiers_skipping_comments_and_strings(rt_test_run* run)
{
	static const char python[] = "x = \"not_here\"  # nope\n"
								 "value = other\n";
	static const char typescript[] = "const a = `hidden`; b();\n";
	scan_log log;

	memset(&log, 0, sizeof log);
	rt_lang_scan_identifiers(RT_LANG_PYTHON, dd_string_cstr(python), log_scan, &log);
	if (!expect(run, scanned(&log, "value") && scanned(&log, "other"), "Python identifiers are read")) return;
	if (!expect(run, !scanned(&log, "not_here") && !scanned(&log, "nope"), "Python strings and comments are not read"))
		return;
	if (!expect_size(run, 31, log.offset[log.count - 1], "an identifier reports its byte offset")) return;
	if (!expect_size(run, 1, log.line[log.count - 1], "and its line")) return;
	if (!expect_size(run, 8, log.column[log.count - 1], "and its byte column")) return;

	memset(&log, 0, sizeof log);
	rt_lang_scan_identifiers(RT_LANG_TYPESCRIPT, dd_string_cstr(typescript), log_scan, &log);
	if (!expect(run, scanned(&log, "b") && !scanned(&log, "hidden"), "a TypeScript template is skipped")) return;

	memset(&log, 0, sizeof log);
	rt_lang_scan_identifiers(RT_LANG_CPP, dd_string_cstr("int a = b; // c\n"), log_scan, &log);
	expect(run, scanned(&log, "int") && scanned(&log, "b") && !scanned(&log, "c"),
	       "C++ identifiers come from rt_lex, without the comment");
}

static void should_refuse_the_languages_it_does_not_read(rt_test_run* run)
{
	lang_case c;
	lang_case_init(&c);
	const dd_status cpp = rt_lang_parse(RT_LANG_CPP, dd_string_cstr("int a;"), 0, &c.names, NULL, NULL, &c.scratch,
	                                    &c.store, &c.parsed);
	const dd_status none = rt_lang_parse(RT_LANG_NONE, dd_string_cstr("int a;"), 0, &c.names, NULL, NULL, &c.scratch,
	                                     &c.store, &c.parsed);
	expect_size(run, (size_t)DD_INVALID_ARGUMENT, (size_t)cpp, "C++ is read by rt_cparse_file");
	expect_size(run, (size_t)DD_INVALID_ARGUMENT, (size_t)none, "a text with no language is not read");
	lang_case_free(&c);
}

static void should_index_rust_csharp_typescript_and_python_case(dd_test* t)
{
	rt_test_case(t, should_index_rust_csharp_typescript_and_python);
}

static void should_read_the_imports_of_each_language_case(dd_test* t)
{
	rt_test_case(t, should_read_the_imports_of_each_language);
}

static void should_measure_python_complexity_and_block_ends_case(dd_test* t)
{
	rt_test_case(t, should_measure_python_complexity_and_block_ends);
}

static void should_keep_keywords_out_of_the_identifiers_it_feeds_case(dd_test* t)
{
	rt_test_case(t, should_keep_keywords_out_of_the_identifiers_it_feeds);
}

static void should_scan_identifiers_skipping_comments_and_strings_case(dd_test* t)
{
	rt_test_case(t, should_scan_identifiers_skipping_comments_and_strings);
}

static void should_refuse_the_languages_it_does_not_read_case(dd_test* t)
{
	rt_test_case(t, should_refuse_the_languages_it_does_not_read);
}

static const dd_test_case lang_cases[] = {
	{"should_index_rust_csharp_typescript_and_python", should_index_rust_csharp_typescript_and_python_case},
	{"should_read_the_imports_of_each_language", should_read_the_imports_of_each_language_case},
	{"should_measure_python_complexity_and_block_ends", should_measure_python_complexity_and_block_ends_case},
	{"should_keep_keywords_out_of_the_identifiers_it_feeds", should_keep_keywords_out_of_the_identifiers_it_feeds_case},
	{"should_scan_identifiers_skipping_comments_and_strings", should_scan_identifiers_skipping_comments_and_strings_case},
	{"should_refuse_the_languages_it_does_not_read", should_refuse_the_languages_it_does_not_read_case},
};

const dd_test_suite rt_lang_suite = {"lang", lang_cases, sizeof lang_cases / sizeof lang_cases[0]};
