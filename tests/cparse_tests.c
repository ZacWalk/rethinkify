// This file is part of Rethinkify, a native reviewer and navigator for code an AI agent writes.
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The declaration parser cases of tests_cpp.cpp that read one text's declarations: their kinds, scopes, positions, alternative
// branches, macros and the real-world idioms. The cases of the index itself (reparsing, several files, the includes and the
// enclosing scopes, the repository) are in rt_index_tests.c.

#include "rt_cparse.h"

#include "rt_app.h"
#include "rt_doc.h"
#include "rt_quick.h"
#include "rt_seams.h"
#include "rt_test_support.h"

#include "libdesktop/sys/sync.h"
#include "libdesktop/text/buffer.h"

#include <string.h>

// The offset of the first occurrence of needle in text, or text.len when there is none.
static size_t find_text(const dd_string text, const dd_string needle)
{
	for (size_t i = 0; i + needle.len <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle.p, needle.len) == 0) return i;
	}
	return text.len;
}

// Parses src as file 0: its names go into names, its declarations into out. False, with the failure recorded, when the parse fails.
static bool parse_text(rt_test_run* run, const dd_string src, rt_names* names, rt_parsed_file* out)
{
	dd_arena* arena = rt_test_arena(run);
	const bool ok = rt_names_init(names, arena) == DD_OK && rt_cparse_file(src, TXT_LANG_CPP, 0, names, arena, arena, out) == DD_OK;
	return rt_test_expect_true(run, ok, dd_string_cstr("the text parses"));
}

// The symbol's qualified name, as cpp::index::qualified_name gives it: its scope and its name joined by "::".
static dd_string qualified_name(dd_arena* arena, const rt_names* names, const rt_symbol* s)
{
	const dd_string name = rt_names_text(names, s->name);
	const dd_string scope = rt_names_text(names, s->scope);
	if (scope.len == 0) return name;
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(arena, scope.len + name.len + 3));
	ld_string_buf_add(&out, scope);
	ld_string_buf_add(&out, dd_string_cstr("::"));
	ld_string_buf_add(&out, name);
	return ld_string_buf_text(&out);
}

// The declarations of src, as index_dump gave them: "kind:qualified name" for each, in order, joined by spaces.
static dd_string index_dump(rt_test_run* run, const dd_string src)
{
	rt_names names;
	rt_parsed_file parsed;
	if (!parse_text(run, src, &names, &parsed)) return dd_string_cstr("");

	dd_arena* arena = rt_test_arena(run);
	ld_string_buf out = ld_string_buf_make(dd_arena_bytes(arena, (size_t)1 << 16));
	for (size_t i = 0; i < parsed.symbols.len; ++i)
	{
		const rt_symbol* s = &parsed.symbols.p[i];
		if (i != 0) ld_string_buf_add(&out, dd_string_cstr(" "));
		ld_string_buf_add(&out, rt_index_kind_name(s->kind));
		ld_string_buf_add(&out, dd_string_cstr(":"));
		ld_string_buf_add(&out, qualified_name(arena, &names, s));
	}
	return ld_string_buf_text(&out);
}

// The number of the declarations called name; the first of them is written to *first when there is one.
static size_t count_named(const rt_names* names, const rt_parsed_file* parsed, const dd_string name, const rt_symbol** first)
{
	size_t count = 0;
	for (size_t i = 0; i < parsed->symbols.len; ++i)
	{
		const rt_symbol* s = &parsed->symbols.p[i];
		if (!dd_string_eq(rt_names_text(names, s->name), name)) continue;
		if (count == 0 && first != NULL) *first = s;
		++count;
	}
	return count;
}

// Whether a declaration of the kind is called name in scope (any scope when scope is null).
static bool has_declaration(const rt_names* names, const rt_parsed_file* parsed, const char* name, rt_symbol_kind kind,
                            const char* scope)
{
	for (size_t i = 0; i < parsed->symbols.len; ++i)
	{
		const rt_symbol* s = &parsed->symbols.p[i];
		if (s->kind != (uint8_t)kind || !dd_string_eq(rt_names_text(names, s->name), dd_string_cstr(name))) continue;
		if (scope == NULL || dd_string_eq(rt_names_text(names, s->scope), dd_string_cstr(scope))) return true;
	}
	return false;
}

// The offset of the first byte of the line that holds offset.
static size_t line_start_of(const dd_string text, const size_t offset)
{
	size_t start = offset;
	while (start > 0 && text.p[start - 1] != '\n') --start;
	return start;
}

static void should_index_namespaces_and_types(rt_test_run* run)
{
	if (!rt_test_expect_equal_string(run, dd_string_cstr("namespace:a class:a::b struct:a::b::c variable:a::b::c::x"),
	                                 index_dump(run, dd_string_cstr("namespace a { class b { struct c { int x; }; }; }")),
	                                 dd_string_cstr("the nested declarations")))
		return;
	(void)rt_test_expect_equal_string(run, dd_string_cstr("struct:item function:item::run variable:final"),
	                                  index_dump(run, dd_string_cstr("struct item final : base { void run(); }; struct item final;")),
	                                  dd_string_cstr("a final struct and a variable named final"));
}

