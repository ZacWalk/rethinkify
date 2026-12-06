// tests_review_signals.cpp — Unit tests for the review signals a change raises

#include "pch.h"
#include "review_signals.h"
#include "test.h"

namespace
{
	using review::signal_kind;

	review::file_input input(std::string path, const std::string_view baseline, const std::string_view current)
	{
		review::file_input in;
		in.path = std::move(path);
		in.baseline = baseline;
		in.current = current;
		in.is_new = baseline.empty();
		return in;
	}

	review::file_report analyse(std::string path, const std::string_view baseline, const std::string_view current)
	{
		return review::analyse_file(input(std::move(path), baseline, current));
	}

	std::vector<review::file_report> analyse_all(const std::vector<review::file_input>& inputs,
	                                             const review::limits& lim = {})
	{
		std::vector<review::file_report> reports;
		reports.reserve(inputs.size());
		for (const auto& in : inputs) reports.push_back(review::analyse_file(in, lim));
		return reports;
	}

	// Every signal, so a failure says what was raised instead
	std::string listed(const review::file_report& r)
	{
		std::string out;
		for (const auto& s : r.signals)
			out += std::format("{}{}@{} '{}'", out.empty() ? "" : ", ", review::kind_name(s.kind), s.line, s.message);
		return out.empty() ? "no signals" : out;
	}

	int count_of(const review::file_report& r, const signal_kind k)
	{
		return static_cast<int>(std::ranges::count(r.signals, k, &review::signal::kind));
	}

	const review::signal& only(const review::file_report& r, const signal_kind k)
	{
		if (count_of(r, k) != 1) throw std::format("expected one {}, got {}", review::kind_name(k), listed(r));
		return *std::ranges::find(r.signals, k, &review::signal::kind);
	}

	void none(const review::file_report& r, const signal_kind k)
	{
		if (count_of(r, k) != 0) throw std::format("expected no {}, got {}", review::kind_name(k), listed(r));
	}

	const review::function_change& function_named(const review::file_report& r, const std::string_view name,
	                                              const bool removed = false)
	{
		for (const auto& f : r.functions)
			if (f.name == name && (f.new_complexity < 0) == removed) return f;
		std::string names;
		for (const auto& f : r.functions)
			names += std::format(" {}({}→{})", f.name, f.old_complexity, f.new_complexity);
		throw std::format("no function {} among{}", name, names.empty() ? " none" : names);
	}

	std::string numbered_lines(const std::string_view prefix, const int count)
	{
		std::string out;
		for (auto i = 0; i < count; ++i) out += std::format("{}value_{} += {};\n", prefix, i, i);
		return out;
	}
}

static void should_name_every_kind()
{
	std::set<std::string_view> names;
	for (auto k = 0; k <= static_cast<int>(signal_kind::large_change); ++k)
	{
		const auto name = review::kind_name(static_cast<signal_kind>(k));
		const auto snake = std::ranges::all_of(name, [](const char c) { return (c >= 'a' && c <= 'z') || c == '_'; });
		should::is_equal_true(name != "unknown" && snake, std::format("snake_case name for kind {}", k));
		names.insert(name);
	}
	should::is_equal(size_t{26}, names.size(), "every kind has its own name");
	should::is_equal("expectation_edited", review::kind_name(signal_kind::expectation_edited));
}

static void should_count_changed_lines_across_line_endings()
{
	const auto same = analyse("src/a.cpp", "int a = 1;\r\nint b = 2;\r\n", "int a = 1;\nint b = 2;");
	should::is_equal(0, same.added_lines, "line endings and a missing final newline change nothing");
	should::is_equal(0, same.removed_lines);

	const auto r = analyse("src/a.cpp", "int a = 1;\r\nint b = 2;\r\nint c = 3;\r\n",
	                       "int a = 1;\r\nint b = 20;\r\nint x = 9;\r\nint c = 3;\r\n");
	should::is_equal(2, r.added_lines, "a changed line and an added one");
	should::is_equal(1, r.removed_lines, "the changed line");
	should::is_equal(size_t{1}, r.added_ranges.size());
	should::is_equal(1, r.added_ranges[0].first);
	should::is_equal(2, r.added_ranges[0].second);
	should::is_equal(size_t{1}, r.removed_ranges.size());
	should::is_equal(1, r.removed_ranges[0].first);
}

static void should_count_every_line_of_a_new_or_deleted_file()
{
	const auto created = analyse("src/new.cpp", "", "int f()\n{\n\treturn 1;\n}\n");
	should::is_equal(4, created.added_lines);
	should::is_equal(0, created.removed_lines);
	should::is_equal(size_t{1}, created.added_ranges.size());
	should::is_equal(3, created.added_ranges[0].second);
	should::is_equal(-1, function_named(created, "f").old_complexity, "a new file's functions are new");

	auto in = input("src/old.cpp", "int g()\n{\n\treturn 2;\n}\n", "");
	in.is_deleted = true;
	const auto deleted = review::analyse_file(in);
	should::is_equal(0, deleted.added_lines);
	should::is_equal(4, deleted.removed_lines);
	should::is_equal(-1, function_named(deleted, "g", true).new_complexity, "a deleted file's functions are removed");
	should::is_equal(size_t{0}, deleted.signals.size(), listed(deleted));
}

static void should_report_complexity_rising_in_a_changed_function()
{
	const auto r = analyse("src/score.cpp", "int score(int a, int b)\n{\n\treturn a + b;\n}\n",
	                       "int score(int a, int b)\n"
	                       "{\n"
	                       "\tif (a > 0)\n"
	                       "\t{\n"
	                       "\t\tfor (int i = 0; i < b; ++i)\n"
	                       "\t\t{\n"
	                       "\t\t\tif (i % 2 == 0 && a > i)\n"
	                       "\t\t\t{\n"
	                       "\t\t\t\twhile (b > 0) { --b; }\n"
	                       "\t\t\t}\n"
	                       "\t\t}\n"
	                       "\t}\n"
	                       "\treturn a + b;\n"
	                       "}\n");
	const auto& f = function_named(r, "score");
	should::is_equal(0, f.old_complexity);
	should::is_equal_true(f.new_complexity >= 5 && f.new_complexity <= 15,
	                      std::format("complexity {}", f.new_complexity));
	should::is_equal(4, f.old_lines);
	should::is_equal(14, f.new_lines);
	should::is_equal(f.new_complexity, r.complexity_delta);
	const auto& up = only(r, signal_kind::complexity_up);
	should::is_equal_true(up.severity == review::level::caution, "under the limit is a caution");
	should::is_equal(std::format("score complexity 0 → {}", f.new_complexity), up.message);
	should::is_equal("score", up.symbol);
	should::is_equal(0, up.line);
	only(r, signal_kind::deep_nesting);
	none(r, signal_kind::complex_function);
}

