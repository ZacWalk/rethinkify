// tests_cpp.cpp — Unit tests for the C++ tooling: lexer, declaration index, references and the Explore model

#include "pch.h"
#include "code_model.h"
#include "cpp_lex.h"
#include "cpp_index.h"
#include "cpp_refs.h"
#include "cpp_resolve.h"
#include "document.h"
#include "explore_model.h"
#include "git_history.h"
#include "reverse_index.h"
#include "test.h"
#include "libdesktop/platform/test_support.h"

#include <cstdlib>

//
// C++ lexer
//

// One line per token stream, so a failure names the token that went wrong
static std::string lex_dump(const std::string_view src)
{
	std::string out;

	for (const auto& t : cpp::tokenize(src))
	{
		if (!out.empty()) out += ' ';

		switch (t.type)
		{
		case cpp::token_type::identifier: out += t.kw == cpp::keyword::none ? "id:" : "kw:"; break;
		case cpp::token_type::number: out += "num:"; break;
		case cpp::token_type::string: out += "str:"; break;
		case cpp::token_type::character: out += "chr:"; break;
		case cpp::token_type::comment: out += "com:"; break;
		default: out += "p:"; break;
		}

		for (const auto c : t.text)
		{
			if (c == '\n') out += "\\n";
			else out += c;
		}
	}

	return out;
}

static void should_lex_basic_tokens()
{
	should::is_equal("kw:int id:x p:= num:1 p:+ num:2 p:; com:// done", lex_dump("int x = 1 + 2; // done"));
}

static void should_lex_identifier_bytes()
{
	// Bytes at or above 0x80 belong to the identifier, as everywhere else in the editor
	should::is_equal("id:_a id:$b id:caf\xC3\xA9 id:x9", lex_dump("_a $b caf\xC3\xA9 x9"));
}

static void should_lex_keywords()
{
	should::is_equal_true(cpp::keyword_of("class") == cpp::keyword::class_, "class");
	should::is_equal_true(cpp::keyword_of("constexpr") == cpp::keyword::constexpr_, "constexpr");
	should::is_equal_true(cpp::keyword_of("reinterpret_cast") == cpp::keyword::other, "an uninteresting keyword");
	should::is_equal(false, cpp::is_keyword("classy"), "not a prefix match");
	should::is_equal(false, cpp::is_keyword("clas"), "not a shortened match");
	should::is_equal(false, cpp::is_keyword("override"), "contextual words are identifiers");
}

static void should_lex_numbers()
{
	should::is_equal("num:1'000'000 num:0x1p+3 num:1.5e-7f num:.5 num:0b1010 num:12ull",
	                 lex_dump("1'000'000 0x1p+3 1.5e-7f .5 0b1010 12ull"));
}

static void should_lex_digit_separator_not_character()
{
	should::is_equal("id:x p:= chr:'a' p:; id:y p:= num:1'000 p:;", lex_dump("x = 'a'; y = 1'000;"));
}

static void should_lex_literal_prefixes()
{
	should::is_equal(R"lex(str:u8"a" chr:L'x' str:u"b" str:R"(q)" str:LR"(r)")lex",
	                 lex_dump(R"lex(u8"a" L'x' u"b" R"(q)" LR"(r)")lex"));
}

static void should_lex_raw_strings()
{
	// The closing sequence is the delimiter, so a bare quote or paren inside is content
	should::is_equal(R"lex(str:R"(has " quote)" p:;)lex", lex_dump(R"lex(R"(has " quote)";)lex"));
	should::is_equal(R"lex(str:R"x(a)b)x" p:;)lex", lex_dump(R"lex(R"x(a)b)x";)lex"));
}

static void should_lex_spliced_line_comment()
{
	const auto tokens = cpp::tokenize("// first \\\nstill comment\nint x;");

	should::is_equal(size_t{4}, tokens.size(), "the second line is swallowed by the comment");
	should::is_equal_true(tokens[0].type == cpp::token_type::comment, "one comment");
	should::is_equal_true(tokens[1].is(cpp::keyword::other), "reached the declaration");
	should::is_equal(2, static_cast<int>(tokens[1].line), "and counted both lines");
}

static void should_lex_block_comment_line_numbers()
{
	const auto tokens = cpp::tokenize("/* a\nb\nc */ int x;");

	should::is_equal(size_t{4}, tokens.size());
	should::is_equal(0, static_cast<int>(tokens[0].line), "the comment starts on the first line");
	should::is_equal(2, static_cast<int>(tokens[1].line), "and the code after it is on the third");
}

static void should_lex_directive_continuation()
{
	const auto tokens = cpp::tokenize("#define A(x) \\\n    x + 1\nint y;");

	auto in_directive = 0;
	for (const auto& t : tokens)
		if (t.in_directive) ++in_directive;

	should::is_equal(9, in_directive, "the whole macro, across the continuation");
	should::is_equal_true(tokens.front().is_punct("#"), "starting at the hash");
	should::is_equal_true(tokens[in_directive].is(cpp::keyword::other), "int is outside the directive");
	should::is_equal(2, static_cast<int>(tokens[in_directive].line), "on the line after the continuation");
}

static void should_lex_hash_only_starts_a_directive_at_line_start()
{
	const auto tokens = cpp::tokenize("a # b");

	should::is_equal(size_t{3}, tokens.size());
	should::is_equal_true(tokens[1].is_punct("#"), "still punctuation");
	should::is_equal(false, tokens[1].in_directive, "but not a directive");
	should::is_equal(false, tokens[2].in_directive, "nor what follows it");
}

static void should_lex_unterminated_string()
{
	const auto tokens = cpp::tokenize("\"abc\nint x;");

	should::is_equal(size_t{4}, tokens.size(), "the newline ends the string");
	should::is_equal("\"abc", tokens[0].text);
	should::is_equal(1, static_cast<int>(tokens[1].line), "and the code after it is scanned normally");
}

static void should_lex_spliced_string()
{
	const auto tokens = cpp::tokenize("\"ab\\\ncd\";");

	should::is_equal(size_t{2}, tokens.size(), "one string across two lines");
	should::is_equal_true(tokens[0].type == cpp::token_type::string, "a string");
	should::is_equal(1, static_cast<int>(tokens[1].line), "the semicolon is on the second line");
}

static void should_lex_windows_spliced_strings()
{
	const auto tokens = cpp::tokenize("\"ab\\\r\ncd\";\r\nint value;");

	should::is_equal(size_t{5}, tokens.size(), "CRLF does not expose string contents as code");
	should::is_equal("\"ab\\\r\ncd\"", tokens[0].text);
	should::is_equal(1, static_cast<int>(tokens[1].line));
	should::is_equal(3, static_cast<int>(tokens[1].column));
	should::is_equal(2, static_cast<int>(tokens[2].line));
}

static void should_lex_directives_after_comments()
{
	const auto tokens = cpp::tokenize("/* prefix */ #define VALUE 1\nint value;");
	should::is_equal(size_t{8}, tokens.size());
	should::is_equal_true(tokens[1].first_on_line, "comments are whitespace before a directive");
	should::is_equal_true(tokens[1].in_directive, "the hash starts a directive");
	should::is_equal(false, tokens[5].in_directive, "the following declaration is not a directive");

	const auto multiline = cpp::tokenize("#define VALUE /* end\n */ int value;");
	should::is_equal_true(multiline[4].in_directive, "the entire block comment is replaced by whitespace");
	should::is_equal(false, multiline[4].first_on_line, "the directive still precedes int");
	should::is_equal(1, static_cast<int>(multiline[4].line), "physical lines are still counted");
	should::is_equal(4, static_cast<int>(multiline[4].column));

	const auto continued = cpp::tokenize("#define VALUE /* same\\\r\n line */ 1\nint value;");
	should::is_equal_true(continued[4].in_directive, "a spliced newline does not end the directive");
	should::is_equal(false, continued[5].in_directive);

	const auto ordinary = cpp::tokenize("value /* prefix */ # other");
	should::is_equal(false, ordinary[2].in_directive, "a comment does not erase earlier code on the line");

	const auto after_multiline = cpp::tokenize("value /* end\n */ #define BAD 1");
	should::is_equal(false, after_multiline[2].in_directive, "comment-internal newlines do not start a logical line");
	should::is_equal(false, after_multiline[2].first_on_line);
	should::is_equal(1, static_cast<int>(after_multiline[2].line));
	should::is_equal(4, static_cast<int>(after_multiline[2].column));
}

static void should_lex_longest_punctuator()
{
	// '>>' is split so template arguments balance; '<<' is not, so a shift stays whole
	should::is_equal("id:a p:<=> id:b p:->* id:c p:>>= id:d p:> p:> id:e p:<< id:f p::: id:g p:...",
	                 lex_dump("a<=>b->*c>>=d>>e<<f::g..."));
}

static void should_lex_first_on_line()
{
	const auto tokens = cpp::tokenize("a b\nc");

	should::is_equal_true(tokens[0].first_on_line, "a");
	should::is_equal(false, tokens[1].first_on_line, "b");
	should::is_equal_true(tokens[2].first_on_line, "c");
}

static void should_lex_skip_byte_order_mark()
{
	should::is_equal("kw:int id:x p:;", lex_dump("\xEF\xBB\xBFint x;"));
}

static void should_lex_byte_columns()
{
	const auto tokens = cpp::tokenize("int x;\n  long yy;");

	should::is_equal(0, static_cast<int>(tokens[0].column), "int");
	should::is_equal(4, static_cast<int>(tokens[1].column), "x");
	should::is_equal(2, static_cast<int>(tokens[3].column), "long, on the next line");
	should::is_equal(7, static_cast<int>(tokens[4].column), "yy");

	// A token that spans lines has to leave the column right for what follows it
	const auto after = cpp::tokenize("/* a\nb */ int z;");
	should::is_equal(1, static_cast<int>(after[1].line));
	should::is_equal(5, static_cast<int>(after[1].column), "past the end of the comment");
}

