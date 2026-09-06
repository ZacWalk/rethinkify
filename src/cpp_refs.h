// cpp_refs.h — Fast two-stage lexical Find References (raw-byte pre-filter + cpp::lexer token filter + enclosing
// symbol annotation) and Implementation <-> Test navigation for very large C++ codebases.
#pragma once

#include "cpp_index.h"
#include "reverse_index.h"
#include "workspace.h"

namespace cpp
{
	struct reference_match
	{
		core::file_path file;
		std::string enclosing_symbol; // e.g. "app_state::open_folder"
		std::string line_text;        // trimmed context snippet (capped)
		int line = 0;                 // 0-based
		int column = 0;               // byte offset on line
		int length = 0;               // byte length of symbol name
		int line_match_pos = 0;       // byte offset of symbol within trimmed line_text
	};

	struct reference_file_input
	{
		core::file_path path;
		// Optional in-memory override for open/modified documents; empty means read from disk on worker.
		std::string open_text;
		int rank = 2; // 0 = active file, 1 = same repo / include-connected, 2 = rest of workspace
	};

	struct reference_results
	{
		std::string symbol_name;
		std::vector<reference_match> matches;
		bool limit_reached = false;
	};

	inline constexpr size_t max_reference_results = 2000;
	inline constexpr uint64_t max_reference_file_bytes = 4ull * 1024 * 1024;

	// Scans one source buffer for real identifier token matches of `name` (skipping comments and string literals),
	// annotating each hit with its enclosing declaration using per-file symbols if supplied.
	void find_references_in_text(std::string_view name, const core::file_path& path, std::string_view source,
	                             const std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>>& ranges,
	                             std::vector<reference_match>& out, size_t max_results = max_reference_results);

	// Reverse-index accelerated parallel workspace search: uses exact identifier postings to narrow
	// 50,000+ files down to the exact few containing the token in < 1 ms before lexing (zero false negatives).
	[[nodiscard]] reference_results find_references(std::string_view name, std::vector<reference_file_input> files,
	                                                const std::shared_ptr<const cpp::index>& index_snapshot,
	                                                const idx::reverse_index_ptr& reverse_snapshot = nullptr,
	                                                const std::atomic<uint64_t>* cancel_gen = nullptr,
	                                                uint64_t expected_gen = 0);

	// O(hits) direct reverse-index query: pulls ONLY the candidate files from reverse_snapshot->files_with_ident()
	// plus any open/unsaved buffers, avoiding scanning tens of thousands of workspace files altogether.
	[[nodiscard]] reference_results find_references_fast(
		std::string_view name, const idx::reverse_index_ptr& reverse_snapshot,
		std::vector<reference_file_input> extra_open_files, const core::file_path& active_path,
		const core::file_path& active_repo, const std::shared_ptr<const cpp::index>& index_snapshot,
		const std::atomic<uint64_t>* cancel_gen = nullptr, uint64_t expected_gen = 0);

	// Finds best matching test file for an implementation file (or vice versa) across the indexed catalog + CTest.
	[[nodiscard]] std::optional<core::file_path> find_test_counterpart(const core::file_path& current,
	                                                                   std::span<const core::file_path> all_files);
}