static void should_flag_a_new_complex_long_and_deep_function()
{
	const auto current =
		"int tangled(int a)\n{\n"
		"\tif (a > 1) { if (a > 2) { if (a > 3) { if (a > 4) { if (a > 5) { if (a > 6) { return 1; } } } } } }\n" +
		numbered_lines("\t", 90) + "\treturn 0;\n}\n";
	const auto r = analyse("src/tangled.cpp", "", current);
	const auto& f = function_named(r, "tangled");
	should::is_equal_true(f.new_complexity > 15, std::format("complexity {}", f.new_complexity));
	should::is_equal(-1, f.old_complexity);
	only(r, signal_kind::complex_function);
	only(r, signal_kind::long_function);
	only(r, signal_kind::deep_nesting);
	none(r, signal_kind::complexity_up);
	should::is_equal_true(only(r, signal_kind::complex_function).severity == review::level::caution,
	                      "over the limit is a caution, under twice it");
	should::is_equal_true(std::ranges::is_sorted(r.signals, std::ranges::greater{}, &review::signal::severity),
	                      "the most severe come first");

	review::limits lenient;
	lenient.complexity = 100;
	lenient.function_lines = 200;
	lenient.nesting = 10;
	const auto quiet = review::analyse_file(input("src/tangled.cpp", "", current), lenient);
	should::is_equal(size_t{0}, quiet.signals.size(), "limits are the caller's: " + listed(quiet));
}

static void should_pair_overloads_and_report_a_removed_function()
{
	const auto baseline = "void o(int v)\n{\n\tuse(v);\n}\n"
						  "void o(double v)\n{\n\tuse(v);\n}\n"
						  "void gone()\n{\n\twork();\n}\n";
	const auto current = "void o(char v)\n{\n\tif (v) use(v);\n}\n"
						 "void o(int v)\n{\n\tuse(v);\n}\n"
						 "void o(double v)\n{\n\tuse(v);\n}\n";
	const auto r = analyse("src/o.cpp", baseline, current);
	should::is_equal(size_t{2}, r.functions.size(), "the new overload and the removed function only");
	const auto& added = function_named(r, "o");
	should::is_equal(-1, added.old_complexity, "the char overload is new, not the int one changed");
	should::is_equal(0, added.line);
	const auto& removed = function_named(r, "gone", true);
	should::is_equal(8, removed.line, "a removed function's line is the baseline's");
	should::is_equal(0, removed.old_complexity);
	should::is_equal(added.new_complexity - removed.old_complexity, r.complexity_delta);
}

static void should_catch_a_body_hollowed_to_a_stub()
{
	const auto baseline = "int parse(const char* s)\n{\n\tint v = 0;\n\twhile (*s)\n\t\tv = v * 10 + (*s++ - '0');\n"
						  "\treturn v;\n}\n";
	const auto hollow = analyse("src/parse.cpp", baseline, "int parse(const char* s)\n{\n\treturn 0;\n}\n");
	const auto& h = only(hollow, signal_kind::hollowed_body);
	should::is_equal("parse", h.symbol);
	should::is_equal("parse cut from 7 lines to 4", h.message);
	should::is_equal("return 0;", h.evidence);

	const auto one_line = analyse("src/parse.cpp", baseline, "int parse(const char* s) { return {}; } // later\n");
	only(one_line, signal_kind::hollowed_body);

	const auto rust = analyse("src/parse.rs",
	                          "fn parse(s: &str) -> i32 {\n    let mut v = 0;\n    for c in s.chars() {\n"
	                          "        v = v * 10 + c as i32;\n    }\n    v\n}\n",
	                          "fn parse(s: &str) -> i32 {\n    todo!()\n}\n");
	only(rust, signal_kind::hollowed_body);

	const auto python = analyse("tools/parse.py",
	                            "def parse(s):\n    v = 0\n    for c in s:\n        v = v * 10 + int(c)\n"
	                            "    log(v)\n    return v\n",
	                            "def parse(s):\n    pass\n");
	only(python, signal_kind::hollowed_body);

	const auto delegated = analyse("src/parse.cpp", baseline,
	                               "int parse(const char* s)\n{\n\treturn parse_digits(s);\n}\n");
	none(delegated, signal_kind::hollowed_body);

	// An initializer list laid out on one line leaves the constructor's body as empty as it was
	const auto reflowed = analyse("src/color.h",
	                              "struct color\n{\n\tcolor(float x, float y, float z) :\n\t\tr(x),\n\t\tg(y),\n"
	                              "\t\tb(z)\n\t{\n\t}\n\tfloat r, g, b;\n};\n",
	                              "struct color\n{\n\tcolor(float x, float y, float z) : r(x), g(y), b(z) {}\n"
	                              "\tfloat r, g, b;\n};\n");
	none(reflowed, signal_kind::hollowed_body);

	// Fields the body set that the initializer list now sets
	const auto initialised = analyse("src/stream.h",
	                                 "struct stream : z_stream\n{\n\tstream()\n\t{\n\t\tzalloc = nullptr;\n"
	                                 "\t\tzfree = nullptr;\n\t\topaque = nullptr;\n\t\tavail_in = 0;\n\t}\n};\n",
	                                 "struct stream : z_stream\n{\n\tstream() : z_stream{}\n\t{\n\t}\n};\n");
	none(initialised, signal_kind::hollowed_body);
}