static void should_index_a_nested_namespace_name(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("namespace:a::b function:a::b::f"),
	                                  index_dump(run, dd_string_cstr("namespace a::b { void f() {} }")),
	                                  dd_string_cstr("the namespace keeps its full name"));
}

static void should_index_functions_and_methods(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(
	    run, dd_string_cstr("class:widget function:widget::draw function:widget::~widget function:widget::hidden"),
	    index_dump(run, dd_string_cstr("class widget { public: void draw(int n); ~widget(); private: int hidden(); };")),
	    dd_string_cstr("the methods of a class"));
}

static void should_index_an_out_of_line_definition(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("function:app_state::open_path"),
	                                  index_dump(run, dd_string_cstr("void app_state::open_path(const path& p, int line) { body(); }")),
	                                  dd_string_cstr("the definition is qualified by its class"));
}

static void should_index_a_constructor_with_an_initialiser_list(rt_test_run* run)
{
	// The initialiser list's parentheses must not be mistaken for the parameter list
	(void)rt_test_expect_equal_string(run, dd_string_cstr("function:widget::widget"),
	                                  index_dump(run, dd_string_cstr("widget::widget(int n) : _a(n), _b(0) { setup(); }")),
	                                  dd_string_cstr("the constructor"));
}

static void should_skip_constructor_braced_initializers_and_body(rt_test_run* run)
{
	if (!rt_test_expect_equal_string(
	        run, dd_string_cstr("class:widget function:widget::widget function:widget::after"),
	        index_dump(run, dd_string_cstr("class widget { widget() : first{make()}, second(0), third{{1, 2}} "
	                                       "{ hidden(); } void after(); };")),
	        dd_string_cstr("the class's members")))
		return;
	(void)rt_test_expect_equal_string(run, dd_string_cstr("function:widget::widget function:after"),
	                                  index_dump(run, dd_string_cstr("widget::widget() : widget{make()} { hidden(); } void after();")),
	                                  dd_string_cstr("an out-of-line constructor"));
}

static void should_index_declarations_not_initializer_references(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(
	    run, dd_string_cstr("variable:count variable:copied variable:folded variable:text variable:callback variable:values"),
	    index_dump(run, dd_string_cstr("int count = source;\nauto copied = other::make();\n"
	                                   "auto folded = first < last ? yes : no;\nconst char* text = \"hello\";\n"
	                                   "auto callback = [] { hidden(); };\nstd::vector<int> values{make(), 2};\n")),
	    dd_string_cstr("the variables, not the names they are initialised from"));
}

static void should_skip_single_extern_linkage_function_bodies(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("function:entry function:second function:third"),
	                                  index_dump(run, dd_string_cstr("extern \"C\" int entry() { hidden(); }\n"
	                                                                 "extern \"C\" { void second() { also_hidden(); } void third(); }\n")),
	                                  dd_string_cstr("the functions of extern \"C\""));
}

static void should_index_functions_and_variables_with_c_tag_types(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(
	    run, dd_string_cstr("function:create variable:shared function:evaluate function:select function:trailing"),
	    index_dump(run, dd_string_cstr("struct item* create(void) { hidden(); }\n"
	                                   "struct item* shared = acquire();\n"
	                                   "enum status evaluate(void) { also_hidden(); }\n"
	                                   "union value* select(void);\n"
	                                   "auto trailing() -> struct item { return {}; }\n")),
	    dd_string_cstr("the functions and variables named after a tag type"));
}

static void should_keep_template_arguments_out_of_declaration_names(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("variable:table function:queue::take"),
	                                  index_dump(run, dd_string_cstr("std::map<key, std::vector<value>> table;\n"
	                                                                 "template<class T> std::vector<T> queue<T>::take() { hidden(); }\n")),
	                                  dd_string_cstr("the names without their template arguments"));
}

static void should_index_operators(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(
	    run, dd_string_cstr("class:v function:v::operator== function:v::operator() function:v::operator[]"),
	    index_dump(run, dd_string_cstr("class v { bool operator==(const v& o) const; int operator()(int i); "
	                                   "int operator[](int i); };")),
	    dd_string_cstr("the operators, with their punctuation"));
}

static void should_skip_function_bodies(rt_test_run* run)
{
	// Locals, lambdas and nested blocks inside a body declare nothing the index wants
	(void)rt_test_expect_equal_string(run, dd_string_cstr("function:f"),
	                                  index_dump(run, dd_string_cstr("void f() { int local = 1; struct inner { int y; }; auto g = [](int a) "
	                                                                 "{ return a; }; if (local) { int deeper = 2; } }")),
	                                  dd_string_cstr("only the function"));
}