static void should_highlight_cpp_source_and_header_suffixes()
{
	for (const auto suffix :
	     {"c", "cpp", "cxx", "cc", "h", "hh", "hpp", "hxx", "inl", "ixx", "CXX", "HPP", "INL", "IXX"})
	{
		const auto highlight = select_highlighter(doc_type::text, platform::current_directory().combine_file(
																	  std::format("sample.{}", suffix)));
		text_block blocks[16]{};
		auto count = 0;
		highlight(0, "int value;", blocks, count);
		should::is_equal_true(std::ranges::any_of(std::span(blocks, count), [](const text_block& block)
		{ return block.pos == 0 && block.style == style::code_keyword; }),
		                      suffix);
	}
}

//
// Declaration parser and symbol table
//

static std::string index_dump(const std::string_view source)
{
	cpp::index idx;
	const auto file = idx.add_file("test.cpp");
	idx.update_file(file, source);

	std::vector<cpp::symbol> all = idx.in_file(file);
	std::string out;

	for (const auto& s : all)
	{
		if (!out.empty()) out += ' ';

		out += std::format("{}:{}", cpp::to_string(s.kind), idx.qualified_name(s));
	}

	return out;
}

static void should_index_namespaces_and_types()
{
	should::is_equal("namespace:a class:a::b struct:a::b::c variable:a::b::c::x",
	                 index_dump("namespace a { class b { struct c { int x; }; }; }"));
	should::is_equal("struct:item function:item::run variable:final",
	                 index_dump("struct item final : base { void run(); }; struct item final;"));
}

static void should_index_a_nested_namespace_name()
{
	should::is_equal("namespace:a::b function:a::b::f", index_dump("namespace a::b { void f() {} }"));
}

static void should_index_functions_and_methods()
{
	should::is_equal("class:widget function:widget::draw function:widget::~widget function:widget::hidden",
	                 index_dump("class widget { public: void draw(int n); ~widget(); private: int hidden(); };"));
}

static void should_index_an_out_of_line_definition()
{
	should::is_equal("function:app_state::open_path",
	                 index_dump("void app_state::open_path(const path& p, int line) { body(); }"));
}

static void should_index_a_constructor_with_an_initialiser_list()
{
	// The initialiser list's parentheses must not be mistaken for the parameter list
	should::is_equal("function:widget::widget", index_dump("widget::widget(int n) : _a(n), _b(0) { setup(); }"));
}

static void should_skip_constructor_braced_initializers_and_body()
{
	should::is_equal("class:widget function:widget::widget function:widget::after",
	                 index_dump("class widget { widget() : first{make()}, second(0), third{{1, 2}} "
	                            "{ hidden(); } void after(); };"));
	should::is_equal("function:widget::widget function:after",
	                 index_dump("widget::widget() : widget{make()} { hidden(); } void after();"));
}

static void should_index_declarations_not_initializer_references()
{
	should::is_equal("variable:count variable:copied variable:folded variable:text variable:callback variable:values",
	                 index_dump("int count = source;\nauto copied = other::make();\n"
	                            "auto folded = first < last ? yes : no;\nconst char* text = \"hello\";\n"
	                            "auto callback = [] { hidden(); };\nstd::vector<int> values{make(), 2};\n"));
}

static void should_skip_single_extern_linkage_function_bodies()
{
	should::is_equal("function:entry function:second function:third",
	                 index_dump("extern \"C\" int entry() { hidden(); }\n"
	                            "extern \"C\" { void second() { also_hidden(); } void third(); }\n"));
}

static void should_index_functions_and_variables_with_c_tag_types()
{
	should::is_equal("function:create variable:shared function:evaluate function:select function:trailing",
	                 index_dump("struct item* create(void) { hidden(); }\n"
	                            "struct item* shared = acquire();\n"
	                            "enum status evaluate(void) { also_hidden(); }\n"
	                            "union value* select(void);\n"
	                            "auto trailing() -> struct item { return {}; }\n"));
}

static void should_keep_template_arguments_out_of_declaration_names()
{
	should::is_equal("variable:table function:queue::take",
	                 index_dump("std::map<key, std::vector<value>> table;\n"
	                            "template<class T> std::vector<T> queue<T>::take() { hidden(); }\n"));
}

static void should_index_operators()
{
	should::is_equal("class:v function:v::operator== function:v::operator() function:v::operator[]",
	                 index_dump("class v { bool operator==(const v& o) const; int operator()(int i); "
	                            "int operator[](int i); };"));
}

static void should_skip_function_bodies()
{
	// Locals, lambdas and nested blocks inside a body declare nothing the index wants
	should::is_equal("function:f", index_dump("void f() { int local = 1; struct inner { int y; }; auto g = [](int a) "
	                                          "{ return a; }; if (local) { int deeper = 2; } }"));
}

static void should_index_enumerators()
{
	should::is_equal("enum:colour enumerator:colour::red enumerator:colour::green enumerator:colour::blue",
	                 index_dump("enum class colour : int { red, green = 4, blue };"));
	should::is_equal("enum:colour enumerator:colour::red enumerator:colour::blue",
	                 index_dump("enum struct colour { red = other::red, blue = other::blue };"));
}

static void should_index_aliases_and_concepts()
{
	should::is_equal("alias:byte_span alias:ulong concept:small",
	                 index_dump("using byte_span = std::span<const char>;\n"
	                            "typedef unsigned long ulong;\n"
	                            "using namespace std;\n"
	                            "using std::swap;\n"
	                            "template <typename T> concept small = sizeof(T) < 8;\n"));
}

static void should_index_a_template_without_its_parameters()
{
	should::is_equal("struct:pair function:pair::get",
	                 index_dump("template <typename T, int N> struct pair { T get() const { return {}; } };"));
}

static void should_index_macros()
{
	should::is_equal("macro:MAX_SIZE macro:CHECK function:f",
	                 index_dump("#define MAX_SIZE 10\n#define CHECK(x) \\\n  ((x) != 0)\nvoid f() {}\n"));
	should::is_equal("macro:CHECK function:f", index_dump("/* prefix */ #define CHECK(x) hidden(x)\nvoid f() {}\n"));
	should::is_equal("macro:VALUE function:f", index_dump("#define VALUE /* end\n */ int value;\nvoid f() {}\n"));
}

static void should_not_index_a_forward_declaration()
{
	should::is_equal("class:real", index_dump("class fwd;\nstruct also_fwd;\nclass real { };"));
}

static void should_mark_an_alternative_branch()
{
	cpp::index idx;
	const auto file = idx.add_file("a.h");
	idx.update_file(file, "#ifdef WIN32\nvoid f() {}\n#else\nvoid g() {}\n#endif\nvoid h() {}\n");

	const auto found = idx.in_file(file);
	should::is_equal(size_t{3}, found.size());
	should::is_equal(0, found[0].flags & cpp::symbol_flag::alternative_branch, "the first branch is plain");
	should::is_equal_true((found[1].flags & cpp::symbol_flag::alternative_branch) != 0, "the #else branch is marked");
	should::is_equal(0, found[2].flags & cpp::symbol_flag::alternative_branch, "and #endif clears it");
}

static void should_report_where_a_symbol_was_declared()
{
	cpp::index idx;
	const auto file = idx.add_file("a.cpp");
	idx.update_file(file, "namespace pf\n{\n\tvoid run_ui(int t) {}\n}\n");

	const auto found = idx.find("run_ui");
	should::is_equal(size_t{1}, found.size());
	should::is_equal("pf", idx.scope_of(found[0]));
	should::is_equal(2, static_cast<int>(found[0].line), "on the third line");
	should::is_equal_true(idx.find("missing").empty(), "and an unknown name finds nothing");
}

static void should_record_where_a_symbol_starts()
{
	cpp::index idx;
	const auto file = idx.add_file("a.h");
	idx.update_file(file, "namespace pf\n{\n\tvoid run_ui(int t);\n}\n");

	const auto found = idx.find("run_ui");
	should::is_equal(size_t{1}, found.size());
	should::is_equal(2, static_cast<int>(found[0].line));
	should::is_equal(6, static_cast<int>(found[0].column), "columns are byte offsets, so a tab counts once");
}

static void should_record_alias_concept_and_namespace_name_positions()
{
	cpp::index idx;
	const auto file = idx.add_file("a.h");
	const std::string_view source = "using value = other::type;\n"
									"template<class T> concept valid = requirement<T>;\n"
									"namespace nested::inner { }\n";
	idx.update_file(file, source);

	for (const auto name : {"value", "valid", "nested::inner"})
	{
		const auto found = idx.find(name);
		should::is_equal(size_t{1}, found.size(), name);
		const auto& s = found.at(0);
		const auto start = source.find(name);
		const auto newline = source.rfind('\n', start);
		const auto line_start = newline == std::string_view::npos ? 0 : newline + 1;
		should::is_equal(start, static_cast<size_t>(s.offset), name);
		should::is_equal(start - line_start, static_cast<size_t>(s.column), name);
		should::is_equal(name, source.substr(s.offset, std::string_view(name).size()), "the target selects its name");
	}
}

static void should_replace_a_file_when_it_is_reparsed()
{
	cpp::index idx;
	const auto file = idx.add_file("a.cpp");

	idx.update_file(file, "void first() {}");
	should::is_equal(size_t{1}, idx.find("first").size());

	idx.update_file(file, "void second() {}");
	should::is_equal_true(idx.find("first").empty(), "the old symbols are gone");
	should::is_equal(size_t{1}, idx.find("second").size());
	should::is_equal(size_t{1}, idx.symbol_count(), "and nothing is counted twice");

	idx.remove_file(file);
	should::is_equal(size_t{0}, idx.symbol_count());
	should::is_equal(size_t{0}, idx.file_count());
}

static void should_keep_symbols_from_two_files_apart()
{
	cpp::index idx;
	const auto a = idx.add_file("a.cpp");
	const auto b = idx.add_file("b.cpp");

	idx.update_file(a, "void shared() {}");
	idx.update_file(b, "void shared() {}");

	const auto found = idx.find("shared");
	should::is_equal(size_t{2}, found.size(), "an overload set, not one symbol");
	should::is_equal_true(found[0].file != found[1].file, "from different files");

	idx.remove_file(a);
	should::is_equal(size_t{1}, idx.find("shared").size(), "and removing one leaves the other");
}

