// code_model.h — File categorization, workspace statistics and live external edit tracking for large C++ codebases.
#pragma once

#include "app.h"

namespace code
{
	// Programming language indexed by Rethinkify's declaration parser, reverse index and reference engine.
	enum class source_lang : uint8_t
	{
		none = 0,
		cpp,
		rust,
		csharp,
		typescript,
		python,
	};

	[[nodiscard]] source_lang language_of(std::string_view path_or_name);
	[[nodiscard]] std::string_view language_name(source_lang lang);

	// Generated, vendored or third-party code, by its folders and name: code the project did not write, so its
	// health and its changes are not the project's
	[[nodiscard]] bool is_generated_or_vendored(std::string_view rel_path) noexcept;
	// A header's implementation part - detail/, impl/, internal/, -inl.h, .ipp and the like - which the header
	// includes at its end and which includes the header back, so the two are one unit and not a cycle
	[[nodiscard]] bool is_implementation_part(std::string_view rel_path) noexcept;

	enum class category : uint8_t
	{
		cpp_source = 0,
		cpp_header,
		rust,
		csharp,
		typescript,
		build,
		docs,
		scripts,
		data,
		other,
		count,
	};

	inline constexpr size_t category_count = static_cast<size_t>(category::count);

	[[nodiscard]] category classify_file(std::string_view name);
	[[nodiscard]] bool is_code_category(category c) noexcept;
	[[nodiscard]] std::string_view category_name(category c);
	[[nodiscard]] std::string_view category_short_name(category c);
	// Harmonised VS Code Dark+ palette colour for charts and treemaps (RGBA).
	[[nodiscard]] core::color32 category_color(category c);

	// Convert a platform 100-ns FILETIME tick (1601 epoch) to days since 1601-01-01 (Monday = 0 mod 7).
	[[nodiscard]] inline uint32_t ticks_to_day(const uint64_t ticks)
	{
		return ticks == 0 ? 0u : core::date_t(ticks).to_days();
	}

	// Convert Unix seconds (1970 epoch, as git %ct emits) to days since 1601-01-01.
	[[nodiscard]] inline uint32_t unix_to_day(const int64_t unix_sec)
	{
		if (unix_sec <= 0) return 0;
		const auto ticks = core::date_t::offset_1970 +
		                   static_cast<uint64_t>(unix_sec) * core::date_t::intervals_per_second;
		return core::date_t(ticks).to_days();
	}

	[[nodiscard]] inline uint32_t today_day()
	{
		return core::utc_now().to_days();
	}

	[[nodiscard]] std::string format_day(uint32_t day);
	[[nodiscard]] std::string format_short_day(uint32_t day);
	[[nodiscard]] std::string format_bytes(uint64_t bytes);

	struct category_stats
	{
		uint32_t files = 0;
		uint64_t bytes = 0;
		std::string largest_name;
		uint64_t largest_bytes = 0;
	};

	struct day_mtime_bucket
	{
		uint32_t day = 0;
		uint32_t files = 0;
		uint64_t bytes = 0;
	};

	struct workspace_stats
	{
		std::array<category_stats, category_count> categories{};
		uint32_t total_files = 0;
		uint32_t total_folders = 0;
		uint64_t total_bytes = 0;
		// Sorted descending by day (newest first) for fast sidebar/timeline lookup.
		std::vector<day_mtime_bucket> mtime_days;
		// Fast O(1) lookup of day -> files modified on disk on that day.
		std::unordered_map<uint32_t, uint32_t> mtime_by_day;
	};

	// One linear pass over the indexed file tree — safe to run off the UI thread on a detached tree or fast on UI thread.
	[[nodiscard]] workspace_stats collect_workspace_stats(const index_item_ptr& root);

	// Filter applied to the sidebar file list when a day of activity is clicked, or a category chosen.
	struct sidebar_filter
	{
		std::optional<category> file_category;
		uint32_t day = 0; // non-zero filters to files touched on this day (git commit day or mtime day)
		// Optional explicit path set (normalised lowercase/forward-slash) when filtering by a git commit day.
		std::unordered_set<std::string, core::ihash, core::ieq> git_day_paths;

		[[nodiscard]] bool active() const { return file_category.has_value() || day != 0; }
		void clear()
		{
			file_category.reset();
			day = 0;
			git_day_paths.clear();
		}
		[[nodiscard]] std::string describe() const;
	};
}