static void should_index_enumerators(rt_test_run* run)
{
	if (!rt_test_expect_equal_string(run, dd_string_cstr("enum:colour enumerator:colour::red enumerator:colour::green enumerator:colour::blue"),
	                                 index_dump(run, dd_string_cstr("enum class colour : int { red, green = 4, blue };")),
	                                 dd_string_cstr("an enum class")))
		return;
	(void)rt_test_expect_equal_string(run, dd_string_cstr("enum:colour enumerator:colour::red enumerator:colour::blue"),
	                                  index_dump(run, dd_string_cstr("enum struct colour { red = other::red, blue = other::blue };")),
	                                  dd_string_cstr("an enum struct, whose initialisers are no names"));
}

static void should_index_aliases_and_concepts(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(
	    run, dd_string_cstr("alias:notify alias:visit struct:hooks variable:hooks::read variable:table function:next"),
	    index_dump(run, dd_string_cstr("typedef void (*notify)(int code);\n"
	                                   "typedef int visit(void *ctx);\n"
	                                   "struct hooks { result_t (* /* callback */ read)(int fd); };\n"
	                                   "int (*const table)[4] = 0;\nvoid next(void);")),
	    dd_string_cstr("callbacks, pointer members and array pointers name the declarator, not its return type"));
	(void)rt_test_expect_equal_string(run, dd_string_cstr("alias:byte_span alias:ulong concept:small"),
	                                  index_dump(run, dd_string_cstr("using byte_span = std::span<const char>;\n"
	                                                                 "typedef unsigned long ulong;\n"
	                                                                 "using namespace std;\n"
	                                                                 "using std::swap;\n"
	                                                                 "template <typename T> concept small = sizeof(T) < 8;\n")),
	                                  dd_string_cstr("the aliases and the concept, not the using directives"));
}

static void should_index_a_template_without_its_parameters(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("struct:pair function:pair::get"),
	                                  index_dump(run, dd_string_cstr("template <typename T, int N> struct pair { T get() const { return {}; } };")),
	                                  dd_string_cstr("the struct and its method"));
}

static void should_index_macros(rt_test_run* run)
{
	if (!rt_test_expect_equal_string(run, dd_string_cstr("macro:MAX_SIZE macro:CHECK function:f"),
	                                 index_dump(run, dd_string_cstr("#define MAX_SIZE 10\n#define CHECK(x) \\\n  ((x) != 0)\nvoid f() {}\n")),
	                                 dd_string_cstr("macros, one spliced over two lines")))
		return;
	if (!rt_test_expect_equal_string(run, dd_string_cstr("macro:CHECK function:f"),
	                                 index_dump(run, dd_string_cstr("/* prefix */ #define CHECK(x) hidden(x)\nvoid f() {}\n")),
	                                 dd_string_cstr("a macro after a comment")))
		return;
	(void)rt_test_expect_equal_string(run, dd_string_cstr("macro:VALUE function:f"),
	                                  index_dump(run, dd_string_cstr("#define VALUE /* end\n */ int value;\nvoid f() {}\n")),
	                                  dd_string_cstr("a macro whose body spans a comment"));
}

static void should_not_index_a_forward_declaration(rt_test_run* run)
{
	(void)rt_test_expect_equal_string(run, dd_string_cstr("class:real"),
	                                  index_dump(run, dd_string_cstr("class fwd;\nstruct also_fwd;\nclass real { };")),
	                                  dd_string_cstr("only the definition"));
}

static void should_mark_an_alternative_branch(rt_test_run* run)
{
	rt_names names;
	rt_parsed_file parsed;
	if (!parse_text(run, dd_string_cstr("#ifdef WIN32\nvoid f() {}\n#else\nvoid g() {}\n#endif\nvoid h() {}\n"), &names, &parsed))
		return;
	if (!rt_test_expect_equal_size(run, 3, parsed.symbols.len, dd_string_cstr("three declarations"))) return;
	(void)rt_test_expect_equal_size(run, 0, parsed.symbols.p[0].flags & RT_SYMBOL_ALTERNATIVE_BRANCH,
	                                dd_string_cstr("the first branch is plain"));
	if (!rt_test_expect_true(run, (parsed.symbols.p[1].flags & RT_SYMBOL_ALTERNATIVE_BRANCH) != 0,
	                         dd_string_cstr("the #else branch is marked")))
		return;
	(void)rt_test_expect_equal_size(run, 0, parsed.symbols.p[2].flags & RT_SYMBOL_ALTERNATIVE_BRANCH,
	                                dd_string_cstr("and #endif clears it"));
}