// The acceptance test: read the real sources and check known symbols resolve. Skipped
// rather than failed when the sources are not beside the executable, so an installed
// copy still passes its own suite.
static void should_index_this_repository()
{
	auto root = platform::current_directory();

	if (!platform::exists(root.combine("src").combine_file("cpp_lex.h"))) return;

	cpp::index idx;
	std::vector<std::pair<core::file_path, std::string>> sources;
	auto bytes = size_t{0};

	for (const auto& entry : platform::iterate_file_items(root.combine("src"), false).files)
	{
		const core::file_path path{entry.folder, entry.name};
		const auto extension = path.extension();

		if (core::icmp(extension, ".h") != 0 && core::icmp(extension, ".cpp") != 0) continue;

		std::ifstream stream(platform::to_stream_path(path), std::ios::binary);
		std::string source((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());

		if (!source.empty())
		{
			bytes += source.size();
			sources.emplace_back(path, std::move(source));
		}
	}

	for (const auto& [path, source] : sources) idx.update_file(idx.add_file(path.str()), source);

	should::is_equal_true(sources.size() > 20, std::format("indexed {} files", sources.size()));
	should::is_equal_true(idx.symbol_count() > 1000, std::format("found {} symbols", idx.symbol_count()));
	should::is_equal_true(bytes > 100 * 1024, std::format("over {} bytes of real source", bytes));

	// Each of these is a shape the parser has to get right, not just a name
	const std::pair<std::string_view, std::string_view> expected[] = {
		{"app_state", ""},                     // a class
		{"open_path_and_select", "app_state"}, // an out-of-line member definition
		{"tokenize", "cpp"},                   // a free function in a namespace
		{"keyword_of", "cpp"},
		{"analyse_file", "review"},
		{"batch_process", "trends"},       // a class inside a namespace
		{"read", "trends::batch_process"}, // a method declared in a class body
		{"symbol", "cpp"},                 // a struct
		{"parse_declarations", "cpp"},
		{"status_runner", "git"},
	};

	for (const auto& [name, scope] : expected)
	{
		const auto found = idx.find(name);
		should::is_equal_true(!found.empty(), std::format("'{}' is in the index", name));

		const auto matched = std::ranges::any_of(found, [&](const cpp::symbol& s) { return idx.scope_of(s) == scope; });

		should::is_equal_true(matched, std::format("'{}' is declared in '{}'", name, scope));
	}
}

// What is written before a name says which declarations it can mean
static void should_read_the_qualifier_before_a_name()
{
	auto member = false;
	const auto qualifier = [&](const std::string_view line, const std::string_view name)
	{
		return cpp::qualifier_before(line, line.rfind(name), member);
	};

	should::is_equal("std", qualifier("std::string s;", "string"), "one namespace");
	should::is_equal(false, member, "a qualified name is no member");
	should::is_equal("ui::style", qualifier("x = ui::style::colors;", "colors"), "nested scopes");
	should::is_equal("std::vector", qualifier("std::vector<int>::iterator it;", "iterator"),
	                 "a template's arguments are skipped");
	should::is_equal("::std", qualifier("::std::move(x);", "move"), "a leading :: is the global scope");
	should::is_equal("", qualifier("auto n = v.size();", "size"), "a member has no qualifier");
	should::is_equal(true, member, "but is a member after .");
	(void)qualifier("p->next", "next");
	should::is_equal(true, member, "and after ->");
	should::is_equal("", qualifier("plain(x);", "plain"), "nothing before");
	should::is_equal(false, member, "is no member");

	should::is_equal_true(cpp::scope_matches("json::value", "value"), "a scope ending with the qualifier");
	should::is_equal_true(cpp::scope_matches("json::value", "json::value"), "or the qualifier itself");
	should::is_equal(false, cpp::scope_matches("json::value", "std"), "but not another scope");
	should::is_equal(false, cpp::scope_matches("myvalue", "value"), "nor a name merely ending the same");
	should::is_equal(false, cpp::scope_matches("app::std", "::std"), "a leading :: matches only the global scope's");
	should::is_equal_true(cpp::scope_matches("std", "::std"), "which it does");
}

static void should_record_declaration_ranges_enclosing_scopes_and_includes()
{
	const char* src = "#include \"widget.h\"\n"
					  "#include <vector>\n"
					  "namespace demo {\n"
					  "struct Engine {\n"
					  "\tint run(int x) {\n"
					  "\t\tint y = x + 1;\n"
					  "\t\treturn y;\n"
					  "\t}\n"
					  "\tvoid stop() {\n"
					  "\t}\n"
					  "};\n"
					  "}\n";

	cpp::index idx;
	const auto fid = idx.add_file("engine.cpp");
	idx.update_file(fid, src);

	const auto incs = idx.includes_in_file(fid);
	should::is_equal(size_t{2}, incs.size(), "captures both local and angled #includes");
	should::is_equal("widget.h", std::string(idx.include_name(incs[0])), "first include name");
	should::is_equal(false, incs[0].angled, "local include is not angled");
	should::is_equal("vector", std::string(idx.include_name(incs[1])), "second include name");
	should::is_equal(true, incs[1].angled, "system include is angled");

	// Line 6 (0-based) is inside demo -> Engine -> run
	const auto enc = idx.enclosing_symbols(fid, 6);
	should::is_equal(size_t{3}, enc.size(), "enclosing_symbols returns namespace, struct and function");
	should::is_equal("demo", std::string(idx.name_of(enc[0])), "outermost scope is namespace");
	should::is_equal("Engine", std::string(idx.name_of(enc[1])), "middle scope is struct");
	should::is_equal("run", std::string(idx.name_of(enc[2])), "innermost scope is function");

	// Changed line 6 hits Engine and run, not stop
	const std::array<int, 1> changed{6};
	const auto hit = idx.changed_symbols(fid, changed);
	bool saw_run = false, saw_stop = false;
	for (const auto& s : hit)
	{
		if (idx.name_of(s) == "run") saw_run = true;
		if (idx.name_of(s) == "stop") saw_stop = true;
	}
	should::is_equal_true(saw_run, "changed_symbols reports modified function");
	should::is_equal(false, saw_stop, "changed_symbols ignores untouched sibling function");
}

static void should_find_lexical_references_skipping_comments_and_strings()
{
	const char* src = "// compute_value in comment should be ignored\n"
					  "const char* msg = \"compute_value in string\";\n"
					  "int compute_value(int n) {\n"
					  "\treturn n * 2;\n"
					  "}\n"
					  "int caller() {\n"
					  "\treturn compute_value(21);\n"
					  "}\n";

	auto idx = std::make_shared<cpp::index>();
	const core::file_path p{R"(C:\repo\src\calc.cpp)"};
	idx->update_file(idx->add_file(p.str()), src);

	std::vector<cpp::reference_file_input> inputs{{p, src, 0}};
	const auto res = cpp::find_references("compute_value", std::move(inputs), idx);
	should::is_equal(size_t{2}, res.matches.size(), "matches declaration and call, skipping comment and string");
	should::is_equal(2, res.matches[0].line, "first match on declaration line");
	should::is_equal(6, res.matches[1].line, "second match on call line");
	should::is_equal("caller", res.matches[1].enclosing_symbol, "annotates call site with enclosing function");
}

//
// Where a name leads
//

namespace
{
	// A small folder for the resolver: each file indexed, and its text read back as the editor would give it
	struct resolver_folder
	{
		cpp::index idx;
		std::unordered_map<uint32_t, std::string> texts;

		uint32_t add(const std::string_view path, std::string text)
		{
			const auto file = idx.add_file(path);
			idx.update_file(file, text);
			texts[file] = std::move(text);
			return file;
		}

		[[nodiscard]] cpp::resolver resolver()
		{
			return cpp::resolver(idx, [this](const uint32_t file)
			{
				const auto found = texts.find(file);
				return found == texts.end() ? std::string_view{} : std::string_view(found->second);
			});
		}

		// The name offset bytes into where needle first is on a line
		[[nodiscard]] cpp::resolution at(cpp::resolver& r, const uint32_t file, const uint32_t line,
		                                 const std::string_view needle, const size_t offset = 0)
		{
			const auto& text = texts[file];
			size_t start = 0;
			for (uint32_t l = 0; l < line && start != std::string::npos; ++l) start = text.find('\n', start) + 1;
			const auto end = text.find('\n', start);
			const auto found = std::string_view(text).substr(start, end - start).find(needle);
			return r.resolve(file, line, static_cast<uint32_t>(found + offset));
		}

		// Where a resolution leads first: "local 4" for a local's line, else "file:line scope"
		[[nodiscard]] std::string lead(const cpp::resolution& r) const
		{
			if (r.found == cpp::resolution::basis::local) return std::format("local {}", r.local_line);
			if (r.candidates.empty()) return "none";
			const auto& s = r.candidates.front();
			return std::format("{}:{} {}", idx.file_path(s.file), s.line, idx.scope_of(s));
		}
	};
}

// A local or a parameter leads to where its function declares it: blocks hide what they declare once closed, a for's,
// a lambda's and a structured binding's names are theirs, and a global of the same name is not it
static void should_resolve_locals_and_parameters()
{
	resolver_folder folder;
	const auto file = folder.add("locals.cpp", "struct item { int path; };\n"                          // 0
	                                           "int path;\n"                                           // 1
	                                           "int f(int count)\n"                                    // 2
	                                           "{\n"                                                   // 3
	                                           "\tint path = count, hi = 3;\n"                         // 4
	                                           "\t{\n"                                                 // 5
	                                           "\t\tint inner = path;\n"                               // 6
	                                           "\t\tint hidden = inner;\n"                             // 7
	                                           "\t}\n"                                                 // 8
	                                           "\tfor (int i = 0; i < count; ++i) path += i;\n"        // 9
	                                           "\tauto add = [&](int step) { return path + step; };\n" // 10
	                                           "\tconst auto& [first, second] = pair();\n"             // 11
	                                           "\tif (count < 1 && count > hi) return hi;\n"           // 12
	                                           "\treturn path + add(1) + first + hidden;\n"            // 13
	                                           "}\n"                                                   // 14
	                                           "int g() { return path; }\n");                          // 15
	auto r = folder.resolver();
	should::is_equal("local 4", folder.lead(folder.at(r, file, 6, "path")), "a local declared before the block");
	should::is_equal("local 2", folder.lead(folder.at(r, file, 4, "count")), "a parameter");
	should::is_equal("local 9", folder.lead(folder.at(r, file, 9, "+= i", 3)), "what a for declares");
	should::is_equal("local 10", folder.lead(folder.at(r, file, 10, "+ step", 2)), "a lambda's parameter");
	should::is_equal("local 4", folder.lead(folder.at(r, file, 10, "return path", 7)), "captured from the function");
	should::is_equal("local 11", folder.lead(folder.at(r, file, 13, "first")), "a structured binding");
	should::is_equal("local 4", folder.lead(folder.at(r, file, 12, "return hi", 7)),
	                 "a declarator after a comma, not a comparison");
	should::is_equal("none", folder.lead(folder.at(r, file, 13, "hidden")), "a block's local is gone once it closes");
	should::is_equal("locals.cpp:1 ", folder.lead(folder.at(r, file, 15, "path")),
	                 "a global, not a member that shares its name");
	const auto declared = folder.at(r, file, 4, "path");
	should::is_equal_true(declared.found == cpp::resolution::basis::local && declared.at_declaration,
	                      "a local where it is declared");
}

// A member reached through something leads to its class, worked out from what it is reached through: a parameter, a
// pointer, an alias of a smart pointer, auto from a call or std::make_unique, a base, a member's member, a function's
// result, an element of a container; the standard library's members lead nowhere
static void should_resolve_members_through_their_types()
{
	resolver_folder folder;
	folder.add("shapes.h", "#pragma once\n"                                     // 0
	                       "#include <memory>\n"                                // 1
	                       "struct shape { int area() const; int id = 0; };\n"  // 2
	                       "struct circle { int area() const; int id = 0; };\n" // 3
	                       "struct square : public shape { int side = 0; };\n"  // 4
	                       "using shape_ptr = std::shared_ptr<shape>;\n"        // 5
	                       "shape_ptr make_shape();\n"                          // 6
	                       "struct holder { shape_ptr held; circle* ring = nullptr; shape_ptr get_shape() const; };\n");
	const auto file = folder.add("shapes.cpp",
	                             "#include \"shapes.h\"\n"                                         // 0
	                             "int shape::area() const { return id; }\n"                        // 1
	                             "int circle::area() const { return id * 2; }\n"                   // 2
	                             "int use(const shape& s, circle* c, square q, const holder& h)\n" // 3
	                             "{\n"                                                             // 4
	                             "\tshape_ptr p = make_shape();\n"                                 // 5
	                             "\tauto made = make_shape();\n"                                   // 6
	                             "\tauto owned = std::make_unique<circle>();\n"                    // 7
	                             "\tstd::vector<circle> rings;\n"                                  // 8
	                             "\tint total = s.area() + c->area() + p->area();\n"               // 9
	                             "\ttotal += made->area() + owned->area() + q.area();\n"           // 10
	                             "\ttotal += q.id + q.side + h.held->id + h.ring->id + h.get_shape()->area();\n"
	                             "\ttotal += rings[0].area() + static_cast<int>(rings.size());\n" // 12
	                             "\tfor (const auto& r : rings) total += r.area();\n"             // 13
	                             "\treturn total;\n"                                              // 14
	                             "}\n");
	auto r = folder.resolver();
	const auto scope = [&](const uint32_t line, const std::string_view needle, const size_t offset)
	{
		const auto res = folder.at(r, file, line, needle, offset);
		return res.candidates.empty() ? std::string("none") : std::string(folder.idx.scope_of(res.candidates[0]));
	};
	should::is_equal("shape", scope(9, "s.area", 2), "through a reference parameter");
	should::is_equal("circle", scope(9, "c->area", 3), "through a pointer");
	should::is_equal("shape", scope(9, "p->area", 3), "through an alias of a smart pointer");
	should::is_equal("shape", scope(10, "made->area", 6), "through auto given a function's result");
	should::is_equal("circle", scope(10, "owned->area", 7), "through auto given std::make_unique");
	should::is_equal("shape", scope(10, "q.area", 2), "found in a base");
	should::is_equal("shape", scope(11, "q.id", 2), "a base's member variable");
	should::is_equal("square", scope(11, "q.side", 2), "the class's own");
	should::is_equal("shape", scope(11, "held->id", 6), "through a member");
	should::is_equal("circle", scope(11, "ring->id", 6), "through a member pointer");
	should::is_equal("shape", scope(11, "get_shape()->area", 13), "through what a member function returns");
	should::is_equal("circle", scope(12, "].area", 2), "an element of a container");
	should::is_equal("circle", scope(13, "r.area", 2), "what a range-for walks");
	should::is_equal("none", scope(12, "rings.size", 6), "the standard library's member leads nowhere");
	should::is_equal("shape", scope(1, "return id", 7), "a member written alone in a method");
	should::is_equal("circle", scope(2, "return id", 7), "of its own class");
	const auto area = folder.at(r, file, 9, "s.area", 2);
	should::is_equal_true(area.candidates.size() == 2 && (area.candidates[0].flags & cpp::symbol_flag::definition) != 0,
	                      "the definition first, then the declaration");
}

// A type's names are looked up where the type is written, so review::model_ptr is review's model and not explore's; a
// member of a type the folder does not declare leads nowhere rather than to another class's; and a && b(c) in a
// condition declares nothing
static void should_resolve_types_where_they_are_written()
{
	resolver_folder folder;
	folder.add("models.h", "#include <memory>\n"
	                       "namespace review { struct model { int files = 0; }; "
	                       "using model_ptr = std::shared_ptr<const model>; }\n"
	                       "namespace explore { struct model { int files = 0; }; "
	                       "using model_ptr = std::shared_ptr<const model>; }\n"
	                       "struct widget { void layout(); };\n");
	const auto file = folder.add("use.cpp", "#include \"models.h\"\n"
	                                        "struct holder { review::model_ptr _review; };\n"
	                                        "int use(holder& h, ui::element& e, bool ready)\n"
	                                        "{\n"
	                                        "\te.layout();\n"
	                                        "\tif (ready && check(h)) return h._review->files;\n"
	                                        "\treturn 0;\n"
	                                        "}\n");
	auto r = folder.resolver();
	const auto scope = [&](const uint32_t line, const std::string_view needle, const size_t offset)
	{
		const auto res = folder.at(r, file, line, needle, offset);
		return res.candidates.empty() ? std::string("none") : std::string(folder.idx.scope_of(res.candidates[0]));
	};
	should::is_equal("review::model", scope(5, "->files", 2), "an alias's type looked up in the alias's namespace");
	should::is_equal("none", scope(4, "e.layout", 2), "a member of a type outside the folder is nothing in it");
	const auto check = folder.at(r, file, 5, "check");
	should::is_equal_true(check.found != cpp::resolution::basis::local, "a call in a condition is no declaration");

	// auto given what a qualified function returns, in an anonymous namespace
	folder.add("lib/file.h", "namespace platform\n{\n\tclass file\n\t{\n\tpublic:\n"
	                         "\t\t[[nodiscard]] virtual uint64_t size() const = 0;\n"
	                         "\t\tvirtual uint64_t read(uint8_t* buf, uint64_t buf_size) const = 0;\n\t};\n"
	                         "\tusing file_ptr = std::shared_ptr<file>;\n"
	                         "\tfile_ptr open_file(core::file_path path, file_open_mode mode);\n}\n");
	const auto reader = folder
	                        .add("app/read.cpp",
	                             "#include \"lib/file.h\"\nnamespace\n{\n"
	                             "\tstd::string read_text(const core::file_path& path)\n\t{\n"
	                             "\t\tconst auto handle = platform::open_file(path, platform::file_open_mode::read);\n"
	                             "\t\treturn handle->read(nullptr, handle->size());\n\t}\n}\n");
	auto r2 = folder.resolver();
	const auto read = folder.at(r2, reader, 6, "->read", 2);
	should::is_equal("platform::file",
	                 read.candidates.empty() ? std::string("none")
	                                         : std::string(folder.idx.scope_of(read.candidates[0])),
	                 "through auto given a qualified function's result");

	// A base named after a template's parameter is the argument the class derives with; a namespace before :: leads
	// nowhere
	const auto controls = folder.add(
		"lib/control.h", "namespace ui\n{\n\tclass control { public: void invalidate(); };\n"
						 "\ttemplate <class Derived, class Base> class control_with_features : public Base {};\n"
						 "\tclass view : public control_with_features<view, control> "
						 "{ void paint() { invalidate(); } ui::control* parent = nullptr; };\n}\n");
	auto r3 = folder.resolver();
	const auto invalidate = folder.at(r3, controls, 4, "{ invalidate", 2);
	should::is_equal("ui::control",
	                 invalidate.candidates.empty() ? std::string("none")
	                                               : std::string(folder.idx.scope_of(invalidate.candidates[0])),
	                 "a member of the base a template parameter names");
	const auto qualifier = folder.at(r3, controls, 4, "ui::", 0);
	should::is_equal_true(qualifier.found == cpp::resolution::basis::none, "a namespace qualifying a name is no link");

	// A structured binding over a map is its key and its value; a member template's parameter is what the call gives
	const auto items = folder.add("app/items.cpp",
	                              "#include <map>\nstruct entry { int size_hint = 0; };\n"
	                              "struct list_item { template <typename T> std::shared_ptr<T> as() const; };\n"
	                              "void walk(const std::map<int, entry>& entries, const list_item& item)\n{\n"
	                              "\tfor (const auto& [key, value] : entries) (void)value.size_hint;\n"
	                              "\tconst auto row = item.as<entry>();\n\t(void)row->size_hint;\n}\n");
	auto r4 = folder.resolver();
	const auto scope_of = [&](const cpp::resolution& res)
	{
		return res.candidates.empty() ? std::string("none") : std::string(folder.idx.scope_of(res.candidates[0]));
	};
	should::is_equal("entry", scope_of(folder.at(r4, items, 5, "value.size_hint", 6)), "a map's value, bound");
	should::is_equal("entry", scope_of(folder.at(r4, items, 7, "row->size_hint", 5)), "what as<entry>() makes");
}

// What a file sees through its #includes decides which of two same-named types it means; an #include not beside the
// file is found by the end of its path
static void should_resolve_what_the_includes_reach()
{
	resolver_folder folder;
	folder.add("one/gadget.h", "struct gadget { void run(); };\n");
	folder.add("two/gadget.h", "struct gadget { void stop(); };\n");
	const auto one = folder.add("one/use.cpp", "#include \"gadget.h\"\nvoid use(gadget& g) { g.run(); }\n");
	const auto app = folder.add("app/main.cpp", "#include \"two/gadget.h\"\nvoid main_loop(gadget& g) { g.stop(); }\n");
	auto r = folder.resolver();
	should::is_equal("one/gadget.h:0 ", folder.lead(folder.at(r, one, 1, "gadget&")), "the header beside the file");
	should::is_equal("two/gadget.h:0 ", folder.lead(folder.at(r, app, 1, "gadget&")), "the header its path names");
	should::is_equal_true(r.sees(app, folder.idx.find_file("two/gadget.h")) &&
	                          !r.sees(app, folder.idx.find_file("one/gadget.h")),
	                      "and only what it includes");
}

// A name where it is declared leads to its other half: the same overload in the same class, not another class's
static void should_resolve_a_declaration_to_its_other_half()
{
	resolver_folder folder;
	const auto header = folder.add("both.h", "struct first { void run(); void run(int times); };\n"
	                                         "struct second { void run(); };\n");
	const auto source = folder.add("both.cpp", "#include \"both.h\"\n"
	                                           "void first::run() {}\n"
	                                           "void first::run(int times) {}\n"
	                                           "void second::run() {}\n");
	auto r = folder.resolver();
	const auto definition = folder.at(r, source, 1, "run");
	should::is_equal_true(definition.at_declaration, "a definition is a declaration");
	should::is_equal("both.h:0 first", folder.lead(definition), "leads to its own declaration");
	should::is_equal(20, static_cast<int>(definition.candidates.front().column), "the overload taking nothing");
	should::is_equal("both.cpp:2 first", folder.lead(folder.at(r, header, 0, "run(int", 0)),
	                 "and a declaration to its definition");
}

// A name written alone in a method is the class's member before a free function of the same name, and in nested
// namespaces the innermost's; a call is matched to the overload taking as many arguments
static void should_resolve_names_by_scope_and_overload()
{
	resolver_folder folder;
	const auto file = folder.add("calls.cpp", "void draw();\n"
	                                          "struct canvas { void draw(); void paint() { draw(); } };\n"
	                                          "namespace outer { void helper(); namespace inner { void helper(); "
	                                          "void go() { helper(); } } }\n"
	                                          "int pick(int a);\n"
	                                          "int pick(int a, int b);\n"
	                                          "int call() { return pick(1, 2); }\n");
	auto r = folder.resolver();
	should::is_equal("calls.cpp:1 canvas", folder.lead(folder.at(r, file, 1, "{ draw", 2)), "the class's own member");
	should::is_equal("calls.cpp:2 outer::inner", folder.lead(folder.at(r, file, 2, "{ helper", 2)),
	                 "the innermost namespace's");
	should::is_equal("calls.cpp:4 ", folder.lead(folder.at(r, file, 5, "pick")), "the overload taking two");
}

static void should_find_test_counterpart()
{
	const std::vector<core::file_path> files{
		core::file_path{R"(C:\repo\src\parser.cpp)"},
		core::file_path{R"(C:\repo\src\parser.h)"},
		core::file_path{R"(C:\repo\tests\test_parser.cpp)"},
		core::file_path{R"(C:\repo\tests\test_other.cpp)"},
	};
	const auto test_for_impl = cpp::find_test_counterpart(files[0], files);
	should::is_equal_true(test_for_impl.has_value() && *test_for_impl == files[2],
	                      "finds test file for implementation");

	const auto impl_for_test = cpp::find_test_counterpart(files[2], files);
	should::is_equal_true(impl_for_test.has_value() && (*impl_for_test == files[0] || *impl_for_test == files[1]),
	                      "finds implementation file for test");
}

static void should_parse_read_only_git_history_and_bursts()
{
	const auto args = git::log_arguments(core::file_path{R"(C:\repo)"}, 250);
	should::is_equal_true(std::ranges::find(args, "--no-optional-locks") != args.end(), "git log uses read-only flag");
	should::is_equal_true(std::ranges::find(args, "--max-count=250") != args.end(), "git log bounds commit depth");

	const char* sample = "@aaa111222333\t1765324800\tAlice\tAdd explore view\n"
						 "120\t15\tsrc/view_explore.cpp\n"
						 "30\t5\tsrc/app.cpp\n"
						 "\n"
						 "@bbb444555666\t1765238400\tAlice\tAdd sidebar charts\n"
						 "80\t10\tsrc/sidebar_charts.cpp\n"
						 "10\t2\tsrc/app.cpp\n"
						 "\n"
						 "@ccc777888999\t1760000000\tBob\tInitial commit\n"
						 "50\t0\tsrc/app.cpp\n";

	const auto h = git::parse_history(sample, core::file_path{R"(C:\repo)"}, "repo", code::unix_to_day(1765324800));
	should::is_equal(size_t{3}, h.commits.size(), "parses all commits");
	should::is_equal(size_t{3}, h.paths.size(), "interns unique paths");
	const auto* app_churn = h.find_churn("src/app.cpp");
	should::is_equal_true(app_churn != nullptr && app_churn->commits == 3 && app_churn->added == 90,
	                      "aggregates per-file commits and added lines");
	should::is_equal_true(h.days.size() == 3, "groups commits into calendar days");
	should::is_equal_true(!h.bursts.empty(), "detects semantic change bursts");
	should::is_equal(2, static_cast<int>(h.bursts.front().commits), "merges adjacent days into one burst");
}

static void should_build_explore_model_and_cull_large_treemap()
{
	explore::build_request req;
	req.root_path = core::file_path{R"(C:\big)"};
	req.root_name = "big";
	req.today = code::unix_to_day(1765324800);

	// Synthesize 4,000 files across 20 modules to verify large-codebase treemap culling & hotspot ranking.
	req.files.reserve(4000);
	for (int m = 0; m < 20; ++m)
	{
		for (int f = 0; f < 200; ++f)
		{
			const auto rel = std::format("mod{:02d}/file_{:03d}.{}", m, f, (f % 3 == 0) ? "h" : "cpp");
			const auto name = std::format("file_{:03d}.{}", f, (f % 3 == 0) ? "h" : "cpp");
			const auto full = core::file_path{std::format(R"(C:\big\mod{:02d}\{})", m, name)};
			req.files.push_back({full, rel, name, static_cast<uint64_t>(500 + (f * 37) % 20000),
			                     core::date_t::from_days(req.today - static_cast<uint32_t>(f % 30)).to_int64()});
		}
	}

	const auto model = explore::build_model(req);
	should::is_equal(size_t{4000}, model->files.size(), "stores all 4000 files");
	should::is_equal_true(model->hotspots.size() <= 400 && !model->hotspots.empty(),
	                      "caps hotspot scatter plot at 400");
	should::is_equal_true(!model->days.empty(), "populates mtime timeline fallback");

	const auto tiles = explore::layout_treemap(*model, 0, {0, 0, 640, 480}, 18, 4);
	should::is_equal_true(!tiles.empty() && tiles.size() < 2000,
	                      "detail culling keeps rendered treemap tile count bounded for huge codebases");
}

static void should_index_real_world_oss_cpp_idioms()
{
	const char* src = "class JXL_EXPORT [[nodiscard]] Decoder final : public Base {\n"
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
					  "}\n";

	cpp::index idx;
	const auto fid = idx.add_file("oss.cpp");
	idx.update_file(fid, src);

	auto has = [&](const std::string_view name, const cpp::symbol_kind kind, const std::string_view scope = {})
	{
		for (const auto& s : idx.find(name))
			if (s.kind == kind && (scope.empty() || idx.scope_of(s) == scope)) return true;
		return false;
	};

	should::is_equal_true(has("Decoder", cpp::symbol_kind::class_type),
	                      "indexes class after export macro and attribute");
	should::is_equal_true(has("decode", cpp::symbol_kind::function, "Decoder"), "indexes method inside exported class");
	should::is_equal_true(has("CacheNode", cpp::symbol_kind::struct_type),
	                      "indexes struct after __declspec and alignas");
	should::is_equal_true(has("Inner", cpp::symbol_kind::struct_type, "Outer"),
	                      "indexes out-of-line Outer::Inner struct");
	should::is_equal_true(has("nested_fn", cpp::symbol_kind::function, "Outer::Inner"),
	                      "indexes method in Outer::Inner");
	should::is_equal_true(has("AVSize", cpp::symbol_kind::type_alias), "indexes anonymous typedef struct name");
	should::is_equal_true(has("AVPacket", cpp::symbol_kind::struct_type), "indexes named typedef struct");
	should::is_equal(size_t{1}, idx.find("AVPacket").size(), "does not duplicate named typedef struct");
	should::is_equal_true(has("simd_kernel", cpp::symbol_kind::function, "hwy"),
	                      "indexes namespace after un-semicoloned macro call");
	should::is_equal_true(has("check_concept", cpp::symbol_kind::function),
	                      "indexes C++20 function with requires-expression");
}

static void should_build_and_query_reverse_index()
{
	const char* file0 = "// secret_comment_only\n"
						"int alpha_helper(int x) {\n"
						"\treturn body_only_callee(x) + 1;\n"
						"}\n";
	const char* file1 = "const char* s = \"body_only_callee\";\n"
						"void beta_worker() {\n"
						"\talpha_helper(42);\n"
						"}\n";

	cpp::name_table names;
	std::vector<idx::reverse_index::file_tokens> per_file;
	idx::file_token_collector col;

	const std::array<std::string_view, 2> texts{file0, file1};
	for (uint32_t fid = 0; fid < 2; ++fid)
	{
		col.reset();
		(void)cpp::parse_declarations(texts[fid], fid, names, nullptr, &col);
		col.extract_trigrams(texts[fid]);
		col.finish_file();
		per_file.push_back({fid, std::vector<uint64_t>(col.idents().begin(), col.idents().end()),
		                    std::vector<uint32_t>(col.trigrams().begin(), col.trigrams().end())});
	}

	const std::vector<core::file_path> paths{core::file_path{R"(C:\repo\a.cpp)"}, core::file_path{R"(C:\repo\b.cpp)"}};
	const auto rev = idx::reverse_index::build(paths, std::move(per_file));

	const auto h_alpha = rev->files_with_ident("alpha_helper");
	should::is_equal(size_t{2}, h_alpha.size(), "alpha_helper appears in both files (decl + body call)");

	const auto h_body = rev->files_with_ident("body_only_callee");
	should::is_equal(size_t{1}, h_body.size(),
	                 "body_only_callee indexed from function body, skipped in string literal");
	should::is_equal(0, static_cast<int>(h_body[0]), "body_only_callee maps to file 0 only");

	const auto h_comment = rev->files_with_ident("secret_comment_only");
	should::is_equal(size_t{0}, h_comment.size(), "comment-only identifier is not indexed");

	const auto tri_beta = rev->candidate_files_for_substring("BETA_WORK");
	should::is_equal_true(tri_beta.has_value() && tri_beta->size() == 1 && (*tri_beta)[0] == 1u,
	                      "case-folded trigram lookup narrows substring to exact file");

	const auto tri_none = rev->candidate_files_for_substring("zz_nonexistent_token_99");
	should::is_equal_true(tri_none.has_value() && tri_none->empty(), "absent trigram returns empty candidate set");

	const auto tri_short = rev->candidate_files_for_substring("ab");
	should::is_equal(false, tri_short.has_value(), "queries under 3 chars fall back cleanly");
}

static void should_index_rust_csharp_typescript_and_python()
{
	// Rust: nested block comments, raw strings, lifetimes, traits, impl blocks, mod/use
	const char* rs_src = "/* outer /* nested */ comment fn fake_fn() {} */\n"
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

	cpp::index idx;
	const auto rs_f = idx.add_file(R"(C:\repo\src\worker.rs)");
	idx.update_file(rs_f, rs_src);
	should::is_equal(static_cast<int>(code::source_lang::rust), static_cast<int>(idx.file_language(rs_f)),
	                 "detects Rust language");
	should::is_equal(size_t{0}, idx.find("fake_fn").size(), "skips Rust nested block comments");
	should::is_equal(size_t{0}, idx.find("not_a_func").size(), "skips Rust raw string literals");
	should::is_equal_true(!idx.find("Runner").empty() && idx.find("Runner")[0].kind == cpp::symbol_kind::trait_type,
	                      "indexes Rust trait");
	should::is_equal_true(!idx.find("Worker").empty() && idx.find("Worker")[0].kind == cpp::symbol_kind::struct_type,
	                      "indexes Rust struct");
	bool found_impl_start = false;
	for (const auto& s : idx.find("start"))
		if (idx.scope_of(s) == "Worker" && s.end_line > s.line) found_impl_start = true;
	should::is_equal_true(found_impl_start, "indexes Rust impl method scoped to Worker with end_line");
	should::is_equal_true(idx.includes_in_file(rs_f).size() >= 2, "captures Rust mod and use imports");

	// C#: file-scoped namespace, verbatim/raw strings, class, record, interface, property, method
	const char* cs_src = "using System.Collections.Generic;\n"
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

	const auto cs_f = idx.add_file(R"(C:\repo\src\BlobStore.cs)");
	idx.update_file(cs_f, cs_src);
	should::is_equal(size_t{0}, idx.find("FakeClass").size(), "skips C# verbatim string");
	should::is_equal_true(!idx.find("IStore").empty() && idx.find("IStore")[0].kind == cpp::symbol_kind::interface_type,
	                      "indexes C# interface");
	should::is_equal_true(!idx.find("BlobStore").empty() && idx.scope_of(idx.find("BlobStore")[0]) == "Acme.Storage",
	                      "scopes C# class under file-scoped namespace");
	bool found_read_all = false;
	for (const auto& s : idx.find("ReadAll"))
		if (idx.scope_of(s) == "Acme.Storage.BlobStore" && s.end_line > s.line) found_read_all = true;
	should::is_equal_true(found_read_all, "indexes C# method with enclosing scope and end_line");
	should::is_equal_true(!idx.find("StorageItem").empty(), "indexes C# positional record");
	should::is_equal_true(!idx.includes_in_file(cs_f).empty(), "captures C# using directive");

	// TypeScript & Python
	const char* ts_src = "import { Engine } from './engine';\n"
						 "export interface PanelProps { title: string; }\n"
						 "export class PanelView {\n"
						 "\trender() {\n"
						 "\t\treturn `class FakeTs {}`;\n"
						 "\t}\n"
						 "}\n";
	const auto ts_f = idx.add_file(R"(C:\repo\web\panel.ts)");
	idx.update_file(ts_f, ts_src);
	should::is_equal(size_t{0}, idx.find("FakeTs").size(), "skips TS template string");
	should::is_equal_true(!idx.find("PanelProps").empty() && !idx.find("PanelView").empty(),
	                      "indexes TS interface and class");
	should::is_equal_true(!idx.includes_in_file(ts_f).empty(), "captures TS import");

	const char* py_src = "from core import utils\n"
						 "class Pipeline:\n"
						 "    def run(self, x):\n"
						 "        return x + 1\n"
						 "def helper():\n"
						 "    return 0\n";
	const auto py_f = idx.add_file(R"(C:\repo\scripts\pipe.py)");
	idx.update_file(py_f, py_src);
	should::is_equal_true(!idx.find("Pipeline").empty() && !idx.find("helper").empty(),
	                      "indexes Python class and function");
	const auto py_enc = idx.enclosing_symbols(py_f, 3);
	should::is_equal_true(py_enc.size() == 2 && idx.name_of(py_enc[0]) == "Pipeline" && idx.name_of(py_enc[1]) == "run",
	                      "tracks Python indentation enclosing scopes");
}

static void should_prioritize_code_and_polyglot_graphs_in_explore()
{
	platform::test::temp_files tmp;
	const auto root = tmp.folder();
	const auto cargo_path = root.combine_file("Cargo.toml");
	const auto csproj_path = root.combine_file("Core.csproj");
	const auto rs_mod = root.combine("src").combine("client").combine_file("mod.rs");
	const auto rs_main = root.combine("src").combine_file("main.rs");
	const auto cs_ns = root.combine("cs").combine_file("Cache.cs");
	const auto cs_use = root.combine("cs").combine_file("App.cs");
	const auto big_json = root.combine("data").combine_file("heap_dump.json");

	const auto write = [](const core::file_path& p, const std::string_view text)
	{
		std::filesystem::create_directories(platform::to_stream_path(p).parent_path());
		if (const auto f = platform::open_file(p, platform::file_open_mode::create))
			(void)f->write(reinterpret_cast<const uint8_t*>(text.data()), static_cast<uint32_t>(text.size()));
	};
	write(cargo_path, "[package]\nname = \"demo_crate\"\n[dependencies]\n");
	write(csproj_path, "<Project Sdk=\"Microsoft.NET.Sdk\"></Project>\n");
	write(rs_mod, "pub struct Client {}\n");
	write(rs_main, "use crate::client::Client;\nfn main() {}\n");
	write(cs_ns, "namespace Acme.Cache;\npublic class CacheStore {}\n");
	write(cs_use, "using Acme.Cache;\npublic class Runner {}\n");

	auto cpp_idx = std::make_shared<cpp::index>();
	const std::array<std::pair<core::file_path, std::string_view>, 4> sources = {{
		{rs_mod, "pub struct Client {}\n"},
		{rs_main, "use crate::client::Client;\nfn main() {}\n"},
		{cs_ns, "namespace Acme.Cache;\npublic class CacheStore {}\n"},
		{cs_use, "using Acme.Cache;\npublic class Runner {}\n"},
	}};
	for (const auto& [p, text] : sources)
	{
		const auto fid = cpp_idx->add_file(p.str());
		cpp_idx->update_file(fid, text);
	}

	explore::build_request req;
	req.root_path = core::file_path{root.text()};
	req.root_name = "demo";
	req.cpp_index = cpp_idx;
	req.files = {
		{cargo_path, "Cargo.toml", "Cargo.toml", 48, 0},
		{csproj_path, "Core.csproj", "Core.csproj", 48, 0},
		{rs_mod, "src/client/mod.rs", "mod.rs", 25000, 0},
		{rs_main, "src/main.rs", "main.rs", 25000, 0},
		{cs_ns, "cs/Cache.cs", "Cache.cs", 25000, 0},
		{cs_use, "cs/App.cs", "App.cs", 25000, 0},
		{big_json, "data/heap_dump.json", "heap_dump.json", 50000000, 0}, // 50 MB JSON dump
	};
	explore::build_request::repo_snap r;
	r.path = core::file_path{root.text()};
	r.name = "demo";
	cmake::target_info cm_target;
	cm_target.name = "demo_cpp";
	cm_target.type = "EXECUTABLE";
	r.targets.push_back(std::move(cm_target));
	req.repos.push_back(std::move(r));

	const auto m = explore::build_model(req);
	should::is_equal_true(m->predominantly_polyglot, "detects predominantly polyglot workspace");

	// 1. 50 MB JSON data file is capped at 16 KB in the treemap so code dominates!
	uint64_t json_weight = 0;
	uint64_t rs_weight = 0;
	for (const auto& n : m->tree)
	{
		if (n.name == "heap_dump.json") json_weight = n.weight;
		if (n.name == "main.rs") rs_weight = n.weight;
	}
	should::is_equal_true(json_weight <= 16384 && rs_weight > json_weight,
	                      "caps large non-code data blobs so source code dominates the treemap");
	for (const auto& hp : m->hotspots)
		should::is_equal_true(code::is_code_category(m->files[hp.file_id].cat),
		                      "hotspots exclude non-code data fixtures");

	// 2. Mixed targets graph keeps CMake + Cargo + .csproj together!
	bool has_cmake = false, has_cargo = false, has_csproj = false;
	for (const auto& tn : m->targets_graph.nodes)
	{
		if (tn.label == "demo_cpp") has_cmake = true;
		if (tn.label == "demo_crate") has_cargo = true;
		if (tn.label == "Core") has_csproj = true;
	}
	should::is_equal_true(has_cmake && has_cargo && has_csproj,
	                      "mixed workspace Targets graph includes CMake, Cargo, and .csproj together");

	// 3. Rust mod.rs parent-module & C# namespace using both resolve real import edges!
	should::is_equal_true(m->total_include_edges >= 2,
	                      "resolves Rust crate::client::Client -> client/mod.rs and C# using Acme.Cache -> Cache.cs");
}

static void should_measure_complexity_cycles_dsm_temporal_coupling_and_change_briefing()
{
	// 1. Cognitive Complexity & Max Nesting across C++, Rust, C#, Python
	cpp::index idx;
	const char* cpp_src = "int flat(int x) {\n"
						  "  if (x < 0) return -1;\n"
						  "  else if (x == 0) return 0;\n"
						  "  else if (x == 1) return 1;\n"
						  "  return x;\n"
						  "}\n"
						  "int nested(int a, int b, int c, int d) {\n"
						  "  if (a) {\n"
						  "    for (int i = 0; i < b; ++i) {\n"
						  "      if (c && d || a) {\n"
						  "        while (d > 0) { --d; }\n"
						  "      }\n"
						  "    }\n"
						  "  }\n"
						  "  return a;\n"
						  "}\n";
	const auto cf = idx.add_file(R"(C:\repo\cx.cpp)");
	idx.update_file(cf, cpp_src);
	const auto flat_s = idx.find("flat");
	const auto nest_s = idx.find("nested");
	should::is_equal_true(flat_s.size() == 1 && flat_s[0].complexity == 3 && flat_s[0].max_nesting == 1,
	                      "flat else-if chain has low cognitive complexity (3) and nesting 1");
	should::is_equal_true(nest_s.size() == 1 && nest_s[0].complexity > flat_s[0].complexity + 6 &&
	                          nest_s[0].max_nesting >= 4,
	                      "deeply nested loops/conditions produce high cognitive complexity and nesting >= 4");

	const char* rs_src = "fn check(v: &[i32]) -> i32 {\n"
						 "  for x in v {\n"
						 "    if *x > 0 {\n"
						 "      match *x { 1 => return 1, _ => {} }\n"
						 "    }\n"
						 "  }\n"
						 "  0\n"
						 "}\n";
	const auto rf = idx.add_file(R"(C:\repo\lib.rs)");
	idx.update_file(rf, rs_src);
	const auto rs_fn = idx.find("check");
	should::is_equal_true(rs_fn.size() == 1 && rs_fn[0].complexity >= 6 && rs_fn[0].max_nesting >= 3,
	                      "measures Rust cognitive complexity and nesting");

	const char* py_src = "def decide(xs):\n"
						 "    for x in xs:\n"
						 "        if x > 0:\n"
						 "            while x > 1:\n"
						 "                x -= 1\n"
						 "    return 0\n";
	const auto pf = idx.add_file(R"(C:\repo\script.py)");
	idx.update_file(pf, py_src);
	const auto py_fn = idx.find("decide");
	should::is_equal_true(py_fn.size() == 1 && py_fn[0].complexity >= 6 && py_fn[0].max_nesting >= 3,
	                      "measures Python indentation-based cognitive complexity and nesting");

	// 2. Temporal / Change Coupling mined from git history
	const std::string fake_log = "@aaa1\t1700000100\tdev\tfeat: step 1\n10\t2\tsrc/core.h\n20\t5\tsrc/core_tests.cpp\n"
								 "@aaa2\t1700000200\tdev\tfeat: step 2\n8\t1\tsrc/core.h\n12\t3\tsrc/core_tests.cpp\n"
								 "@aaa3\t1700000300\tdev\tfeat: step 3\n5\t2\tsrc/core.h\n9\t1\tsrc/core_tests.cpp\n"
								 "@aaa4\t1700000400\tdev\tfeat: step 4\n4\t0\tsrc/other.cpp\n";
	const auto hist = git::parse_history(fake_log, core::file_path{R"(C:\repo)"}, "repo");
	should::is_equal_true(!hist.temporal_couples.empty() && hist.temporal_couples[0].shared_commits == 3 &&
	                          hist.temporal_couples[0].strength >= 0.99f,
	                      "mines temporal co-change pairs with strength from git history");

	// 3. Tarjan SCC Cycles, Lakos NCCD, DSM, Duplicate Blocks & Change Briefing (blast radius + missing test)
	platform::test::temp_files tmp;
	const auto root = tmp.folder();
	const auto a_h = root.combine("src").combine_file("a.h");
	const auto b_h = root.combine("src").combine_file("b.h");
	const auto c_cpp = root.combine("src").combine_file("c.cpp");
	const auto a_test = root.combine("src").combine_file("a_tests.cpp");
	const auto write = [](const core::file_path& p, const std::string_view text)
	{
		std::filesystem::create_directories(platform::to_stream_path(p).parent_path());
		if (const auto f = platform::open_file(p, platform::file_open_mode::create))
			(void)f->write(reinterpret_cast<const uint8_t*>(text.data()), static_cast<uint32_t>(text.size()));
	};
	const std::string a_src = "#include \"b.h\"\n"
							  "int dup_work(int x) {\n"
							  "  int value_alpha = x * 10 + 1;\n"
							  "  int value_beta  = value_alpha + 2;\n"
							  "  int value_gamma = value_beta * 3;\n"
							  "  int value_delta = value_gamma - 4;\n"
							  "  int value_alpha = x * 10 + 1;\n"
							  "  int value_beta  = value_alpha + 2;\n"
							  "  int value_gamma = value_beta * 3;\n"
							  "  int value_delta = value_gamma - 4;\n"
							  "  return value_delta;\n"
							  "}\n";
	const std::string b_src = "#include \"a.h\"\nstruct B { int v; };\n";
	const std::string c_src = "#include \"a.h\"\nint main() { return dup_work(1); }\n";
	const std::string t_src = "#include \"a.h\"\nvoid test_a() {}\n";
	write(a_h, a_src);
	write(b_h, b_src);
	write(c_cpp, c_src);
	write(a_test, t_src);

	auto cidx = std::make_shared<cpp::index>();
	for (const auto& [p, txt] : std::array<std::pair<core::file_path, std::string_view>, 4>{{
			 {a_h, a_src}, {b_h, b_src}, {c_cpp, c_src}, {a_test, t_src}}})
	{
		const auto fid = cidx->add_file(p.str());
		cidx->update_file(fid, txt);
	}

	explore::build_request req;
	req.root_path = core::file_path{root.text()};
	req.root_name = "cyc";
	req.cpp_index = cidx;
	req.files = {
		{a_h, "src/a.h", "a.h", a_src.size(), 0},
		{b_h, "src/b.h", "b.h", b_src.size(), 0},
		{c_cpp, "src/c.cpp", "c.cpp", c_src.size(), 0},
		{a_test, "src/a_tests.cpp", "a_tests.cpp", t_src.size(), 0},
	};
	explore::build_request::repo_snap r;
	r.path = core::file_path{root.text()};
	r.name = "cyc";
	r.git = true;
	r.status_known = true;
	r.status.files.push_back({.path = "src/a.h", .code = 'M', .added = 12, .removed = 2});
	req.repos.push_back(std::move(r));

	const auto m = explore::build_model(req);
	should::is_equal(size_t{1}, static_cast<size_t>(m->cycle_count), "Tarjan SCC detects a.h <-> b.h cycle");
	should::is_equal_true(m->dsm.nodes.size() >= 3 && m->dsm.cycle_cells >= 1,
	                      "DSM flags cyclic dependency above diagonal");
	should::is_equal(size_t{1}, static_cast<size_t>(m->changes.total_changed_files), "briefing tracks changed a.h");
	should::is_equal_true(m->changes.changed_in_cycles == 1, "briefing flags changed file in cycle");
	should::is_equal_true(m->changes.total_duplicate_blocks >= 1, "briefing detects copy-pasted 4-line block");
	should::is_equal_true(m->changes.blast_radius_files.size() >= 2,
	                      "briefing computes untouched blast-radius dependents (b.h, c.cpp, a_tests.cpp)");
	should::is_equal_true(m->changes.missing_test_count == 1, "briefing flags untouched paired test a_tests.cpp");
	should::is_equal_true(!m->changes.impact_graph.nodes.empty(), "briefing builds causal Change Impact Graph");
	should::is_equal_true(m->cycles.size() == 1 && m->cycles[0].file_ids.size() == 2,
	                      "records exact Tarjan SCC cycle member list");

	// 4. Bare angled C stdlib `#include <locale.h>` must not match `platform/locale.h`, and JS `./` relative imports
	// must resolve cleanly without false cycles!
	const auto dialect_h = root.combine("core").combine_file("dialect.h");
	const auto plat_loc_h = root.combine("platform").combine_file("locale.h");
	const auto js_a = root.combine("web").combine_file("main.js");
	const auto js_b = root.combine("web").combine_file("config.js");
	const auto codec_h = root.combine("lib").combine_file("codec.h");
	const auto codec_detail_h = root.combine("lib").combine("detail").combine_file("codec.h");
	const std::string dialect_src = "#include <locale.h>\nint dialect_fn() { return 1; }\n";
	const std::string plat_loc_src = "#include \"core/dialect.h\"\nint loc_fn() { return 2; }\n";
	const std::string js_a_src = "const cfg = require('./config');\nfunction run() { return cfg; }\n";
	const std::string js_b_src = "function load() { return 1; }\n";
	// A header that includes its definitions at its end, from a part that includes it back to stand alone
	const std::string codec_src = "int decode(int v);\n#include \"lib/detail/codec.h\"\n";
	const std::string codec_detail_src = "#include \"lib/codec.h\"\ninline int decode(int v) { return v; }\n";
	write(dialect_h, dialect_src);
	write(plat_loc_h, plat_loc_src);
	write(js_a, js_a_src);
	write(js_b, js_b_src);
	write(codec_h, codec_src);
	write(codec_detail_h, codec_detail_src);

	auto cidx2 = std::make_shared<cpp::index>();
	for (const auto& [p, txt] :
	     std::array<std::pair<core::file_path, std::string_view>, 6>{{{dialect_h, dialect_src},
	                                                                  {plat_loc_h, plat_loc_src},
	                                                                  {js_a, js_a_src},
	                                                                  {js_b, js_b_src},
	                                                                  {codec_h, codec_src},
	                                                                  {codec_detail_h, codec_detail_src}}})
	{
		const auto fid = cidx2->add_file(p.str());
		cidx2->update_file(fid, txt);
	}
	explore::build_request req2;
	req2.root_path = core::file_path{root.text()};
	req2.root_name = "clean";
	req2.cpp_index = cidx2;
	req2.files = {
		{dialect_h, "core/dialect.h", "dialect.h", dialect_src.size(), 0},
		{plat_loc_h, "platform/locale.h", "locale.h", plat_loc_src.size(), 0},
		{js_a, "web/main.js", "main.js", js_a_src.size(), 0},
		{js_b, "web/config.js", "config.js", js_b_src.size(), 0},
		{codec_h, "lib/codec.h", "codec.h", codec_src.size(), 0},
		{codec_detail_h, "lib/detail/codec.h", "codec.h", codec_detail_src.size(), 0},
	};
	const auto m2 = explore::build_model(req2);
	should::is_equal(
		size_t{0}, static_cast<size_t>(m2->cycle_count),
		"neither bare angled <locale.h> with platform/locale.h nor a header and its detail part is a cycle");
	should::is_equal_true(m2->total_include_edges >= 2,
	                      "resolves platform/locale.h -> core/dialect.h AND JS require('./config') -> web/config.js");

	// 5. A Rust module names a file of its own crate: never its namesake in another crate, or another repository
	const auto app_cargo = root.combine("one").combine("app").combine_file("Cargo.toml");
	const auto app_client = root.combine("one").combine("app").combine("src").combine_file("client.rs");
	const auto app_logging = root.combine("one").combine("app").combine("src").combine_file("logging.rs");
	const auto util_cargo = root.combine("one").combine("util").combine_file("Cargo.toml");
	const auto util_logging = root.combine("one").combine("util").combine("src").combine_file("logging.rs");
	const auto two_logging = root.combine("two").combine("src").combine_file("logging.rs");
	const std::string cargo_src = "[package]\nname = \"crate\"\n";
	const std::string client_src = "use crate::logging;\npub fn connect() {}\n";
	const std::string logging_src = "pub fn log() {}\n";
	const std::string namesake_src = "use crate::client;\npub fn log() {}\n";
	write(app_cargo, cargo_src);
	write(util_cargo, cargo_src);
	write(app_client, client_src);
	write(app_logging, logging_src);
	write(util_logging, namesake_src);
	write(two_logging, namesake_src);
	auto cidx3 = std::make_shared<cpp::index>();
	for (const auto& [p, txt] :
	     std::array<std::pair<core::file_path, std::string_view>, 4>{{{app_client, client_src},
	                                                                  {app_logging, logging_src},
	                                                                  {util_logging, namesake_src},
	                                                                  {two_logging, namesake_src}}})
	{
		const auto fid = cidx3->add_file(p.str());
		cidx3->update_file(fid, txt);
	}
	explore::build_request req3;
	req3.root_path = core::file_path{root.text()};
	req3.root_name = "rust";
	req3.cpp_index = cidx3;
	req3.files = {
		{app_cargo, "one/app/Cargo.toml", "Cargo.toml", cargo_src.size(), 0},
		{app_client, "one/app/src/client.rs", "client.rs", client_src.size(), 0},
		{app_logging, "one/app/src/logging.rs", "logging.rs", logging_src.size(), 0},
		{util_cargo, "one/util/Cargo.toml", "Cargo.toml", cargo_src.size(), 0},
		{util_logging, "one/util/src/logging.rs", "logging.rs", namesake_src.size(), 0},
		{two_logging, "two/src/logging.rs", "logging.rs", namesake_src.size(), 0},
	};
	for (const auto* name : {"one", "two"})
	{
		explore::build_request::repo_snap repo;
		repo.path = core::file_path{root.combine(name).text()};
		repo.name = name;
		repo.git = true;
		req3.repos.push_back(std::move(repo));
	}
	const auto m3 = explore::build_model(req3);
	should::is_equal(1, static_cast<int>(m3->total_include_edges),
	                 "app's client.rs uses its own logging.rs; util's and two's crate::client name no file of theirs");
}

void register_cpp_tests(tests& suite)
{
	// C++ lexer
	suite.register_test("should read the qualifier before a name", should_read_the_qualifier_before_a_name);
	suite.register_test("should lex basic tokens", should_lex_basic_tokens);
	suite.register_test("should lex identifier bytes", should_lex_identifier_bytes);
	suite.register_test("should lex keywords", should_lex_keywords);
	suite.register_test("should lex numbers", should_lex_numbers);
	suite.register_test("should lex digit separator not character", should_lex_digit_separator_not_character);
	suite.register_test("should lex literal prefixes", should_lex_literal_prefixes);
	suite.register_test("should lex raw strings", should_lex_raw_strings);
	suite.register_test("should lex spliced line comment", should_lex_spliced_line_comment);
	suite.register_test("should lex block comment line numbers", should_lex_block_comment_line_numbers);
	suite.register_test("should lex directive continuation", should_lex_directive_continuation);
	suite.register_test("should lex hash only starts a directive at line start",
	                    should_lex_hash_only_starts_a_directive_at_line_start);
	suite.register_test("should lex unterminated string", should_lex_unterminated_string);
	suite.register_test("should lex spliced string", should_lex_spliced_string);
	suite.register_test("should lex windows spliced strings", should_lex_windows_spliced_strings);
	suite.register_test("should lex directives after comments", should_lex_directives_after_comments);
	suite.register_test("should lex longest punctuator", should_lex_longest_punctuator);
	suite.register_test("should lex first on line", should_lex_first_on_line);
	suite.register_test("should lex skip byte order mark", should_lex_skip_byte_order_mark);
	suite.register_test("should lex byte columns", should_lex_byte_columns);
	suite.register_test("should highlight cpp source and header suffixes",
	                    should_highlight_cpp_source_and_header_suffixes);

	// Declaration parser and symbol table
	suite.register_test("should index namespaces and types", should_index_namespaces_and_types);
	suite.register_test("should index a nested namespace name", should_index_a_nested_namespace_name);
	suite.register_test("should index functions and methods", should_index_functions_and_methods);
	suite.register_test("should index an out of line definition", should_index_an_out_of_line_definition);
	suite.register_test("should index a constructor with an initialiser list",
	                    should_index_a_constructor_with_an_initialiser_list);
	suite.register_test("should skip constructor braced initializers and body",
	                    should_skip_constructor_braced_initializers_and_body);
	suite.register_test("should index declarations not initializer references",
	                    should_index_declarations_not_initializer_references);
	suite.register_test("should skip single extern linkage function bodies",
	                    should_skip_single_extern_linkage_function_bodies);
	suite.register_test("should index functions and variables with c tag types",
	                    should_index_functions_and_variables_with_c_tag_types);
	suite.register_test("should keep template arguments out of declaration names",
	                    should_keep_template_arguments_out_of_declaration_names);
	suite.register_test("should index operators", should_index_operators);
	suite.register_test("should skip function bodies", should_skip_function_bodies);
	suite.register_test("should index enumerators", should_index_enumerators);
	suite.register_test("should index aliases and concepts", should_index_aliases_and_concepts);
	suite.register_test("should index a template without its parameters",
	                    should_index_a_template_without_its_parameters);
	suite.register_test("should index macros", should_index_macros);
	suite.register_test("should not index a forward declaration", should_not_index_a_forward_declaration);
	suite.register_test("should mark an alternative branch", should_mark_an_alternative_branch);
	suite.register_test("should report where a symbol was declared", should_report_where_a_symbol_was_declared);
	suite.register_test("should record where a symbol starts", should_record_where_a_symbol_starts);
	suite.register_test("should record alias concept and namespace name positions",
	                    should_record_alias_concept_and_namespace_name_positions);
	suite.register_test("should replace a file when it is reparsed", should_replace_a_file_when_it_is_reparsed);
	suite.register_test("should keep symbols from two files apart", should_keep_symbols_from_two_files_apart);
	suite.register_test("should index this repository", should_index_this_repository);
	suite.register_test("should record declaration ranges, enclosing scopes and includes",
	                    should_record_declaration_ranges_enclosing_scopes_and_includes);
	suite.register_test("should find lexical references skipping comments and strings",
	                    should_find_lexical_references_skipping_comments_and_strings);
	suite.register_test("should resolve locals and parameters", should_resolve_locals_and_parameters);
	suite.register_test("should resolve members through their types", should_resolve_members_through_their_types);
	suite.register_test("should resolve types where they are written", should_resolve_types_where_they_are_written);
	suite.register_test("should resolve what the includes reach", should_resolve_what_the_includes_reach);
	suite.register_test("should resolve a declaration to its other half",
	                    should_resolve_a_declaration_to_its_other_half);
	suite.register_test("should resolve names by scope and overload", should_resolve_names_by_scope_and_overload);
	suite.register_test("should find test counterpart", should_find_test_counterpart);
	suite.register_test("should parse read-only git history and bursts", should_parse_read_only_git_history_and_bursts);
	suite.register_test("should build explore model and cull large treemap",
	                    should_build_explore_model_and_cull_large_treemap);
	suite.register_test("should index real world oss cpp idioms", should_index_real_world_oss_cpp_idioms);
	suite.register_test("should build and query reverse index", should_build_and_query_reverse_index);
	suite.register_test("should index rust csharp typescript and python",
	                    should_index_rust_csharp_typescript_and_python);
	suite.register_test("should prioritize code and polyglot graphs in explore",
	                    should_prioritize_code_and_polyglot_graphs_in_explore);
	suite.register_test("should measure complexity cycles dsm temporal coupling and change briefing",
	                    should_measure_complexity_cycles_dsm_temporal_coupling_and_change_briefing);
}
