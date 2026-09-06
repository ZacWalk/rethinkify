// tests_trends.cpp — Unit tests for code-quality trends: git's cat-file answers, the weekly measures of a synthetic
// history read through a fake object reader, and repositories' trends merged for a workspace. No test starts git.

#include "pch.h"
#include "trends.h"
#include "test.h"

namespace
{
	// Texts by "<rev>:<path>", as cat-file would give them, counting what was asked for
	struct fake_objects
	{
		std::map<std::string, std::string, std::less<>> texts;
		int reads = 0;

		[[nodiscard]] trends::object_reader reader()
		{
			return [this](const std::string_view rev, const std::string_view path) -> std::optional<std::string>
			{
				++reads;
				const auto found = texts.find(std::format("{}:{}", rev, path));
				if (found == texts.end()) return std::nullopt;
				return found->second;
			};
		}
	};
}

// The Monday of the week holding 2025-12-10, in days since 1601, so a test places its commits in known weeks
static uint32_t test_monday()
{
	const auto day = code::unix_to_day(1765324800);
	return day - day % 7;
}

// A commit as git log writes it, at noon on its day, with numstat's "added\tremoved\tpath" for each file
static std::string commit(const std::string_view hash, const uint32_t day,
                          const std::initializer_list<std::string_view> numstat)
{
	const auto unix_epoch = static_cast<int64_t>(code::unix_to_day(86400)) - 1;
	auto text = std::format("@{}\t{}\tdev\tchange\n", hash, (day - unix_epoch) * 86400 + 12 * 3600);
	for (const auto line : numstat)
	{
		text += line;
		text += '\n';
	}
	return text;
}

static git::repo_history test_history(const std::string_view log)
{
	return git::parse_history(log, core::file_path{core::windows_path_semantics ? R"(C:\repo)" : "/repo"}, "repo");
}

// should::is_equal for any of a model's counts, whatever their width
static void should_count(const int64_t expected, const int64_t actual, const std::string_view message)
{
	should::is_equal(std::format("{}", expected), std::format("{}", actual), message);
}

// A function of Cognitive Complexity 17 - three nested ifs around a loop around an if with && then || - and one more
// for each extra if at its top level
static std::string tangle(const int extra_ifs = 0)
{
	std::string text = "int tangle(int a, int b, int c)\n"
					   "{\n"
					   "\tif (a)\n"
					   "\t{\n"
					   "\t\tif (b)\n"
					   "\t\t{\n"
					   "\t\t\tif (c)\n"
					   "\t\t\t{\n"
					   "\t\t\t\twhile (a > b)\n"
					   "\t\t\t\t{\n"
					   "\t\t\t\t\tif (a && b || c)\n"
					   "\t\t\t\t\t{\n"
					   "\t\t\t\t\t\ta--;\n"
					   "\t\t\t\t\t}\n"
					   "\t\t\t\t}\n"
					   "\t\t\t}\n"
					   "\t\t}\n"
					   "\t}\n";
	for (auto i = 0; i < extra_ifs; ++i) text += "\tif (b)\n\t{\n\t\ta++;\n\t}\n";
	text += "\treturn a;\n}\n";
	return text;
}

static void should_parse_cat_file_batch_headers()
{
	const auto blob = trends::parse_batch_header("0123456789abcdef0123456789abcdef01234567 blob 1234");
	should::is_equal_true(blob.has_value(), "a blob's header");
	should::is_equal("0123456789abcdef0123456789abcdef01234567", blob->object, "names the object");
	should::is_equal("blob", blob->type, "and its type");
	should_count(1234, static_cast<int64_t>(blob->size), "and its size");
	should::is_equal(false, blob->missing, "which git has");

	const auto tree = trends::parse_batch_header("89abcdef tree 37");
	should::is_equal_true(tree && tree->type == "tree" && tree->size == 37 && !tree->missing, "a tree's header");

	const auto missing = trends::parse_batch_header("HEAD^:src/no such file.cpp missing");
	should::is_equal_true(missing && missing->missing, "an object git does not have");
	should::is_equal("HEAD^:src/no such file.cpp", missing->object, "names the request, spaces and all");

	const auto ambiguous = trends::parse_batch_header("abc123 ambiguous");
	should::is_equal_true(ambiguous && ambiguous->missing && ambiguous->object == "abc123",
	                      "an ambiguous name is missing too");

	for (const auto* const garbage : {"", "fatal: not a git repository", "abc blob", "abc blob 12x", "abc blob -1",
	                                  "abc thing 12", " blob 12", "abc blob 12 more"})
		should::is_equal_true(!trends::parse_batch_header(garbage), std::format("no header: '{}'", garbage));
}

