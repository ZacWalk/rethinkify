// review_signals.h — Deterministic, compiler-free review signals for a change: what an edit did to functions' size
// and complexity, to tests and to error handling, and what it added that a reviewer should look at, from the texts
// before and after alone

#pragma once

#include "code_model.h"

namespace review
{
	enum class level : uint8_t
	{
		info = 0,
		caution,
		warning
	};

	enum class signal_kind : uint8_t
	{
		complexity_up,
		complex_function,
		long_function,
		deep_nesting,
		hollowed_body,
		assertions_removed,
		test_skipped,
		matcher_loosened,
		expectation_edited,
		test_special_case,
		assertion_free_test,
		mock_heavy_test,
		test_deleted,
		error_swallowed,
		suppression_added,
		stub_added,
		todo_added,
		secret_added,
		hardcoded_value,
		narration_comments,
		naming_drift,
		import_unresolved,
		code_copied,
		code_moved,
		untested_change,
		large_change,
		dependency_added,
		dependency_unverified,
	};

	// Stable snake_case name for agents and tests, e.g. "complexity_up"
	[[nodiscard]] std::string_view kind_name(signal_kind k);
	// Why a reviewer should look, in a few words: what the message line over a finding says after what was found
	[[nodiscard]] std::string_view why(signal_kind k);

	struct signal
	{
		signal_kind kind = signal_kind::complexity_up;
		level severity = level::info;
		int line = -1;          // 0-based line in the current text; -1 for the whole file
		std::string symbol;     // the function concerned, when there is one
		std::string message;    // short human text, e.g. "build_dsm complexity 12 → 41"
		std::string evidence;   // the matched source text, trimmed, at most 120 bytes
		std::string other_path; // code_copied / code_moved: the other place (a path as the inputs give it)
		int other_line = -1;    // 0-based
	};

	// The line a view shows over a finding: how much it matters, what was found and why it needs a look
	[[nodiscard]] std::string message_line(const signal& s);

	struct function_change
	{
		std::string name;
		std::string scope;
		int line = 0; // 0-based in the current text (baseline text for a removed function)
		int end_line = 0;
		int old_complexity = -1; // -1: the function is new
		int new_complexity = -1; // -1: the function was removed
		int old_nesting = -1;
		int new_nesting = -1;
		int old_lines = -1;
		int new_lines = -1;
	};

	struct limits
	{
		int complexity = 15;     // a function over this is complex
		int complexity_rise = 5; // a rise at least this large is reported
		int function_lines = 80;
		int nesting = 4;
		int large_change_lines = 400;
	};

	struct file_input
	{
		std::string path;          // workspace-relative, '/' separated
		std::string_view baseline; // empty for a new file
		std::string_view current;  // empty for a deleted file
		bool is_new = false;
		bool is_deleted = false;
		bool is_test = false;     // the caller's classification
		bool is_vendored = false; // generated, vendored or third-party: its lines are counted, never reviewed
	};

	struct file_report
	{
		std::vector<function_change> functions; // changed, added and removed functions
		std::vector<signal> signals;            // warning first, then caution, then info; then by line
		int added_lines = 0;
		int removed_lines = 0;
		int complexity_delta = 0; // sum of new - old over functions (new adds new, removed subtracts old)
		// current-text 0-based inclusive [first, last] runs of added/changed lines
		std::vector<std::pair<int, int>> added_ranges;
		// baseline-text 0-based inclusive [first, last] runs of removed/changed lines
		std::vector<std::pair<int, int>> removed_ranges;
	};

	[[nodiscard]] file_report analyse_file(const file_input& in, const limits& lim = {});

	// A text whose first lines say a tool wrote it: @generated, DO NOT EDIT, auto-generated and the like
	[[nodiscard]] bool looks_generated(std::string_view text);

	struct change_context
	{
		// Workspace-relative paths of TEST files whose text mentions identifier as a whole word;
		// null skips untested_change, and a removed test's move to another file
		std::function<std::vector<std::string>(std::string_view identifier)> tests_referencing;
		// Whether to report changed functions no test mentions (untested_change): a review of history, whose tests
		// are today's and not the commit's, does not
		bool report_untested = true;
		// Whether a workspace-relative file path exists; null skips import_unresolved
		std::function<bool(std::string_view rel_path)> file_exists;
		// Workspace-relative paths of files whose current text contains needle exactly; null skips code_copied
		std::function<std::vector<std::string>(std::string_view needle)> files_containing;
		// Current text of a workspace-relative file; null skips code_copied
		std::function<std::optional<std::string>(std::string_view rel_path)> read_file;
		int min_clone_lines = 6;
		size_t max_clone_queries = 200;
	};

	// Adds signals that need the whole change. reports is parallel to inputs (each from analyse_file).
	void analyse_change(std::span<const file_input> inputs, std::span<file_report> reports, const change_context& ctx,
	                    const limits& lim = {});
}