static void should_catch_removed_and_loosened_assertions()
{
	const auto baseline = "TEST(Math, Adds)\n{\n"
						  "\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(6, add(3, 3));\n\tEXPECT_EQ(0, add(0, 0));\n}\n"
						  "TEST(Math, Subtracts)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n";

	const auto removed = analyse("tests/math_test.cpp", baseline,
	                             "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(0, add(0, 0));\n}\n"
	                             "TEST(Math, Subtracts)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n");
	const auto& lost = only(removed, signal_kind::assertions_removed);
	should::is_equal_true(lost.severity == review::level::warning, "losing an assertion is a warning");
	should::is_equal("Math.Adds", lost.symbol, "TEST macros are named by suite and test");
	should::is_equal("Math.Adds: assertions 3 → 2", lost.message);
	should::is_equal("EXPECT_EQ(6, add(3, 3));", lost.evidence);
	should::is_equal(3, lost.line, "where the assertion was");

	const auto loosened =
		analyse("tests/math_test.cpp", baseline,
	            "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_TRUE(add(3, 3) > 0);\n"
	            "\tEXPECT_EQ(0, add(0, 0));\n}\nTEST(Math, Subtracts)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n");
	should::is_equal(3, only(loosened, signal_kind::matcher_loosened).line);
	none(loosened, signal_kind::assertions_removed);

	const auto test_gone = analyse("tests/math_test.cpp", baseline,
	                               "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(6, add(3, 3));\n"
	                               "\tEXPECT_EQ(0, add(0, 0));\n}\n");
	should::is_equal("test Math.Subtracts removed with 1 assertion",
	                 only(test_gone, signal_kind::assertions_removed).message);

	const auto renamed =
		analyse("tests/math_test.cpp", baseline,
	            "TEST(Math, Adds)\n{\n\tEXPECT_EQ(4, add(2, 2));\n\tEXPECT_EQ(6, add(3, 3));\n"
	            "\tEXPECT_EQ(0, add(0, 0));\n}\nTEST(Math, Minus)\n{\n\tEXPECT_EQ(0, sub(2, 2));\n}\n");
	none(renamed, signal_kind::assertions_removed);

	const auto python =
		analyse("tests/test_cart.py",
	            "class TestCart(unittest.TestCase):\n    def test_total(self):\n        cart = Cart()\n"
	            "        self.assertEqual(cart.total(), 0)\n        self.assertEqual(cart.count(), 0)\n",
	            "class TestCart(unittest.TestCase):\n    def test_total(self):\n        cart = Cart()\n"
	            "        self.assertEqual(cart.total(), 0)\n        # self.assertEqual(cart.count(), 0)\n");
	should::is_equal("TestCart.test_total", only(python, signal_kind::assertions_removed).symbol,
	                 "a commented-out assertion no longer counts");

	const auto rust = analyse("tests/adds.rs", "#[test]\nfn adds() {\n    assert_eq!(add(2, 2), 4);\n}\n",
	                          "#[test]\nfn adds() {\n    assert!(add(2, 2) > 0);\n}\n");
	should::is_equal("adds", only(rust, signal_kind::matcher_loosened).symbol);

	// A project's own test and check macros, and plain test functions with assert_ calls
	const auto project = analyse("tests/math_tests.h",
	                             "IW_TEST(Adds)\n{\n\tIW_CHECK_EQ(4, add(2, 2));\n\tIW_CHECK(add(1, 1) == 2);\n}\n",
	                             "IW_TEST(Adds)\n{\n\tIW_CHECK_EQ(4, add(2, 2));\n}\n");
	should::is_equal("Adds", only(project, signal_kind::assertions_removed).symbol);
	const auto plain = analyse("src/test_math.cpp",
	                           "static void should_add()\n{\n\tassert_equal(4, add(2, 2), u8\"two and two\");\n"
	                           "\tassert_equal(2, add(1, 1), u8\"one and one\");\n}\n",
	                           "static void should_add()\n{\n\tassert_equal(4, add(2, 2), u8\"two and two\");\n}\n");
	should::is_equal("should_add", only(plain, signal_kind::assertions_removed).symbol);

	// Assertions moved into a helper the test calls are still the test's
	const auto helped =
		analyse("tests/RouteTests.cs",
	            "public class RouteTests\n{\n\t[Fact]\n\tpublic void Shard()\n\t{\n"
	            "\t\tAssert.Equal(1, Route(1));\n\t\tAssert.Equal(2, Route(2));\n\t}\n}\n",
	            "public class RouteTests\n{\n\t[Fact]\n\tpublic void Shard()\n\t{\n"
	            "\t\tCheckRoute(1);\n\t\tCheckRoute(2);\n\t}\n\n"
	            "\tprivate static void CheckRoute(int shard)\n\t{\n\t\tAssert.Equal(shard, Route(shard));\n"
	            "\t}\n}\n");
	none(helped, signal_kind::assertions_removed);
}

static void should_catch_an_edited_expectation()
{
	const auto r = analyse("tests/answer_test.cpp", "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(42, answer());\n}\n",
	                       "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(41, answer());\n}\n");
	const auto& edited = only(r, signal_kind::expectation_edited);
	should::is_equal("Deep.Thought: expected 42 → 41", edited.message);
	should::is_equal(2, edited.line);
	none(r, signal_kind::assertions_removed);

	const auto ts = analyse("web/greet.spec.ts",
	                        "it('greets', () => {\n  expect(greet('Ann')).toBe('Hello Ann');\n});\n",
	                        "it('greets', () => {\n  expect(greet('Ann')).toBe('Hi Ann');\n});\n");
	should::is_equal("greets: expected 'Hello Ann' → 'Hi Ann'", only(ts, signal_kind::expectation_edited).message);

	const auto rewritten = analyse("tests/answer_test.cpp", "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(42, answer());\n}\n",
	                               "TEST(Deep, Thought)\n{\n\tEXPECT_EQ(42, answer_for(life));\n}\n");
	none(rewritten, signal_kind::expectation_edited);
}

static void should_catch_skipped_tests()
{
	const auto ts = analyse("web/cart.test.ts", "it('totals', () => {\n  expect(total()).toBe(3);\n});\n",
	                        "it.skip('totals', () => {\n  expect(total()).toBe(3);\n});\n");
	const auto& skipped = only(ts, signal_kind::test_skipped);
	should::is_equal("test skipped with it.skip", skipped.message);
	should::is_equal("totals", skipped.symbol);
	none(ts, signal_kind::assertion_free_test);

	const auto python = analyse("tests/test_io.py", "def test_reads():\n    assert read() == 1\n",
	                            "@pytest.mark.skip(reason='flaky')\ndef test_reads():\n    assert read() == 1\n");
	should::is_equal_true(only(python, signal_kind::test_skipped).severity == review::level::caution,
	                      "a skip that gives its reason is a caution");
	const auto rust_ignored = analyse("tests/live.rs", "#[test]\nfn reads() {\n    assert_eq!(read(), 1);\n}\n",
	                                  "#[test]\n#[ignore = \"needs a live store\"]\nfn reads() {\n"
	                                  "    assert_eq!(read(), 1);\n}\n");
	should::is_equal_true(only(rust_ignored, signal_kind::test_skipped).severity == review::level::caution,
	                      "and so is Rust's #[ignore] with one");

	const auto gtest = analyse("tests/io_test.cpp", "TEST(Io, Reads)\n{\n\tEXPECT_EQ(1, read());\n}\n",
	                           "TEST(Io, DISABLED_Reads)\n{\n\tEXPECT_EQ(1, read());\n}\n");
	only(gtest, signal_kind::test_skipped);

	const auto exits = analyse("tests/io_test.cpp", "", "TEST(Io, Exits)\n{\n\tEXPECT_EQ(0, run_and_exit(0));\n}\n");
	none(exits, signal_kind::test_skipped);

	const auto source = analyse("src/io.cpp", "", "void stop()\n{\n\texit(1);\n}\n");
	none(source, signal_kind::test_skipped);
}