static void should_read_objects_with_git_read_only()
{
	const auto joined = [](const core::file_path& repo)
	{
		std::string text;
		for (const auto& argument : trends::batch_arguments(repo))
		{
			if (!text.empty()) text += ' ';
			text += argument;
		}
		return text;
	};

	should::is_equal("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false cat-file --batch",
	                 joined(core::file_path{core::windows_path_semantics ? R"(C:\repo)" : "/repo"}),
	                 "takes no lock, starts no monitor and only reads objects");
	if constexpr (!core::windows_path_semantics)
		should::is_equal("--no-optional-locks -c core.fsmonitor=false -c core.quotePath=false -c core.autocrlf=true "
		                 "cat-file --batch",
		                 joined(core::file_path{"/mnt/c/code/apps/dd"}),
		                 "with Git for Windows' line endings under WSL");
}

static void should_measure_complexity_duplication_and_assertions_by_week()
{
	const auto monday = test_monday();
	const auto log = commit("c2", monday + 15,
	                        {"40\t5\tsrc/calc.cpp", "0\t2\ttests/calc_test.cpp", "92\t0\tsrc/long.cpp",
	                         "3\t2\tsrc/huge.cpp", "4\t1\tdocs/notes.md"}) +
	                 commit("c1", monday + 1, {"9\t0\tsrc/calc.cpp", "6\t0\ttests/calc_test.cpp"});

	const std::string calc_v1 = "int grow(int x)\n"
								"{\n"
								"\treturn x;\n"
								"}\n"
								"\n"
								"int doomed(int x)\n"
								"{\n"
								"\treturn x > 0 ? x : -x;\n"
								"}\n";
	std::string twins;
	for (const auto* const name : {"twin_a", "twin_b"})
		twins += std::format("\nint {}(int value)\n{{\n\tint alpha_value = value * 10 + 1;\n\tint beta_value = "
		                     "alpha_value + 2;\n\tint gamma_value = beta_value * 3;\n\tint delta_value = gamma_value - "
		                     "4;\n\treturn delta_value;\n}}\n",
		                     name);
	const auto calc_v2 = std::string("int grow(int x)\n"
	                                 "{\n"
	                                 "\tif (x > 0)\n"
	                                 "\t{\n"
	                                 "\t\tfor (int i = 0; i < x; ++i)\n"
	                                 "\t\t{\n"
	                                 "\t\t\tx += i;\n"
	                                 "\t\t}\n"
	                                 "\t}\n"
	                                 "\treturn x;\n"
	                                 "}\n\n") +
	                     tangle() + twins;
	const std::string test_v1 = "void check_calc()\n"
								"{\n"
								"\tshould::is_equal(1, grow(1));\n"
								"\tshould::is_equal(2, grow(2));\n"
								"\tASSERT_EQ(3, grow(3));\n"
								"}\n";
	const std::string test_v2 = "void check_calc()\n"
								"{\n"
								"\tshould::is_equal(1, grow(1));\n"
								"}\n";
	std::string long_one = "int long_one(int x)\n{\n";
	for (auto i = 0; i < 88; ++i) long_one += "\tx += 1;\n";
	long_one += "\treturn x;\n}\n";

	fake_objects objects;
	objects.texts = {
		{"c1:src/calc.cpp", calc_v1},
		{"c1:tests/calc_test.cpp", test_v1},
		{"c2^:src/calc.cpp", calc_v1},
		{"c2:src/calc.cpp", calc_v2},
		{"c2^:tests/calc_test.cpp", test_v1},
		{"c2:tests/calc_test.cpp", test_v2},
		{"c2:src/long.cpp", long_one},
		// Over the limit below, so passed over: neither grown by three nor deleted
		{"c2^:src/huge.cpp", tangle()},
		{"c2:src/huge.cpp", tangle(3) + "// " + std::string(5000, 'x') + "\n"},
		{"c2:docs/notes.md", "Notes\n"},
	};
	trends::limits lim;
	lim.max_file_bytes = 4096;
	const auto m = trends::build(test_history(log), objects.reader(), lim);

	should::is_equal_true(m.error.empty() && !m.truncated, "reads the whole history");
	should_count(2, m.commits_analysed, "both commits");
	should_count(7, m.files_read, "the texts of code files that fit, old and new");
	should_count(3, static_cast<int64_t>(m.weeks.size()), "a week for each, and the quiet one between");
	should_count(monday, m.weeks[0].first_day, "from the Monday of the oldest commit's week");
	should_count(monday + 14, m.weeks[2].first_day, "to the newest's");
	should_count(0, m.weeks[1].commits, "the quiet week counts nothing");

	const auto& first = m.weeks[0];
	should_count(1, first.commits, "the first week's commit");
	should_count(2, first.files, "touched two files");
	should_count(15, first.added, "adding their lines");
	should_count(1, first.complexity_added, "new functions add their whole complexity");
	should_count(0, first.complex_functions, "none of them complex");
	should_count(3, first.assertions_added, "a new test adds its assertions");
	should_count(1, first.test_files, "in one test file");

	const auto& last = m.weeks[2];
	should_count(5, last.files, "every file the commit touched");
	should_count(139, last.added, "and every line numstat counted");
	should_count(20, last.complexity_added, "a function growing by 3 and a new one of 17");
	should_count(1, last.complexity_removed, "a removed function takes its complexity with it");
	should_count(1, last.complex_functions, "the new function over the limit");
	should_count(1, last.long_functions, "a function over 80 lines");
	should_count(1, last.duplicate_blocks, "a copied block");
	should_count(2, last.assertions_removed, "a test losing two assertions");
	should_count(0, last.assertions_added, "and gaining none");
}