static void should_report_where_a_symbol_was_declared(rt_test_run* run)
{
	rt_names names;
	rt_parsed_file parsed;
	if (!parse_text(run, dd_string_cstr("namespace pf\n{\n\tvoid run_ui(int t) {}\n}\n"), &names, &parsed)) return;

	const rt_symbol* found = NULL;
	if (!rt_test_expect_equal_size(run, 1, count_named(&names, &parsed, dd_string_cstr("run_ui"), &found),
	                               dd_string_cstr("one declaration of run_ui")))
		return;
	(void)rt_test_expect_equal_string(run, dd_string_cstr("pf"), rt_names_text(&names, found->scope),
	                                  dd_string_cstr("in the namespace"));
	(void)rt_test_expect_equal_size(run, 2, found->line, dd_string_cstr("on the third line"));
	(void)rt_test_expect_equal_size(run, 0, count_named(&names, &parsed, dd_string_cstr("missing"), NULL),
	                                dd_string_cstr("and an unknown name finds nothing"));
}

static void should_record_where_a_symbol_starts(rt_test_run* run)
{
	rt_names names;
	rt_parsed_file parsed;
	if (!parse_text(run, dd_string_cstr("namespace pf\n{\n\tvoid run_ui(int t);\n}\n"), &names, &parsed)) return;

	const rt_symbol* found = NULL;
	if (!rt_test_expect_equal_size(run, 1, count_named(&names, &parsed, dd_string_cstr("run_ui"), &found),
	                               dd_string_cstr("one declaration of run_ui")))
		return;
	(void)rt_test_expect_equal_size(run, 2, found->line, dd_string_cstr("its line"));
	(void)rt_test_expect_equal_size(run, 6, found->column, dd_string_cstr("columns are byte offsets, so a tab counts once"));
}

static void should_record_alias_concept_and_namespace_name_positions(rt_test_run* run)
{
	const dd_string src = dd_string_cstr("using value = other::type;\n"
	                                     "template<class T> concept valid = requirement<T>;\n"
	                                     "namespace nested::inner { }\n");
	rt_names names;
	rt_parsed_file parsed;
	if (!parse_text(run, src, &names, &parsed)) return;

	const dd_string targets[] = {dd_string_cstr("value"), dd_string_cstr("valid"), dd_string_cstr("nested::inner")};
	for (size_t i = 0; i < sizeof targets / sizeof targets[0]; ++i)
	{
		const dd_string name = targets[i];
		const rt_symbol* found = NULL;
		if (!rt_test_expect_equal_size(run, 1, count_named(&names, &parsed, name, &found), name)) return;

		const size_t start = find_text(src, name);
		(void)rt_test_expect_equal_size(run, start, found->offset, name);
		(void)rt_test_expect_equal_size(run, start - line_start_of(src, start), found->column, name);
		(void)rt_test_expect_true(run, dd_string_eq(ld_string_sub(src, found->offset, name.len), name),
		                          dd_string_cstr("the target selects its name"));
	}
}

static void should_index_real_world_oss_cpp_idioms(rt_test_run* run)
{
	const dd_string src = dd_string_cstr("class JXL_EXPORT [[nodiscard]] Decoder final : public Base {\n"
	                                     "\tvoid decode();\n"
	                                     "};\n"
	                                     "struct __declspec(dllexport) alignas(64) CacheNode {\n"
	                                     "\tint key;\n"
	                                     "};\n"
	                                     "struct Outer::Inner {\n"
	                                     "\tvoid nested_fn() {}\n"
	                                     "};\n"
	                                     "typedef struct {\n"
	                                     "\tint w;\n"
	                                     "\tint h;\n"
	                                     "} AVSize;\n"
	                                     "typedef struct AVPacket {\n"
	                                     "\tint size;\n"
	                                     "} AVPacket;\n"
	                                     "HWY_BEFORE_NAMESPACE()\n"
	                                     "namespace hwy {\n"
	                                     "\tvoid simd_kernel() { int local = 0; }\n"
	                                     "}\n"
	                                     "template<typename T>\n"
	                                     "void check_concept(T t) requires requires(T x) { x.foo(); } {\n"
	                                     "\tt.foo();\n"
	                                     "}\n");
	rt_names names;
	rt_parsed_file parsed;
	if (!parse_text(run, src, &names, &parsed)) return;

	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "Decoder", RT_SYM_CLASS, NULL),
	                          dd_string_cstr("indexes class after export macro and attribute"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "decode", RT_SYM_FUNCTION, "Decoder"),
	                          dd_string_cstr("indexes method inside exported class"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "CacheNode", RT_SYM_STRUCT, NULL),
	                          dd_string_cstr("indexes struct after __declspec and alignas"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "Inner", RT_SYM_STRUCT, "Outer"),
	                          dd_string_cstr("indexes out-of-line Outer::Inner struct"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "nested_fn", RT_SYM_FUNCTION, "Outer::Inner"),
	                          dd_string_cstr("indexes method in Outer::Inner"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "AVSize", RT_SYM_TYPE_ALIAS, NULL),
	                          dd_string_cstr("indexes anonymous typedef struct name"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "AVPacket", RT_SYM_STRUCT, NULL),
	                          dd_string_cstr("indexes named typedef struct"));
	(void)rt_test_expect_equal_size(run, 1, count_named(&names, &parsed, dd_string_cstr("AVPacket"), NULL),
	                                dd_string_cstr("does not duplicate named typedef struct"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "simd_kernel", RT_SYM_FUNCTION, "hwy"),
	                          dd_string_cstr("indexes namespace after un-semicoloned macro call"));
	(void)rt_test_expect_true(run, has_declaration(&names, &parsed, "check_concept", RT_SYM_FUNCTION, NULL),
	                          dd_string_cstr("indexes C++20 function with requires-expression"));
}