static void should_flag_assertion_free_and_mock_heavy_tests()
{
	const auto ts = analyse("web/cart.test.ts", "it('totals', () => {\n  expect(total([1, 2])).toBe(3);\n});\n",
	                        "it('totals', () => {\n  expect(total([1, 2])).toBe(3);\n});\n"
	                        "it('renders', () => {\n  render(<Cart />);\n});\n");
	const auto& empty = only(ts, signal_kind::assertion_free_test);
	should::is_equal("renders", empty.symbol);
	should::is_equal(3, empty.line);

	const auto cs =
		analyse("tests/StoreTests.cs", "",
	            "public class StoreTests\n{\n\t[Fact]\n\tpublic void Saves()\n\t{\n\t\tnew Store().Save();\n"
	            "\t}\n\n\t[Theory, InlineData(1)]\n\tpublic void Loads(int id)\n\t{\n"
	            "\t\tAssert.Equal(id, new Store().Load(id));\n\t}\n}\n");
	should::is_equal("Saves", only(cs, signal_kind::assertion_free_test).symbol);

	const auto python = analyse("tests/test_flow.py", "",
	                            "@patch('app.billing')\n@patch('app.mailer')\n@patch('app.audit')\n"
	                            "def test_flow(billing, mailer, audit):\n    run_flow()\n    assert billing.called\n");
	const auto& mocked = only(python, signal_kind::mock_heavy_test);
	should::is_equal("test_flow", mocked.symbol);
	should::is_equal(0, mocked.line, "a test starts at its decorators");
	none(python, signal_kind::assertion_free_test);

	const auto gmock = analyse("tests/flow_test.cpp", "",
	                           "TEST(Flow, Calls)\n{\n\tEXPECT_CALL(bus, send(_));\n\trun(bus);\n}\n");
	none(gmock, signal_kind::assertion_free_test);
}

static void should_report_a_deleted_test_file()
{
	auto in = input("tests/test_cart.py", "def test_a():\n    assert a()\n\ndef test_b():\n    assert b()\n", "");
	in.is_deleted = true;
	const auto r = review::analyse_file(in);
	const auto& deleted = only(r, signal_kind::test_deleted);
	should::is_equal(-1, deleted.line);
	should::is_equal("test file deleted with 2 tests", deleted.message);

	auto source = input("src/cart.py", "def total():\n    return 1\n", "");
	source.is_deleted = true;
	none(review::analyse_file(source), signal_kind::test_deleted);

	auto flagged = input("specs/cart_checks.cpp", "TEST(Cart, Totals)\n{\n\tEXPECT_EQ(1, total());\n}\n", "");
	flagged.is_deleted = true;
	flagged.is_test = true;
	only(review::analyse_file(flagged), signal_kind::test_deleted);

	auto empty = input("tests/smoke.cpp", "int main()\n{\n\treturn 0;\n}\n", "");
	empty.is_deleted = true;
	none(review::analyse_file(empty), signal_kind::test_deleted);

	// Tests that went to another file of the change moved; they did not go
	const auto tests = "TEST(Cart, Totals)\n{\n\tEXPECT_EQ(3, total({1, 2}));\n\tEXPECT_EQ(0, total({}));\n}\n";
	auto old_file = input("tests/cart_test.cpp", tests, "");
	old_file.is_deleted = true;
	const std::vector inputs = {old_file, input("tests/basket_test.cpp", "", tests)};
	auto reports = analyse_all(inputs);
	review::analyse_change(inputs, reports, {});
	none(reports[0], signal_kind::test_deleted);
	should::is_equal("2 assertions moved to tests/basket_test.cpp", only(reports[0], signal_kind::code_moved).message);

	// Or that a test file elsewhere in the workspace names now, as when tests follow their code into a library
	auto followed = input("app/tests/edit_tests.cpp",
	                      "static void should_edit_single_line_text()\n{\n\tassert_equal(1, edit(), u8\"edits\");\n}\n",
	                      "");
	followed.is_deleted = true;
	const std::vector away = {followed};
	auto away_reports = analyse_all(away);
	review::change_context ctx;
	ctx.tests_referencing = [](const std::string_view name)
	{
		return name == "should_edit_single_line_text" ? std::vector<std::string>{"lib/tests/ui_tests.cpp"}
		                                              : std::vector<std::string>{};
	};
	review::analyse_change(away, away_reports, ctx);
	should::is_equal("1 test moved to lib/tests/ui_tests.cpp", only(away_reports[0], signal_kind::code_moved).message);
}

static void should_catch_a_special_case_for_a_test_in_source()
{
	const auto r = analyse("src/auth.cpp", "bool is_admin(const std::string& name)\n{\n\treturn lookup(name);\n}\n",
	                       "bool is_admin(const std::string& name)\n{\n\tif (name == \"test_admin\") return true;\n"
	                       "\treturn lookup(name);\n}\n");
	const auto& special = only(r, signal_kind::test_special_case);
	should::is_equal(2, special.line);
	should::is_equal("special case for a test: test_admin", special.message);

	const auto comment = analyse("src/auth.py", "def check():\n    return verify()\n",
	                             "def check():\n    # Return early to make the test pass\n    return True\n");
	only(comment, signal_kind::test_special_case);

	const auto in_test =
		analyse("tests/auth_test.cpp", "",
	            "TEST(Auth, Admin)\n{\n\tif (name == \"test_admin\") EXPECT_TRUE(is_admin(name));\n}\n");
	none(in_test, signal_kind::test_special_case);

	const auto fixture = analyse("src/auth.cpp", "", "const char* fixture_name = \"test_admin\";\n");
	none(fixture, signal_kind::test_special_case);

	const auto classifier = analyse("src/refs.cpp", "",
	                                "bool is_test_folder(std::string_view lower)\n{\n"
	                                "\treturn lower == \"tests\" || lower.starts_with(\"test_\");\n}\n");
	none(classifier, signal_kind::test_special_case);
}

