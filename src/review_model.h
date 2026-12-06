// review_model.h — The Review: every file changed since the checkpoint - or HEAD, before one is set - each with what
// the review signals found in its change and the dependencies it adds, ordered so what needs eyes comes first; the
// notes written for the agent; and the prompt that hands both back to it. Pure data and pure functions: the
// application reads the texts, this decides what they say.

#pragma once

#include "deps.h"
#include "review_signals.h"

namespace review
{
	// Where a changed file sits in the queue
	enum class group : uint8_t
	{
		needs_eyes, // the review found something to look at
		skim,       // changed, with nothing found
		reviewed,   // marked reviewed, as the text is now
	};

	[[nodiscard]] std::string_view group_name(group g);

	// A changed file, as the application read it: the baseline's text and the text on disk now
	struct candidate
	{
		core::file_path path;
		// From the folder open, '/' between its parts, as the signals and the prompt name it
		std::string rel_path;
		std::string repo_name;
		// git's letter for the change: M, A, D, R, U untracked, or ' ' where git says nothing - a commit since
		char code = 'M';
		// nullopt where the baseline has no such file: it is new
		std::optional<std::string> baseline;
		// nullopt where the file is gone from disk
		std::optional<std::string> current;
		// Too large to read: listed, as a binary file is, but not analysed
		bool too_large = false;
	};

	struct file_entry
	{
		core::file_path path;
		std::string rel_path;
		std::string repo_name;
		char code = 'M';
		bool is_test = false;
		bool is_code = false;
		bool is_binary = false;
		bool is_new = false;
		bool is_deleted = false;
		file_report report;
		std::vector<deps::dependency> new_dependencies;
		// Of the text on disk, so a mark of reviewed lapses when the file changes again
		uint64_t text_hash = 0;
		int priority = 0;
		level worst = level::info;
		int warnings = 0;
		int cautions = 0;

		// Something above info was found: the file needs eyes rather than a skim
		[[nodiscard]] bool has_findings() const { return warnings + cautions > 0; }
		[[nodiscard]] group group_for(const bool reviewed) const
		{
			return reviewed ? group::reviewed : has_findings() ? group::needs_eyes : group::skim;
		}
	};

	struct model
	{
		// Most in need of eyes first
		std::vector<file_entry> files;
		bool since_checkpoint = false;
		int64_t checkpoint_time = 0;
		int added = 0;
		int removed = 0;
		int complexity_delta = 0;
		int warnings = 0;
		int cautions = 0;
		uint32_t generation = 0;
		// The files' indices by path_key
		std::unordered_map<std::string, size_t, core::ihash, core::ieq> by_path;

		[[nodiscard]] const file_entry* find(const core::file_path& path) const;
		// Sorts the files, sums the totals and indexes them by path
		void finish();
	};

	using model_ptr = std::shared_ptr<const model>;

	// A note the user writes on a line, for the agent
	struct note
	{
		core::file_path path;
		std::string rel_path;
		int line = -1; // 0-based
		std::string text;
		// The line's text when the note was written, which the prompt quotes so the agent finds the place
		std::string context;
	};

	// A path as the review keys it: '/' between its parts
	[[nodiscard]] std::string path_key(std::string_view path);
	[[nodiscard]] uint64_t hash_text(std::string_view text);
	// A test's file, by its name and folder: as the trends and the map tell one
	[[nodiscard]] bool is_test_path(std::string_view rel_path);
	// Binary rather than text: a NUL in its first 8000 bytes, as git decides
	[[nodiscard]] bool is_binary(std::string_view text);

	// Fills in a file's counts, worst level and priority from its report
	void finish_entry(file_entry& e);

	// What the review makes of the changed files: each one's signals, then those that need the whole change, and the
	// dependencies manifests gain. A candidate whose text is the baseline's is left out.
	[[nodiscard]] model analyse(const std::vector<candidate>& candidates, const change_context& ctx,
	                            const limits& lim = {});

	// A dependency's finding: added, and what its registry said of it where it was asked
	[[nodiscard]] signal dependency_signal(const deps::dependency& d, const deps::verdict* v, uint32_t today);
	// The model again with each new dependency's finding as its registry's answer has it
	void apply_verdicts(model& m, const std::function<const deps::verdict*(const deps::dependency&)>& verdict_of,
	                    uint32_t today);
	// The key a registry's answer is kept under: "npm:left-pad"
	[[nodiscard]] std::string dependency_key(const deps::dependency& d);

	// The notes, and the findings above info in files not yet reviewed, as a prompt for the agent that made the
	// changes
	[[nodiscard]] std::string make_prompt(std::span<const note> notes, const model& m, std::string_view baseline,
	                                      const std::function<bool(const file_entry&)>& reviewed);
}