static void should_count_a_function_by_how_it_ends_its_week()
{
	const auto monday = test_monday();
	const auto log = commit("c4", monday + 10, {"0\t30\tsrc/t.cpp"}) + commit("c3", monday + 8, {"4\t0\tsrc/t.cpp"}) +
	                 commit("c2", monday + 2, {"4\t0\tsrc/t.cpp"}) + commit("c1", monday, {"22\t0\tsrc/t.cpp"});
	fake_objects objects;
	objects.texts = {
		{"c1:src/t.cpp", tangle()},   {"c2^:src/t.cpp", tangle()}, {"c2:src/t.cpp", tangle(1)},
		{"c3^:src/t.cpp", tangle(1)}, {"c3:src/t.cpp", tangle(2)}, {"c4^:src/t.cpp", tangle(2)},
	};
	const auto m = trends::build(test_history(log), objects.reader());

	should_count(2, static_cast<int64_t>(m.weeks.size()), "two weeks");
	should_count(18, m.weeks[0].complexity_added, "added at 17, then grown by 1");
	should_count(1, m.weeks[0].complex_functions, "is one complex function, however often it changed");
	should_count(1, m.weeks[1].complexity_added, "grown by 1 again");
	should_count(19, m.weeks[1].complexity_removed, "then deleted with all of it");
	should_count(0, m.weeks[1].complex_functions, "so it does not end the week complex");
}