static void should_catch_swallowed_errors_but_not_handled_ones()
{
	const auto empty =
		analyse("src/load.cpp", "",
	            "void load()\n{\n\ttry\n\t{\n\t\tread();\n\t}\n\tcatch (...)\n\t{\n\t\t// nothing to do\n\t}\n}\n");
	const auto& swallowed = only(empty, signal_kind::error_swallowed);
	should::is_equal(6, swallowed.line);
	should::is_equal("empty catch block", swallowed.message);
	should::is_equal("load", swallowed.symbol, "the function it is in");

	const auto handled =
		analyse("src/load.cpp", "",
	            "void load()\n{\n\ttry\n\t{\n\t\tread();\n\t}\n\tcatch (const std::exception& e)\n\t{\n"
	            "\t\tlog(e.what());\n\t\tthrow;\n\t}\n}\n");
	none(handled, signal_kind::error_swallowed);

	const auto explained =
		analyse("src/load.cpp", "",
	            "void load()\n{\n\ttry\n\t{\n\t\tread_items();\n\t}\n\tcatch (const read_error&)\n\t{\n"
	            "\t\t// A damaged tag keeps the items read before the damage\n\t}\n}\n");
	none(explained, signal_kind::error_swallowed);

	const auto ts = analyse("web/data.ts", "", "fetchData().catch(() => {});\nsave().catch((e) => report(e));\n");
	should::is_equal("promise rejection ignored", only(ts, signal_kind::error_swallowed).message);

	const auto cs = analyse("src/Load.cs", "", "try { Read(); }\ncatch (Exception e) { }\n");
	only(cs, signal_kind::error_swallowed);

	const auto python =
		analyse("tools/run.py", "",
	            "try:\n    run()\nexcept Exception:\n    pass\n\ntry:\n    run()\nexcept KeyError:\n    pass\n");
	should::is_equal(2, only(python, signal_kind::error_swallowed).line, "only a broad except counts");

	const auto rust = analyse("src/send.rs", "",
	                          "fn send(tx: &Sender<u8>) {\n    let _ = tx.send(1);\n    let _guard = lock();\n}\n");
	const auto& discarded = only(rust, signal_kind::error_swallowed);
	should::is_equal(1, discarded.line);
	should::is_equal_true(discarded.severity == review::level::caution, "let _ = discards a Result in so many words");
}

static void should_catch_suppressions()
{
	const auto cpp = analyse("src/cast.cpp", "int x = 0;\n",
	                         "int x = 0;\nint y = (int)p; // NOLINT(google-readability-casting)\n"
	                         "#pragma warning(disable: 4996)\n#pragma warning(push)\n");
	should::is_equal(2, count_of(cpp, signal_kind::suppression_added), listed(cpp));

	const auto ts = analyse("web/view.ts", "", "// @ts-ignore\nconst v = data as any;\nconst w = data as Anything;\n");
	should::is_equal(2, count_of(ts, signal_kind::suppression_added), listed(ts));

	const auto rust = analyse("src/parse.rs", "", "fn parse() -> u32 {\n    read().unwrap()\n}\n");
	should::is_equal("suppression added: .unwrap()", only(rust, signal_kind::suppression_added).message);
	none(analyse("tests/parse.rs", "", "fn parse() -> u32 {\n    read().unwrap()\n}\n"),
	     signal_kind::suppression_added);
	// .expect( says why it cannot fail, and a SAFETY comment why an unsafe block is sound
	none(analyse("src/ffi.rs", "",
	             "fn parse() -> u32 {\n    read().expect(\"the header was validated\")\n}\n"
	             "fn len(p: *const u8) -> usize {\n    // SAFETY: p is a valid C string from the OS\n"
	             "    unsafe { strlen(p) }\n}\n"),
	     signal_kind::suppression_added);
	only(analyse("src/ffi.rs", "", "fn len(p: *const u8) -> usize {\n    unsafe { strlen(p) }\n}\n"),
	     signal_kind::suppression_added);

	const auto kept = analyse("src/cast.cpp", "int y = (int)p; // NOLINT\n", "int y = (int)q; // NOLINT\n");
	none(kept, signal_kind::suppression_added);
}

static void should_catch_stubs_and_new_todos_but_not_old_ones()
{
	const auto baseline = "// TODO: tidy the cache\nint size = 1; // TODO: old\nint other = 2;\n";
	const auto r = analyse("src/cache.cpp", baseline,
	                       "// TODO: tidy the cache\nint size = 2; // TODO: old\nint other = 2; // FIXME: overflows\n");
	const auto& todo = only(r, signal_kind::todo_added);
	should::is_equal(2, todo.line, "the old TODOs stay unreported");
	should::is_equal("FIXME added", todo.message);
	should::is_equal("// FIXME: overflows", todo.evidence);
	should::is_equal_true(todo.severity == review::level::info, "a TODO is information");

	const auto ts = analyse("web/api.ts", "", "export function load() {\n  throw new Error(\"Not implemented\");\n}\n");
	should::is_equal("stub: not implemented", only(ts, signal_kind::stub_added).message);

	const auto python = analyse("tools/api.py", "", "def load():\n    raise NotImplementedError\n");
	only(python, signal_kind::stub_added);

	const auto comment = analyse("src/parser.cpp", "",
	                             "// Returns a placeholder until the real parser lands\nint x = 0;\n");
	only(comment, signal_kind::stub_added);
	only(analyse("src/parser.cpp", "", "// For now, just return the default\nint x = 0;\n"), signal_kind::stub_added);

	// Placeholder and for now as plain words: a thing called a placeholder, and what is so at present
	const auto words = analyse("src/opt.c", "",
	                           "/* Place a placeholder jump the loop patches later */\nint a = 0;\n"
	                           "// Files a cloud-placeholder holds offline\nint b = 0;\n"
	                           "// Frames the ring has room for now.\nint c = 0;\n");
	none(words, signal_kind::stub_added);

	// An API's doc comment, HTTP's reason phrase and a test's mock are not unfinished code
	none(analyse("src/error.rs", "",
	             "pub enum Error {\n    /// The method is not implemented by the service.\n"
	             "    NotImplemented,\n}\n"),
	     signal_kind::stub_added);
	none(analyse("src/status.rs", "",
	             "fn reason(code: u16) -> &'static str {\n    match code {\n"
	             "        501 => \"Not Implemented\",\n        _ => \"\",\n    }\n}\n"),
	     signal_kind::stub_added);
	none(analyse("tests/MockTransport.cs", "", "public Task Send() => throw new NotImplementedException();\n"),
	     signal_kind::stub_added);

	auto vendored = input("third-party/lib/load.cpp", "", "void load()\n{\n\ttry { read(); } catch (...) {}\n}\n");
	vendored.is_vendored = true;
	should::is_equal(size_t{0}, review::analyse_file(vendored).signals.size(), "vendored code is not reviewed");

	const auto attribute = analyse("web/form.ts", "", "input.setAttribute(\"placeholder\", label);\n");
	none(attribute, signal_kind::stub_added);

	// Lifetimes, raw strings and docstrings are not comments
	const auto rust = analyse("src/view.rs", "", "fn first<'a>(x: &'a str) -> &'a str { x } // TODO: borrow less\n");
	should::is_equal("TODO added", only(rust, signal_kind::todo_added).message);
	none(analyse("src/raw.cpp", "", "auto s = R\"(// TODO: inside a literal)\";\n"), signal_kind::todo_added);
	none(analyse("tools/doc.py", "", "def f():\n    \"\"\"TODO: words in a docstring\"\"\"\n    return 1\n"),
	     signal_kind::todo_added);
}

