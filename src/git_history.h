// git_history.h — Read-only git commit history streaming parser, compact interned churn store and async runner.
// Designed for very large C++ repositories: bounded commit depth, streaming line-by-line parsing, interned paths
// (12 bytes per commit-file touch) and precomputed per-file / per-day / burst aggregates.
#pragma once

#include "code_model.h"
#include "spawn.h"

namespace git
{
	struct commit_file_touch
	{
		uint32_t path_id = 0; // index into repo_history::paths
		int32_t added = 0;
		int32_t removed = 0;
	};

	struct commit_entry
	{
		std::string hash; // short or full commit hash
		std::string author;
		std::string subject;
		uint32_t day = 0; // days since 1601-01-01
		int64_t timestamp = 0;
		uint32_t first_touch = 0; // slice into repo_history::touches
		uint32_t touch_count = 0;
		int32_t total_added = 0;
		int32_t total_removed = 0;
	};

	struct file_churn
	{
		uint32_t commits = 0;
		uint32_t recent_commits_90d = 0;
		int64_t added = 0;
		int64_t removed = 0;
		uint32_t first_day = 0;
		uint32_t last_day = 0;
	};

	struct day_activity
	{
		uint32_t day = 0;
		uint32_t commits = 0;
		uint32_t files_touched = 0;
		int64_t added = 0;
		int64_t removed = 0;
		uint32_t first_commit = 0; // index into sorted commits
		uint32_t commit_count = 0;
		std::array<uint32_t, code::category_count> category_touches{};
	};

	// Semantic "Trips" equivalent for code: a clustered burst of commits across consecutive active days.
	struct change_burst
	{
		uint32_t first_day = 0; // oldest day in burst
		uint32_t last_day = 0;  // newest day in burst
		uint32_t commits = 0;
		uint32_t files_touched = 0;
		int64_t added = 0;
		int64_t removed = 0;
		std::string label;
		std::string oldest_hash;
		std::string newest_hash;
	};

	// Evolutionary / Temporal Coupling (Adam Tornhill / CodeScene): files that repeatedly co-evolve in the same
	// commits — exposes hidden dependencies (shared protocols, copy-paste twins, missing tests) invisible to imports.
	struct temporal_couple
	{
		uint32_t path_a = 0; // index into repo_history::paths (path_a < path_b)
		uint32_t path_b = 0;
		uint16_t shared_commits = 0;
		float strength = 0.0f; // shared_commits / min(commits_a, commits_b)
	};

	struct repo_history
	{
		core::file_path repo_path;
		std::string repo_name;
		std::vector<std::string> paths; // repo-relative '/' paths, indexed by path_id
		std::unordered_map<std::string, uint32_t, core::hash, core::eq> path_to_id;
		std::vector<commit_file_touch> touches;
		std::vector<commit_entry> commits; // newest first
		std::vector<file_churn> churn;     // parallel to paths
		std::vector<day_activity> days;    // newest first
		std::vector<change_burst> bursts;  // newest first
		std::vector<temporal_couple> temporal_couples; // strongest first
		std::vector<uint32_t> sum_of_coupling;         // parallel to paths: total co-change weight
		bool truncated = false;            // reached --max-count cap

		uint32_t intern_path(std::string_view rel_path);
		[[nodiscard]] const file_churn* find_churn(std::string_view rel_path) const;
		[[nodiscard]] const day_activity* find_day(uint32_t day) const;
		// Computes churn, day buckets and semantic bursts after all commits are parsed.
		void finalize(uint32_t today = code::today_day());
	};

	// Streams `git log --numstat --format=@%H%x09%ct%x09%an%x09%s` line by line.
	class history_parser
	{
	public:
		explicit history_parser(core::file_path repo = {}, std::string name = {});
		void line(std::string_view text);
		[[nodiscard]] repo_history finish(uint32_t max_count = 0, uint32_t today = code::today_day());

	private:
		repo_history _history;
	};

	[[nodiscard]] repo_history parse_history(std::string_view text, const core::file_path& repo = {},
	                                         std::string name = {}, uint32_t today = code::today_day());

	// Strictly read-only git log arguments (no locks, no fsmonitor, no rename detection overhead on huge repos), for
	// the commits since a date git reads (2026-09-01, "3 months ago") when since names one
	inline constexpr uint32_t default_history_limit = 500;
	[[nodiscard]] std::vector<std::string> log_arguments(const core::file_path& repo,
	                                                     uint32_t max_commits = default_history_limit,
	                                                     std::string_view since = {});

	// Runs read-only git log across workspace repositories, up to 3 concurrently.
	class history_runner
	{
	public:
		static constexpr size_t parallel = 3;

		tools::spawn_function spawn = platform::spawn_child_process;
		core::file_path git;
		uint32_t max_commits = default_history_limit;
		std::function<void(const core::file_path& repo, std::optional<repo_history> result)> on_history;

		history_runner() = default;
		~history_runner();
		history_runner(const history_runner&) = delete;
		history_runner& operator=(const history_runner&) = delete;

		void queue(const core::file_path& repo, std::string name);
		void cancel_all();
		[[nodiscard]] bool busy() const { return !_running.empty() || !_waiting.empty(); }

	private:
		struct job
		{
			core::file_path repo;
			std::string name;
			history_parser parser;
			platform::child_process_ptr process;
			bool again = false;
		};

		void start_next();
		void start(job* j);
		void finished(job* j, int code);

		std::vector<std::unique_ptr<job>> _running;
		std::vector<platform::child_process_ptr> _retired;
		std::vector<std::pair<core::file_path, std::string>> _waiting;
	};
}