typedef struct cparse_jobs
{
	rt_seams saved;
	rt_seams installed;
	sys_event announced;
} cparse_jobs;

static dd_status cparse_quiet_post(void* ctx, uint64_t token, int64_t value)
{
	(void)token;
	(void)value;
	sys_event_set(ctx);
	return DD_OK;
}

static bool cparse_jobs_start(cparse_jobs* cj, rt_test_run* run)
{
	memset(cj, 0, sizeof *cj);
	cj->saved = *rt_seams_get();
	cj->installed = cj->saved;
	cj->installed.ctx = &cj->announced;
	cj->installed.post = cparse_quiet_post;
	dd_error se;
	memset(&se, 0, sizeof se);
	if (sys_event_init(&cj->announced, false, false, &se) != DD_OK)
	{
		(void)rt_test_expect_true(run, false, dd_string_cstr("the announcement event starts"));
		return false;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	if (rt_jobs_start(&rt_state()->jobs, 1, &error) != DD_OK)
	{
		(void)rt_test_expect_true(run, false, dd_string_cstr("the job scheduler starts"));
		sys_event_destroy(&cj->announced);
		return false;
	}
	rt_seams_set(&cj->installed);
	return true;
}

static void cparse_jobs_stop(cparse_jobs* cj)
{
	rt_jobs_stop(&rt_state()->jobs);
	rt_cparse_free();
	rt_seams_set(&cj->saved);
	sys_event_destroy(&cj->announced);
}

static bool drain_symbols(cparse_jobs* cj, const uint32_t want)
{
	uint32_t handled = 0;
	while (handled < want)
	{
		rt_ticket ticket;
		const dd_block* result = NULL;
		while (rt_job_take(&rt_state()->jobs, RT_JOB_SYMBOLS, &ticket, &result))
		{
			rt_cparse_job_done(ticket, result);
			++handled;
		}
		if (handled >= want) break;
		if (sys_event_wait(&cj->announced, 10000) != DD_OK) return false;
	}
	return true;
}

static rt_doc* open_overlay_doc(rt_test_run* run, const char* name, const char* text)
{
	dd_string path = {0};
	if (!rt_test_file(run, dd_string_cstr(name), &path)) return NULL;
	rt_doc* doc = NULL;
	if (rt_doc_new(path, &doc) != DD_OK) return NULL;
	if (txt_buffer_set_text(rt_doc_buffer(doc), dd_string_cstr(text)) != DD_OK)
	{
		rt_doc_free(doc);
		return NULL;
	}
	txt_buffer_set_modified(rt_doc_buffer(doc), false);
	rt_doc_free(rt_docs_add(&rt_state()->docs, doc));
	return doc;
}

static bool replace_doc_all(rt_doc* doc, const char* text)
{
	txt_buffer* buf = rt_doc_buffer(doc);
	txt_group g;
	if (txt_group_begin(buf, &g) != DD_OK) return false;
	txt_selection sel;
	const dd_status st = txt_buffer_replace_text(&g, txt_buffer_all(buf), dd_string_cstr(text), &sel);
	txt_group_end(&g);
	return st == DD_OK;
}

static void should_refresh_unsaved_and_undone_open_documents(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_docs saved_docs = app->docs;
	app->docs = (rt_docs){.active = RT_RESIDENT_DOCUMENTS};
	cparse_jobs cj;
	if (!cparse_jobs_start(&cj, run))
	{
		app->docs = saved_docs;
		return;
	}

	rt_doc* header = open_overlay_doc(run, "test.h", "void before();");
	rt_doc* caller = open_overlay_doc(run, "test.cpp", "void caller() {}");
	if (rt_test_expect_true(run, header != NULL && caller != NULL, dd_string_cstr("test documents open")) &&
	    rt_test_expect_true(run, rt_cparse_request() == DD_OK && drain_symbols(&cj, 1),
	                        dd_string_cstr("initial overlay parses")))
	{
		size_t count = 0;
		const rt_symbol* syms = rt_index_symbols_in(app->symbols.symbols, &count);
		rt_test_expect_true(run, syms != NULL && count >= 2, dd_string_cstr("overlay holds both open files"));
		rt_symbol_view found = {0};
		rt_test_expect_true(run, rt_index_find(dd_string_cstr("before"), rt_test_arena(run), &found) == DD_OK &&
		                             found.len == 1,
		                    dd_string_cstr("initial declaration is in overlay"));
		uint32_t hfile = 0;
		if (rt_test_expect_true(run, rt_index_find_file(rt_doc_path(header), &hfile),
		                        dd_string_cstr("overlay resolves open header path")))
		{
			rt_test_expect_true(run, (hfile & RT_INDEX_OVERLAY_BIT) != 0,
			                    dd_string_cstr("overlay file id carries overlay bit"));
			rt_test_expect_equal_string(run, rt_doc_path(header), rt_index_file_path(hfile),
			                            dd_string_cstr("rt_index_file_path resolves overlay file"));
		}

		if (rt_test_expect_true(run, replace_doc_all(header, "void after();"), dd_string_cstr("edits inactive header")) &&
		    rt_test_expect_true(run, rt_cparse_request() == DD_OK && drain_symbols(&cj, 1),
		                        dd_string_cstr("edited overlay parses")))
		{
			rt_test_expect_true(run, rt_index_find(dd_string_cstr("after"), rt_test_arena(run), &found) == DD_OK &&
			                             found.len == 1,
			                    dd_string_cstr("lookup sees inactive unsaved declaration"));
			rt_test_expect_true(run, rt_index_find(dd_string_cstr("before"), rt_test_arena(run), &found) == DD_OK &&
			                             found.len == 0,
			                    dd_string_cstr("old declaration removed"));
		}

		txt_location caret = {0};
		(void)txt_buffer_undo(rt_doc_buffer(header), &caret);
		rt_test_expect_true(run, !txt_buffer_is_modified(rt_doc_buffer(header)),
		                    dd_string_cstr("undo reaches clean text"));
		if (rt_test_expect_true(run, rt_cparse_request() == DD_OK && drain_symbols(&cj, 1),
		                        dd_string_cstr("undone overlay parses")))
		{
			rt_test_expect_true(run, rt_index_find(dd_string_cstr("before"), rt_test_arena(run), &found) == DD_OK &&
			                             found.len == 1,
			                    dd_string_cstr("clean undo updates the overlay"));
			rt_test_expect_true(run, rt_index_find(dd_string_cstr("after"), rt_test_arena(run), &found) == DD_OK &&
			                             found.len == 0,
			                    dd_string_cstr("undone declaration removed"));
		}
	}

	cparse_jobs_stop(&cj);
	if (header != NULL) rt_doc_free(rt_docs_remove(&app->docs, header));
	if (caller != NULL) rt_doc_free(rt_docs_remove(&app->docs, caller));
	app->docs = saved_docs;
}

static void should_discard_stale_overlay_job(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_docs saved_docs = app->docs;
	app->docs = (rt_docs){.active = RT_RESIDENT_DOCUMENTS};
	cparse_jobs cj;
	if (!cparse_jobs_start(&cj, run))
	{
		app->docs = saved_docs;
		return;
	}

	rt_doc* doc = open_overlay_doc(run, "fresh.cpp", "void initial();");
	if (rt_test_expect_true(run, doc != NULL, dd_string_cstr("fresh document opens")) &&
	    rt_test_expect_true(run, rt_cparse_request() == DD_OK, dd_string_cstr("first overlay job starts")) &&
	    rt_test_expect_true(run, replace_doc_all(doc, "void latest();"), dd_string_cstr("edits fresh document")) &&
	    rt_test_expect_true(run, rt_cparse_request() == DD_OK && drain_symbols(&cj, 2),
	                        dd_string_cstr("both overlay jobs drain")))
	{
		rt_symbol_view found = {0};
		rt_test_expect_true(run, rt_index_find(dd_string_cstr("latest"), rt_test_arena(run), &found) == DD_OK &&
		                             found.len == 1,
		                    dd_string_cstr("overlay keeps latest unsaved text"));
		rt_test_expect_true(run, rt_index_find(dd_string_cstr("initial"), rt_test_arena(run), &found) == DD_OK &&
		                             found.len == 0,
		                    dd_string_cstr("stale overlay job cannot replace newer edits"));
	}

	cparse_jobs_stop(&cj);
	if (doc != NULL) rt_doc_free(rt_docs_remove(&app->docs, doc));
	app->docs = saved_docs;
}

static void should_not_settle_symbols_until_the_edit_is_parsed(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_docs saved_docs = app->docs;
	app->docs = (rt_docs){.active = RT_RESIDENT_DOCUMENTS};
	cparse_jobs cj;
	if (!cparse_jobs_start(&cj, run))
	{
		app->docs = saved_docs;
		return;
	}

	rt_doc* doc = open_overlay_doc(run, "settle.cpp", "void first();");
	if (rt_test_expect_true(run, doc != NULL, dd_string_cstr("document opens")) &&
	    rt_test_expect_true(run, rt_cparse_request() == DD_OK, dd_string_cstr("overlay job starts")))
	{
		rt_test_expect_true(run, !rt_cparse_settled(), dd_string_cstr("a running parse is not settled"));
		rt_test_expect_true(run, drain_symbols(&cj, 1) && rt_cparse_settled(),
		                    dd_string_cstr("the parsed overlay is settled"));
		rt_test_expect_true(run, replace_doc_all(doc, "void second();") && !rt_cparse_settled(),
		                    dd_string_cstr("an edit not yet asked for is not settled"));
		rt_test_expect_true(run, rt_cparse_request() == DD_OK && drain_symbols(&cj, 1) && rt_cparse_settled(),
		                    dd_string_cstr("the edit's parse settles"));
	}

	cparse_jobs_stop(&cj);
	if (doc != NULL) rt_doc_free(rt_docs_remove(&app->docs, doc));
	app->docs = saved_docs;
}

static void should_index_namespaces_and_types_case(dd_test* t)
{
	rt_test_case(t, should_index_namespaces_and_types);
}

static void should_index_a_nested_namespace_name_case(dd_test* t)
{
	rt_test_case(t, should_index_a_nested_namespace_name);
}

static void should_index_functions_and_methods_case(dd_test* t)
{
	rt_test_case(t, should_index_functions_and_methods);
}

static void should_index_an_out_of_line_definition_case(dd_test* t)
{
	rt_test_case(t, should_index_an_out_of_line_definition);
}

static void should_index_a_constructor_with_an_initialiser_list_case(dd_test* t)
{
	rt_test_case(t, should_index_a_constructor_with_an_initialiser_list);
}

static void should_skip_constructor_braced_initializers_and_body_case(dd_test* t)
{
	rt_test_case(t, should_skip_constructor_braced_initializers_and_body);
}

static void should_index_declarations_not_initializer_references_case(dd_test* t)
{
	rt_test_case(t, should_index_declarations_not_initializer_references);
}

static void should_skip_single_extern_linkage_function_bodies_case(dd_test* t)
{
	rt_test_case(t, should_skip_single_extern_linkage_function_bodies);
}

static void should_index_functions_and_variables_with_c_tag_types_case(dd_test* t)
{
	rt_test_case(t, should_index_functions_and_variables_with_c_tag_types);
}

static void should_keep_template_arguments_out_of_declaration_names_case(dd_test* t)
{
	rt_test_case(t, should_keep_template_arguments_out_of_declaration_names);
}

static void should_index_operators_case(dd_test* t)
{
	rt_test_case(t, should_index_operators);
}

static void should_skip_function_bodies_case(dd_test* t)
{
	rt_test_case(t, should_skip_function_bodies);
}

static void should_index_enumerators_case(dd_test* t)
{
	rt_test_case(t, should_index_enumerators);
}

static void should_index_aliases_and_concepts_case(dd_test* t)
{
	rt_test_case(t, should_index_aliases_and_concepts);
}

static void should_index_a_template_without_its_parameters_case(dd_test* t)
{
	rt_test_case(t, should_index_a_template_without_its_parameters);
}

static void should_index_macros_case(dd_test* t)
{
	rt_test_case(t, should_index_macros);
}

static void should_not_index_a_forward_declaration_case(dd_test* t)
{
	rt_test_case(t, should_not_index_a_forward_declaration);
}

static void should_mark_an_alternative_branch_case(dd_test* t)
{
	rt_test_case(t, should_mark_an_alternative_branch);
}

static void should_report_where_a_symbol_was_declared_case(dd_test* t)
{
	rt_test_case(t, should_report_where_a_symbol_was_declared);
}

static void should_record_where_a_symbol_starts_case(dd_test* t)
{
	rt_test_case(t, should_record_where_a_symbol_starts);
}

static void should_record_alias_concept_and_namespace_name_positions_case(dd_test* t)
{
	rt_test_case(t, should_record_alias_concept_and_namespace_name_positions);
}

static void should_index_real_world_oss_cpp_idioms_case(dd_test* t)
{
	rt_test_case(t, should_index_real_world_oss_cpp_idioms);
}

static void should_refresh_unsaved_and_undone_open_documents_case(dd_test* t)
{
	rt_test_case(t, should_refresh_unsaved_and_undone_open_documents);
}

static void should_discard_stale_overlay_job_case(dd_test* t)
{
	rt_test_case(t, should_discard_stale_overlay_job);
}

static void should_not_settle_symbols_until_the_edit_is_parsed_case(dd_test* t)
{
	rt_test_case(t, should_not_settle_symbols_until_the_edit_is_parsed);
}

// The document's symbols open on the one that holds the caret, until something is typed.
static void should_list_the_symbols_on_the_one_being_read(rt_test_run* run)
{
	rt_app* app = rt_state();
	const rt_docs saved_docs = app->docs;
	app->docs = (rt_docs){.active = RT_RESIDENT_DOCUMENTS};
	cparse_jobs cj;
	if (!cparse_jobs_start(&cj, run))
	{
		app->docs = saved_docs;
		return;
	}
	rt_doc* doc = open_overlay_doc(run, "read.c", "void one() {\n}\nvoid two() {\n\n}\nvoid three() {\n}\n");
	if (rt_test_expect_true(run, doc != NULL && rt_cparse_request() == DD_OK && drain_symbols(&cj, 1),
	                        dd_string_cstr("the document parses")))
	{
		const txt_location inside = {0, 3};
		txt_buffer_select(rt_doc_buffer(doc), (txt_selection){inside, inside});
		(void)rt_quick_query(RT_PREFIX_SYMBOL, (dd_string){0}, (dd_string){0}, 1);
		size_t count = 0;
		const rt_quick_row* rows = rt_quick_rows(&count);
		uint32_t query = 0;
		int32_t selected = -1;
		dd_string message = {0};
		rt_quick_answer_info(&query, &selected, &message);
		if (rt_test_expect_true(run, count == 3 && selected >= 0, dd_string_cstr("three symbols, one of them current")))
			rt_test_expect_equal_string(run, dd_string_cstr("two"), rt_quick_text(rows[selected].label),
			                            dd_string_cstr("the caret's function"));
		(void)rt_quick_query(RT_PREFIX_SYMBOL, dd_string_cstr("o"), (dd_string){0}, 2);
		rt_quick_answer_info(&query, &selected, &message);
		rt_test_expect_true(run, selected <= 0, dd_string_cstr("typed text goes back to the best match"));
	}
	rt_quick_free();
	cparse_jobs_stop(&cj);
	if (doc != NULL) rt_doc_free(rt_docs_remove(&app->docs, doc));
	app->docs = saved_docs;
}

static void should_list_the_symbols_on_the_one_being_read_case(dd_test* t)
{
	rt_test_case(t, should_list_the_symbols_on_the_one_being_read);
}

static const dd_test_case cparse_cases[] = {
	{"should_list_the_symbols_on_the_one_being_read", should_list_the_symbols_on_the_one_being_read_case},
	{"should_index_namespaces_and_types", should_index_namespaces_and_types_case},
	{"should_index_a_nested_namespace_name", should_index_a_nested_namespace_name_case},
	{"should_index_functions_and_methods", should_index_functions_and_methods_case},
	{"should_index_an_out_of_line_definition", should_index_an_out_of_line_definition_case},
	{"should_index_a_constructor_with_an_initialiser_list", should_index_a_constructor_with_an_initialiser_list_case},
	{"should_skip_constructor_braced_initializers_and_body", should_skip_constructor_braced_initializers_and_body_case},
	{"should_index_declarations_not_initializer_references", should_index_declarations_not_initializer_references_case},
	{"should_skip_single_extern_linkage_function_bodies", should_skip_single_extern_linkage_function_bodies_case},
	{"should_index_functions_and_variables_with_c_tag_types", should_index_functions_and_variables_with_c_tag_types_case},
	{"should_keep_template_arguments_out_of_declaration_names", should_keep_template_arguments_out_of_declaration_names_case},
	{"should_index_operators", should_index_operators_case},
	{"should_skip_function_bodies", should_skip_function_bodies_case},
	{"should_index_enumerators", should_index_enumerators_case},
	{"should_index_aliases_and_concepts", should_index_aliases_and_concepts_case},
	{"should_index_a_template_without_its_parameters", should_index_a_template_without_its_parameters_case},
	{"should_index_macros", should_index_macros_case},
	{"should_not_index_a_forward_declaration", should_not_index_a_forward_declaration_case},
	{"should_mark_an_alternative_branch", should_mark_an_alternative_branch_case},
	{"should_report_where_a_symbol_was_declared", should_report_where_a_symbol_was_declared_case},
	{"should_record_where_a_symbol_starts", should_record_where_a_symbol_starts_case},
	{"should_record_alias_concept_and_namespace_name_positions", should_record_alias_concept_and_namespace_name_positions_case},
	{"should_index_real_world_oss_cpp_idioms", should_index_real_world_oss_cpp_idioms_case},
	{"should_refresh_unsaved_and_undone_open_documents", should_refresh_unsaved_and_undone_open_documents_case},
	{"should_discard_stale_overlay_job", should_discard_stale_overlay_job_case},
	{"should_not_settle_symbols_until_the_edit_is_parsed", should_not_settle_symbols_until_the_edit_is_parsed_case},
};

const dd_test_suite rt_cparse_suite = {"cparse", cparse_cases, sizeof cparse_cases / sizeof cparse_cases[0]};