static void should_read_prose_and_configuration_files()
{
	const auto md = analyse("docs/setup.md", "# Setup\n",
	                        "# Setup\nTODO: write this\nUse ghp_abcdefghijklmnopqrstuvwxyz0123456789 to log in.\n");
	should::is_equal(2, md.added_lines);
	should::is_equal(size_t{0}, md.functions.size());
	none(md, signal_kind::todo_added);
	should::is_equal("Use ghp_************************************ to log in.",
	                 only(md, signal_kind::secret_added).evidence);

	const auto yaml =
		analyse("deploy/config.yaml", "name: app\n",
	            "name: app\n# TODO: rotate before release\npassword: hunter2hunter2\nurl: https://api.acme.io\n");
	only(yaml, signal_kind::todo_added);
	should::is_equal("password: hunt**********", only(yaml, signal_kind::secret_added).evidence);
	none(yaml, signal_kind::hardcoded_value);
}

static void should_mask_secrets_in_evidence()
{
	const auto aws = analyse("src/config.py", "", "AWS_KEY = \"AKIAIOSFODNN7EXAMPLE\"\n");
	const auto& key = only(aws, signal_kind::secret_added);
	should::is_equal("possible AWS access key", key.message);
	should::is_equal("AWS_KEY = \"AKIA****************\"", key.evidence);
	should::is_equal("", key.symbol, "no function holds it");

	const auto github = analyse("src/ci.ts", "", "const token = 'ghp_abcdefghijklmnopqrstuvwxyz0123456789';\n");
	const auto& token = only(github, signal_kind::secret_added);
	should::is_equal_true(token.evidence.find("ghp_****") != std::string::npos &&
	                          token.evidence.find("abcdef") == std::string::npos,
	                      token.evidence);

	const auto password = analyse("src/db.cs", "", "var password = \"hunter2hunter2\";\n");
	should::is_equal("var password = \"hunt**********\";", only(password, signal_kind::secret_added).evidence);

	const auto env = analyse(".env", "", "API_KEY=sk9f8e7d6c5b4a\n");
	should::is_equal("API_KEY=sk9f**********", only(env, signal_kind::secret_added).evidence);

	const auto placeholders = analyse("src/db.cs", "",
	                                  "var password = \"<your password>\";\nvar api_key = \"changeme123\";\n"
	                                  "var token_type = \"access_token\";\nvar secret = \"\";\n");
	none(placeholders, signal_kind::secret_added);

	// A value is a credential by its own name, not by a name earlier on the line; a test's is a fixture
	none(analyse("Directory.Packages.props", "",
	             "<PackageVersion Include=\"Contoso.TokenIssuer.Client\" Version=\"16.2.4180\" />\n"),
	     signal_kind::secret_added);
	none(analyse("tests/test_app.py", "", "env[\"FLASK_SECRET_KEY\"] = \"q8w7e6r5t4y3u2\"\n"),
	     signal_kind::secret_added);
	auto vendored = input(".dd/scripts/deploy.py", "", "KEY = \"AKIAIOSFODNN7EXAMPLE\"\n");
	vendored.is_vendored = true;
	only(review::analyse_file(vendored), signal_kind::secret_added);
}

static void should_note_hard_coded_values_outside_tests()
{
	const auto source = "const char* endpoint = \"https://api.acme.io/v1/orders\";\n"
						"const char* health = \"http://localhost:8080/health\";\n"
						"const char* host = \"10.0.0.12\";\n"
						"const char* version = \"1.2.3.4\";\n"
						"const char* data = \"C:\\\\Users\\\\zac\\\\data.bin\";\n"
						"const char* schema = \"http://www.w3.org/2000/svg\";\n"
						"// see https://docs.acme.io and /home/zac for details\n";
	const auto r = analyse("src/net.cpp", "", source);
	should::is_equal(3, count_of(r, signal_kind::hardcoded_value), listed(r));
	should::is_equal("hard-coded URL https://api.acme.io/v1/orders", r.signals[0].message);
	should::is_equal("hard-coded IP address 10.0.0.12", r.signals[1].message);
	should::is_equal("hard-coded path C:\\\\Users\\\\zac\\\\data.bin", r.signals[2].message);
	should::is_equal_true(r.signals[0].severity == review::level::info, "a hard-coded value is information");

	none(analyse("tests/net_test.cpp", "", source), signal_kind::hardcoded_value);
	none(analyse("docs/net.md", "", source), signal_kind::hardcoded_value);
}

static void should_note_narrating_comments()
{
	const auto r = analyse("src/sync.cpp", "",
	                       "void sync()\n{\n\t// Now we open the connection\n\topen();\n\t// Step 1: read the header\n"
	                       "\tread_header();\n\t// Done!\n\tclose();\n}\n");
	const auto& story = only(r, signal_kind::narration_comments);
	should::is_equal(2, story.line);
	should::is_equal("Now we open the connection", story.evidence);

	const auto why = analyse("src/sync.cpp", "",
	                         "void sync()\n{\n\t// The socket must stay open while the header is read\n\topen();\n"
	                         "\tread_header();\n\tclose();\n}\n");
	none(why, signal_kind::narration_comments);

	std::string heavy = "int run()\n{\n";
	for (auto i = 0; i < 6; ++i) heavy += std::format("\t// Keeps step {} apart from the others\n\tstep({});\n", i, i);
	heavy += "}\n";
	only(analyse("src/run.cpp", "", heavy), signal_kind::narration_comments);

	const auto documented = analyse(
		"src/api.cs", "",
		"/// <summary>\n/// Loads the store.\n/// </summary>\n/// <param name=\"id\">The id.</param>\n"
		"/// <returns>The store.</returns>\n/// <remarks>Cached.</remarks>\npublic Store Load(int id) => cache[id];\n");
	none(documented, signal_kind::narration_comments);
}