static void should_count_assertions_in_test_files_of_each_language()
{
	const auto log = commit("c1", test_monday(),
	                        {"4\t0\ttests/integration.rs", "4\t0\tweb/app.spec.ts", "4\t0\tsrc/checks.cpp",
	                         "3\t0\tlib/test_util.py", "7\t0\tTests/Calc.cs"});
	fake_objects objects;
	objects.texts = {
		{"c1:tests/integration.rs", "fn adds() {\n    assert!(ready());\n    assert_eq!(2, add(1, 1));\n}\n"},
		{"c1:web/app.spec.ts", "it('adds', () => {\n  expect(add(1, 1)).toBe(2);\n  expect(add(1, 2)).toBe(3);\n});\n"},
		{"c1:src/checks.cpp", "void check(int x)\n{\n\tASSERT_TRUE(x);\n}\n"},
		{"c1:lib/test_util.py", "def test_one(self):\n    assert one() == 1\n    self.assertEqual(two(), 2)\n"},
		{"c1:Tests/Calc.cs", "class Calc\n{\n    void Adds()\n    {\n        Assert.Equal(2, Add(1, 1));\n    }\n}\n"},
	};
	const auto m = trends::build(test_history(log), objects.reader());

	should_count(1, static_cast<int64_t>(m.weeks.size()), "one week");
	should_count(7, m.weeks[0].assertions_added, "Rust, TypeScript, Python and C# assertions, none outside tests");
	should_count(4, m.weeks[0].test_files, "a tests folder at the top, a spec, a test name, in any case");
}

static void should_count_early_churn_within_21_days()
{
	const auto monday = test_monday();
	const auto log = commit("c4", monday + 22, {"0\t10\tsrc/a.cpp"}) + commit("c3", monday + 21, {"0\t10\tsrc/a.cpp"}) +
	                 commit("c2", monday + 5, {"0\t20\tsrc/a.cpp", "0\t25\tsrc/b.cpp", "0\t100\tdocs/a.md"}) +
	                 commit("c1", monday, {"50\t0\tsrc/a.cpp", "10\t0\tsrc/b.cpp", "100\t0\tdocs/a.md"});
	const auto m = trends::build(test_history(log), {});

	should_count(4, static_cast<int64_t>(m.weeks.size()), "four weeks");
	should_count(30, m.weeks[0].early_churn, "removed days after being added, no more than was added, in code");
	should_count(0, m.weeks[1].early_churn + m.weeks[2].early_churn, "nothing in the quiet weeks");
	should_count(10, m.weeks[3].early_churn, "removed 21 days on, but not 22");
	should_count(145, m.weeks[0].removed, "every file's lines count in the week's own totals");
}

static void should_bound_the_history_it_reads()
{
	const auto monday = test_monday();
	std::string log;
	for (auto i = 5u; i-- > 0;)
	{
		const auto file = std::format("1\t0\tsrc/f{}.cpp", i);
		log += commit(std::format("c{}", i), monday + i * 7 + 2, {file});
	}
	const auto history = test_history(log);

	trends::limits few;
	few.max_commits = 3;
	const auto by_commits = trends::build(history, {}, few);
	should::is_equal_true(by_commits.truncated, "stops at the newest commits");
	should_count(3, by_commits.commits_analysed, "as many as allowed");
	should_count(3, static_cast<int64_t>(by_commits.weeks.size()), "in their weeks");
	should_count(monday + 14, by_commits.weeks.front().first_day, "the newest three");

	trends::limits recent;
	recent.max_weeks = 2;
	const auto by_weeks = trends::build(history, {}, recent);
	should::is_equal_true(by_weeks.truncated, "stops at the newest weeks");
	should_count(2, by_weeks.commits_analysed, "taking their commits");
	should_count(2, static_cast<int64_t>(by_weeks.weeks.size()), "and no more weeks");
	should_count(monday + 21, by_weeks.weeks.front().first_day, "counted back from the newest commit's");

	const auto everything = trends::build(history, {});
	should::is_equal_true(!everything.truncated && everything.commits_analysed == 5, "reads a short history whole");
	should::is_equal_true(trends::build(test_history(""), {}).weeks.empty(), "and an empty one as nothing");

	fake_objects objects;
	trends::limits narrow;
	narrow.max_files_per_commit = 2;
	const auto wide = trends::build(test_history(commit("w1", monday,
	                                                    {"1\t0\tsrc/a.cpp", "1\t0\tsrc/b.cpp", "1\t0\tsrc/c.cpp",
	                                                     "1\t0\tREADME.md"})),
	                                objects.reader(), narrow);
	should_count(2, objects.reads, "reads as many of a commit's code files as allowed");
	should_count(4, wide.weeks[0].files, "and still counts every file it touched");
}

