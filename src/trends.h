// trends.h — Code-quality trends over bounded git history: whether recent changes, often an AI's, make a codebase
// drift week by week - complexity added, long or complex functions, duplication, test assertions and early churn.
#pragma once

#include "git_history.h"

namespace trends
{
	// git's arguments, after its own path, for one read-only `cat-file --batch` in repo (the shared read-only prefix
	// first)
	[[nodiscard]] std::vector<std::string> batch_arguments(const core::file_path& repo);

	struct batch_header
	{
		std::string object;
		std::string type;
		uint64_t size = 0;
		bool missing = false; // "<request> missing" (also treat "ambiguous" as missing)
	};
	// "<sha> <type> <size>" or "<request> missing"/"<request> ambiguous"; nullopt for anything else
	[[nodiscard]] std::optional<batch_header> parse_batch_header(std::string_view line);

	// The text of path at rev ("<rev>:<path>"), or nullopt where git has no such object or it is too large
	using object_reader = std::function<std::optional<std::string>(std::string_view rev, std::string_view path)>;

	// One `git cat-file --batch` process, used from a worker thread: each read writes one request and reads its whole
	// response before returning, so the pipes never deadlock.
	class batch_process
	{
	public:
		[[nodiscard]] static std::unique_ptr<batch_process> start(const core::file_path& git,
		                                                          const core::file_path& repo);
		~batch_process();
		batch_process(const batch_process&) = delete;
		batch_process& operator=(const batch_process&) = delete;
		[[nodiscard]] std::optional<std::string> read(std::string_view rev, std::string_view path,
		                                              uint64_t max_bytes = 2 * 1024 * 1024);

	private:
		// An abbreviated commit name, as the history keeps one, or one with ^ after it, and the name asked for in its
		// place: git looks an abbreviation up among the refs on disk at every request, and a full name at once
		struct alias
		{
			std::string rev;
			std::string name; // a full object name, the rev itself where git is to work it out, or empty for none
		};

		batch_process() = default;
		[[nodiscard]] std::optional<std::string> name_of(std::string_view rev);
		[[nodiscard]] bool ask(std::string_view object, uint64_t max_bytes, batch_header& header, std::string& text);
		[[nodiscard]] bool fill();
		[[nodiscard]] bool read_line(std::string& line);
		[[nodiscard]] bool receive(uint64_t bytes, std::string* text);

		platform::process_ptr _process;
		// What git has written and no read has taken yet: [_begin, _end) of _buffer
		std::vector<char> _buffer;
		size_t _begin = 0;
		size_t _end = 0;
		// The last few commits asked for, and their first parents
		std::vector<alias> _aliases;
		// git has gone, or said something no request explains, so nothing more is asked of it
		bool _failed = false;
	};

	struct week
	{
		uint32_t first_day = 0; // its Monday
		uint32_t commits = 0;
		uint32_t files = 0; // file touches
		int64_t added = 0;  // numstat lines
		int64_t removed = 0;
		// Sum of rises in function Cognitive Complexity (new functions count their whole value)
		int32_t complexity_added = 0;
		int32_t complexity_removed = 0; // sum of falls, positive (removed functions count their whole value)
		uint32_t complex_functions = 0; // functions new or changed this week that end over the complexity limit
		uint32_t long_functions = 0;    // ... over the length limit
		uint32_t duplicate_blocks = 0;  // rise in repeated normalised 4-line blocks within the changed files
		int32_t assertions_added = 0;   // in test files
		int32_t assertions_removed = 0;
		uint32_t test_files = 0; // test-file touches
		int64_t early_churn = 0; // lines deleted within 21 days of being added in the same file (numstat proxy)
	};

	struct model
	{
		std::vector<week> weeks; // oldest first, every week from the oldest analysed to the newest, empty ones included
		uint32_t commits_analysed = 0;
		uint32_t files_read = 0; // texts git gave, a changed file's old and new counted apart
		bool truncated = false;  // a limit stopped it before the history's end
		std::string error;       // why it could not run, e.g. git did not start
	};

	// What one build looks at; a maximum of 0 is no limit
	struct limits
	{
		uint32_t max_commits = 200;
		uint32_t max_files_per_commit = 40;
		uint64_t max_file_bytes = 512 * 1024;
		uint32_t max_weeks = 26;
		int complexity = 15;
		int function_lines = 80;
	};

	// Trends of one repository from its parsed history (commits newest first); read gives file text at a revision.
	// Only code files (code::language_of != none) are read; test classification: name contains "test", or the path
	// holds "/tests/" or "/test/" (or starts with "tests/" or "test/"), or "_spec." / ".spec." (as explore_model.cpp's
	// is_test_filename). Early churn and test-file touches count code files only. Never touches UI; call on a worker;
	// cancelled is polled between commits, and a cancelled build has no weeks and the error "cancelled".
	[[nodiscard]] model build(const git::repo_history& history, const object_reader& read, const limits& lim = {},
	                          const std::function<bool()>& cancelled = {});

	// build() reading through one batch_process in history.repo_path; the error says so where git does not start
	[[nodiscard]] model build_from_git(const git::repo_history& history, const core::file_path& git,
	                                   const limits& lim = {}, const std::function<bool()>& cancelled = {});

	// Several repositories' models summed week by week (aligned on first_day), for a workspace
	[[nodiscard]] model merge(std::span<const model> models);
}