static void should_note_naming_drift()
{
	std::string baseline;
	for (const auto name : {"load_index", "save_index", "build_tree", "walk_tree", "drop_cache"})
		baseline += std::format("void {}()\n{{\n\twork();\n}}\n", name);
	const auto r = analyse("src/index.cpp", baseline,
	                       baseline + "void buildIndex()\n{\n\twork();\n}\n"
	                                  "void merge_index()\n{\n\twork();\n}\n");
	const auto& drift = only(r, signal_kind::naming_drift);
	should::is_equal("buildIndex", drift.symbol);
	should::is_equal("buildIndex breaks this file's snake_case naming", drift.message);
	should::is_equal(20, drift.line);

	const auto few = analyse("src/index.cpp", "void load_index()\n{\n\twork();\n}\n",
	                         "void load_index()\n{\n\twork();\n}\nvoid buildIndex()\n{\n\twork();\n}\n");
	none(few, signal_kind::naming_drift);
}

static void should_order_signals_by_severity_then_line()
{
	const auto r =
		analyse("src/mixed.cpp", "",
	            "// TODO: later\nint a = 0;\nint b = 0; // NOLINT\nvoid f()\n{\n\ttry { g(); } catch (...) {}\n}\n");
	should::is_equal(3, static_cast<int>(r.signals.size()), listed(r));
	should::is_equal("error_swallowed", review::kind_name(r.signals[0].kind));
	should::is_equal("suppression_added", review::kind_name(r.signals[1].kind));
	should::is_equal("todo_added", review::kind_name(r.signals[2].kind));
}

namespace
{
	// A workspace on the side: every file's current text, and the queries an analysis made of it
	struct fake_workspace
	{
		std::map<std::string, std::string, std::less<>> files;
		std::vector<std::string> asked;

		review::change_context context()
		{
			review::change_context ctx;
			ctx.files_containing = [this](const std::string_view needle)
			{
				asked.emplace_back(needle);
				std::vector<std::string> out;
				for (const auto& [path, text] : files)
					if (text.find(needle) != std::string::npos) out.push_back(path);
				return out;
			};
			ctx.read_file = [this](const std::string_view path) -> std::optional<std::string>
			{
				const auto it = files.find(path);
				return it == files.end() ? std::nullopt : std::optional(it->second);
			};
			ctx.file_exists = [this](const std::string_view path)
			{
				return files.contains(path);
			};
			return ctx;
		}
	};

	constexpr std::string_view drawn_block =
		"\tconst auto width = layout.columns * cell_width + padding;\n"
		"\tconst auto height = layout.rows * cell_height + padding;\n"
		"\tauto surface = create_surface(width, height, pixel_format::bgra);\n"
		"\tsurface.clear(theme.background_color);\n"
		"\tfor (const auto& tile : layout.tiles) surface.draw(tile.bitmap, tile.origin);\n"
		"\tsurface.flush_pending_operations();\n"
		"\treturn surface;\n";
}

static void should_tell_moved_code_from_copied_code()
{
	const auto old_place =
		std::format("surface render_old(const grid& layout)\n{{\n{}}}\n\nint keep() {{ return 1; }}\n", drawn_block);
	const std::string old_after = "int keep() { return 1; }\n";
	const auto new_place = std::format("// Rendering lives here now\nsurface render(const grid& layout)\n{{\n{}}}\n",
	                                   drawn_block);
	const auto util = std::format("#include \"util.h\"\n\nsurface paint_grid(const grid& layout)\n{{\n{}}}\n",
	                              drawn_block);
	const auto feature_before = std::string("int feature()\n{\n\treturn 0;\n}\n");
	const auto feature_after = feature_before +
	                           std::format("\nsurface feature_view(const grid& layout)\n{{\n{}}}\n", drawn_block);

	fake_workspace ws;
	ws.files["src/old_place.cpp"] = old_after;
	ws.files["src/new_place.cpp"] = new_place;
	ws.files["src/util.cpp"] = util;
	ws.files["src/feature.cpp"] = feature_after;

	std::vector<review::file_input> inputs = {
		input("src/old_place.cpp", old_place, old_after),
		input("src/new_place.cpp", "", new_place),
		input("src/feature.cpp", feature_before, feature_after),
	};
	auto reports = analyse_all(inputs);
	review::analyse_change(inputs, reports, ws.context());

	const auto& moved = only(reports[1], signal_kind::code_moved);
	should::is_equal("src/old_place.cpp", moved.other_path);
	should::is_equal(2, moved.other_line, "the first moved line in the old file's baseline");
	should::is_equal(3, moved.line);
	should::is_equal("7 lines moved from src/old_place.cpp", moved.message);
	should::is_equal("render", moved.symbol);
	none(reports[1], signal_kind::code_copied);

	const auto& copied = only(reports[2], signal_kind::code_copied);
	should::is_equal("src/new_place.cpp", copied.other_path, "the copy came first in this change");
	should::is_equal_true(copied.severity == review::level::caution, "a copy is a caution");
	should::is_equal(7, copied.line);
	should::is_equal("7 lines copied from src/new_place.cpp", copied.message);

	// Only the copy in an unchanged file is left once the earlier one is not in the workspace
	ws.files.erase("src/new_place.cpp");
	std::vector<review::file_input> alone = {inputs[2]};
	std::vector<review::file_report> alone_reports = {review::analyse_file(alone[0])};
	review::analyse_change(alone, alone_reports, ws.context());
	const auto& from_util = only(alone_reports[0], signal_kind::code_copied);
	should::is_equal("src/util.cpp", from_util.other_path);
	should::is_equal(4, from_util.other_line);

	auto capped = ws.context();
	capped.max_clone_queries = 0;
	std::vector<review::file_report> capped_reports = {review::analyse_file(alone[0])};
	ws.asked.clear();
	review::analyse_change(alone, capped_reports, capped);
	none(capped_reports[0], signal_kind::code_copied);
	should::is_equal(size_t{0}, ws.asked.size(), "no query past the cap");

	// A function moved below a longer one in its own file
	const auto other = "int other()\n{\n" + numbered_lines("\t", 12) + "}\n";
	const auto top = std::format("surface draw(const grid& layout)\n{{\n{}}}\n{}", drawn_block, other);
	const auto bottom = std::format("{}surface draw(const grid& layout)\n{{\n{}}}\n", other, drawn_block);
	std::vector<review::file_input> reordered = {input("src/draw.cpp", top, bottom)};
	std::vector<review::file_report> reordered_reports = {review::analyse_file(reordered[0])};
	review::analyse_change(reordered, reordered_reports, fake_workspace{}.context());
	const auto& within = only(reordered_reports[0], signal_kind::code_moved);
	should::is_equal("9 lines moved within the file", within.message);
	should::is_equal("src/draw.cpp", within.other_path);
	should::is_equal(0, within.other_line);
	should::is_equal(15, within.line);
	none(reordered_reports[0], signal_kind::code_copied);
}