static void should_stop_trends_when_cancelled()
{
	const auto monday = test_monday();
	std::string log;
	for (auto i = 3u; i >= 1u; --i) log += commit(std::format("c{}", i), monday + i, {"1\t0\tsrc/a.cpp"});
	fake_objects objects;
	auto polls = 0;
	const auto m = trends::build(test_history(log), objects.reader(), {}, [&polls] { return ++polls > 1; });

	should::is_equal("cancelled", m.error, "says it was cancelled");
	should::is_equal_true(m.weeks.empty(), "with nothing to show");
	should_count(2, polls, "asking between commits");
	should_count(1, m.commits_analysed, "after the newest");
	should_count(1, objects.reads, "having read its file alone");
}

static void should_merge_repositories_week_by_week()
{
	const auto monday = test_monday();
	trends::model a;
	a.weeks.resize(2);
	a.weeks[0].first_day = monday;
	a.weeks[0].commits = 1;
	a.weeks[0].complexity_added = 2;
	a.weeks[1].first_day = monday + 7;
	a.weeks[1].commits = 2;
	a.weeks[1].early_churn = 5;
	a.commits_analysed = 3;
	a.files_read = 4;
	trends::model b;
	b.weeks.resize(1);
	b.weeks[0].first_day = monday + 21;
	b.weeks[0].commits = 5;
	b.weeks[0].assertions_removed = 1;
	b.commits_analysed = 5;
	b.truncated = true;
	trends::model c;
	c.weeks.resize(1);
	c.weeks[0].first_day = monday + 7;
	c.weeks[0].commits = 1;
	c.weeks[0].early_churn = 3;
	trends::model failed;
	failed.error = "git did not start";

	const std::array models{a, b, c, failed};
	const auto m = trends::merge(models);
	should_count(4, static_cast<int64_t>(m.weeks.size()), "every week from the oldest to the newest");
	should_count(monday + 14, m.weeks[2].first_day, "the quiet one included");
	should_count(1, m.weeks[0].commits, "a week only one repository had");
	should_count(3, m.weeks[1].commits, "a week two shared, summed");
	should_count(8, m.weeks[1].early_churn, "in every measure");
	should_count(2, m.weeks[0].complexity_added, "kept with its week");
	should_count(1, m.weeks[3].assertions_removed, "to the newest week");
	should_count(8, m.commits_analysed, "commits summed");
	should_count(4, m.files_read, "files summed");
	should::is_equal_true(m.truncated, "truncated where any was");
	should::is_equal_true(m.error.empty(), "one repository git could not read leaves the others to show");

	const std::array failures{failed};
	should::is_equal("git did not start", trends::merge(failures).error, "but says why when none could be read");
	should::is_equal_true(trends::merge({}).weeks.empty(), "nothing merged is nothing");
}

static void should_say_when_git_does_not_start()
{
	const auto history = test_history(commit("c1", test_monday(), {"1\t0\tsrc/a.cpp"}));
	should::is_equal("git did not start", trends::build_from_git(history, core::file_path{}).error,
	                 "a git that cannot start is the reason given");
	should::is_equal_true(trends::build_from_git(test_history(""), core::file_path{}).error.empty(),
	                      "an empty history needs no git");
}

void register_trends_tests(tests& suite)
{
	suite.register_test("should parse cat-file batch headers", should_parse_cat_file_batch_headers);
	suite.register_test("should read objects with git read-only", should_read_objects_with_git_read_only);
	suite.register_test("should measure complexity duplication and assertions by week",
	                    should_measure_complexity_duplication_and_assertions_by_week);
	suite.register_test("should count a function by how it ends its week",
	                    should_count_a_function_by_how_it_ends_its_week);
	suite.register_test("should count assertions in test files of each language",
	                    should_count_assertions_in_test_files_of_each_language);
	suite.register_test("should count early churn within 21 days", should_count_early_churn_within_21_days);
	suite.register_test("should bound the history it reads", should_bound_the_history_it_reads);
	suite.register_test("should stop trends when cancelled", should_stop_trends_when_cancelled);
	suite.register_test("should merge repositories week by week", should_merge_repositories_week_by_week);
	suite.register_test("should say when git does not start", should_say_when_git_does_not_start);
}
