// review_audit.h — The review run over history: what it would have said of each of a repository's recent commits,
// each read against its first parent. /audit prints it for a folder's repositories, so the signals can be judged on
// code that was really written, and a team can see what its agents' commits carried.

#pragma once

#include "git_history.h"
#include "review_model.h"
#include "trends.h"

namespace review
{
	struct commit_review
	{
		std::string repository;
		std::string hash;
		std::string author;
		std::string subject;
		uint32_t day = 0;
		model result;
	};

	struct audit_limits
	{
		size_t max_commits = 30;
		size_t max_files_per_commit = 40;
		uint64_t max_file_bytes = 512 * 1024;
	};

	// What a commit's review may ask beyond the commit's own texts. It does not ask whether an include resolves: a
	// sibling library's headers then are not its headers now
	struct audit_context
	{
		// Commits with no parent, full or abbreviated: imports with nothing to read them against, passed over
		std::vector<std::string> roots;
		// Test files in the workspace today that name an identifier, for a test a commit moved to another file
		std::function<std::vector<std::string>(std::string_view identifier)> tests_referencing;
	};

	// Reviews the newest commits of a history, each against its first parent, reading texts through read: a file the
	// commit added has no baseline, and one it deleted no current text
	[[nodiscard]] std::vector<commit_review> review_commits(const git::repo_history& history,
	                                                        const trends::object_reader& read, const audit_limits& lim,
	                                                        const audit_context& ctx = {});

	// What /audit prints: the findings by kind, every warning but complexity's, the most complex functions the
	// commits wrote, and a few cautions of each kind, commit by commit
	[[nodiscard]] std::string audit_markdown(std::span<const commit_review> reviews, std::string_view folder,
	                                         size_t repositories, double seconds);
	// Every finding a line of JSON: repository, commit, its day and subject, path, line, kind, severity, message and
	// evidence
	[[nodiscard]] std::string audit_json_lines(std::span<const commit_review> reviews);
}