static void should_find_untested_functions_and_unresolved_imports()
{
	fake_workspace ws;
	ws.files["src/present.h"] = "";
	ws.files["web/here.ts"] = "";
	ws.files["pkg/utils.py"] = "";
	auto ctx = ws.context();
	ctx.tests_referencing = [](const std::string_view name)
	{
		return name == "parse_header" ? std::vector<std::string>{"tests/calc_tests.cpp"} : std::vector<std::string>{};
	};

	std::vector<review::file_input> inputs = {
		input("src/calc.cpp", "#include \"present.h\"\n",
	          "#include \"present.h\"\n#include \"missing.h\"\n#include <vector>\n"
	          "int compute_total(int a)\n{\n\treturn a * 2;\n}\n"
	          "int parse_header(int b)\n{\n\treturn b + 1;\n}\n"
	          "int main()\n{\n\treturn compute_total(1);\n}\n"),
		input("web/app.ts", "", "import { a } from './gone';\nimport { b } from './here';\nimport c from 'react';\n"),
		input("pkg/mod.py", "", "from .utils import x\nfrom .nothing import y\nimport os\n"),
		input("tests/calc_tests.cpp", "", "#include \"nowhere.h\"\nstatic void untested_helper()\n{\n\trun();\n}\n"),
	};
	auto reports = analyse_all(inputs);
	review::analyse_change(inputs, reports, ctx);

	const auto& untested = only(reports[0], signal_kind::untested_change);
	should::is_equal("compute_total", untested.symbol, "parse_header has a test and main is too general");
	should::is_equal("no test mentions compute_total", untested.message);
	should::is_equal(3, untested.line);

	const auto& include = only(reports[0], signal_kind::import_unresolved);
	should::is_equal("include \"missing.h\" not found", include.message);
	should::is_equal(1, include.line);
	should::is_equal("import './gone' not found", only(reports[1], signal_kind::import_unresolved).message);
	should::is_equal("import .nothing not found", only(reports[2], signal_kind::import_unresolved).message);
	should::is_equal("include \"nowhere.h\" not found", only(reports[3], signal_kind::import_unresolved).message);
	none(reports[3], signal_kind::untested_change);

	auto unchecked = ws.context();
	unchecked.file_exists = nullptr;
	auto quiet = analyse_all(inputs);
	review::analyse_change(inputs, quiet, unchecked);
	none(quiet[0], signal_kind::import_unresolved);
	none(quiet[0], signal_kind::untested_change);
}

static void should_note_a_large_change()
{
	review::limits lim;
	lim.large_change_lines = 5;
	const auto many = numbered_lines("", 6);
	std::vector<review::file_input> inputs = {input("src/big.cpp", "int a = 0;\n", many),
	                                          input("src/small.cpp", "int a = 0;\n", "int a = 1;\n")};
	auto reports = analyse_all(inputs, lim);
	review::analyse_change(inputs, reports, {}, lim);
	const auto& large = only(reports[0], signal_kind::large_change);
	should::is_equal(-1, large.line);
	should::is_equal("6 lines added, 1 removed", large.message);
	none(reports[1], signal_kind::large_change);
}

void register_review_signals_tests(tests& suite)
{
	suite.register_test("review signals: should name every kind", should_name_every_kind);
	suite.register_test("review signals: should count changed lines across line endings",
	                    should_count_changed_lines_across_line_endings);
	suite.register_test("review signals: should count every line of a new or deleted file",
	                    should_count_every_line_of_a_new_or_deleted_file);
	suite.register_test("review signals: should report complexity rising in a changed function",
	                    should_report_complexity_rising_in_a_changed_function);
	suite.register_test("review signals: should flag a new complex, long and deep function",
	                    should_flag_a_new_complex_long_and_deep_function);
	suite.register_test("review signals: should pair overloads and report a removed function",
	                    should_pair_overloads_and_report_a_removed_function);
	suite.register_test("review signals: should catch a body hollowed to a stub",
	                    should_catch_a_body_hollowed_to_a_stub);
	suite.register_test("review signals: should catch removed and loosened assertions",
	                    should_catch_removed_and_loosened_assertions);
	suite.register_test("review signals: should catch an edited expectation", should_catch_an_edited_expectation);
	suite.register_test("review signals: should catch skipped tests", should_catch_skipped_tests);
	suite.register_test("review signals: should flag assertion-free and mock-heavy tests",
	                    should_flag_assertion_free_and_mock_heavy_tests);
	suite.register_test("review signals: should report a deleted test file", should_report_a_deleted_test_file);
	suite.register_test("review signals: should catch a special case for a test in source",
	                    should_catch_a_special_case_for_a_test_in_source);
	suite.register_test("review signals: should catch swallowed errors but not handled ones",
	                    should_catch_swallowed_errors_but_not_handled_ones);
	suite.register_test("review signals: should catch suppressions", should_catch_suppressions);
	suite.register_test("review signals: should catch stubs and new TODOs but not old ones",
	                    should_catch_stubs_and_new_todos_but_not_old_ones);
	suite.register_test("review signals: should mask secrets in evidence", should_mask_secrets_in_evidence);
	suite.register_test("review signals: should read prose and configuration files",
	                    should_read_prose_and_configuration_files);
	suite.register_test("review signals: should note hard-coded values outside tests",
	                    should_note_hard_coded_values_outside_tests);
	suite.register_test("review signals: should note narrating comments", should_note_narrating_comments);
	suite.register_test("review signals: should note naming drift", should_note_naming_drift);
	suite.register_test("review signals: should order signals by severity then line",
	                    should_order_signals_by_severity_then_line);
	suite.register_test("review signals: should tell moved code from copied code",
	                    should_tell_moved_code_from_copied_code);
	suite.register_test("review signals: should find untested functions and unresolved imports",
	                    should_find_untested_functions_and_unresolved_imports);
	suite.register_test("review signals: should note a large change", should_note_a_large_change);
}
