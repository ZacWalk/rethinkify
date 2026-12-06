// reverse_index.h — Diffractor-inspired compressed reverse index for large codebases:
// delta-varint posting lists packed into a single contiguous byte arena for:
//   1. Exact C/C++ identifier -> file postings (instant O(1) Find References candidate lookup)
//   2. Case-folded 24-bit trigram -> file postings (instant substring candidate narrowing for Search in Files)
// Built in one single pass alongside C/C++ declaration parsing with zero extra disk reads.
#pragma once

#include "app.h"

namespace idx
{
	// Pack three case-folded ASCII bytes into a 24-bit trigram key.
	[[nodiscard]] constexpr uint32_t pack_trigram(const uint8_t a, const uint8_t b, const uint8_t c) noexcept
	{
		return (static_cast<uint32_t>(a) << 16) | (static_cast<uint32_t>(b) << 8) | static_cast<uint32_t>(c);
	}

	[[nodiscard]] constexpr uint8_t fold_ascii(const uint8_t c) noexcept
	{
		return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c + 32) : c;
	}

	// FNV-1a 64-bit hash for identifier tokens (exact case-sensitive C++ identifier matching).
	[[nodiscard]] constexpr uint64_t hash_ident(const std::string_view text) noexcept
	{
		uint64_t h = 14695981039346656037ull;
		for (const char c : text)
		{
			h ^= static_cast<uint8_t>(c);
			h *= 1099511628211ull;
		}
		return h;
	}

	struct posting_slice
	{
		uint32_t offset = 0; // byte offset into contiguous posting arena
		uint32_t length = 0; // compressed byte length
		uint32_t count = 0;  // number of file IDs in this posting list
	};

	// Fast per-worker scratch extractor: collects unique identifier hashes and 24-bit trigrams
	// from one file buffer with zero per-file heap churn (reuses internal buffers across files).
	class file_token_collector
	{
	public:
		void reset();
		void add_ident(std::string_view ident);
		void extract_trigrams(std::string_view text);
		void finish_file();

		[[nodiscard]] std::span<const uint64_t> idents() const noexcept { return _idents; }
		[[nodiscard]] std::span<const uint32_t> trigrams() const noexcept { return _trigrams; }

	private:
		// Open-addressed stamp sets for O(1) per-file deduplication without clearing big tables.
		static constexpr size_t ident_slots = 8192;
		static constexpr size_t trigram_slots = 16384;

		std::array<uint64_t, ident_slots> _ident_keys{};
		std::array<uint32_t, ident_slots> _ident_stamps{};
		std::array<uint32_t, trigram_slots> _tri_keys{};
		std::array<uint32_t, trigram_slots> _tri_stamps{};
		uint32_t _stamp = 0;

		std::vector<uint64_t> _idents;
		std::vector<uint32_t> _trigrams;
		bool _ident_overflow = false;
		bool _tri_overflow = false;
	};

	// Immutable compressed reverse index snapshot: safe for lock-free concurrent reads on UI & worker threads.
	// Uses parallel flat sorted arrays (zero struct padding, zero hash-node heap allocations, zero duplicate
	// path strings) for minimal in-memory footprint without a persistent disk cache.
	class reverse_index
	{
	public:
		// Maps file_id (0..file_count-1) -> full path.
		std::vector<core::file_path> files;

		[[nodiscard]] size_t file_count() const noexcept { return files.size(); }
		[[nodiscard]] size_t ident_term_count() const noexcept { return _ident_keys.size(); }
		[[nodiscard]] size_t trigram_term_count() const noexcept { return _trigram_keys.size(); }
		[[nodiscard]] size_t byte_size() const noexcept;

		// Exact identifier lookup (case-sensitive token). Returns sorted file_ids.
		[[nodiscard]] std::vector<uint32_t> files_with_ident(std::string_view ident) const;

		// Substring candidate lookup via rarest-first trigram posting intersection (case-insensitive).
		// Returns nullopt when query has < 3 ASCII chars (caller should scan normally); empty vector means 0 matches.
		[[nodiscard]] std::optional<std::vector<uint32_t>> candidate_files_for_substring(std::string_view query) const;

		// O(log N) binary search over sorted file order (zero duplicate path string storage).
		[[nodiscard]] bool contains_file(const core::file_path& path) const;

		struct file_tokens
		{
			uint32_t file_id = 0;
			std::vector<uint64_t> idents;
			std::vector<uint32_t> trigrams;
		};

		static std::shared_ptr<const reverse_index> build(std::vector<core::file_path> paths,
		                                                  std::vector<file_tokens> per_file);

	private:
		void decode_range(uint32_t begin_off, uint32_t end_off, std::vector<uint32_t>& out) const;

		std::vector<uint8_t> _arena;
		// Parallel sorted arrays: 12 B/ident (was 24 B) and 10 B/trigram (was 16 B); length = offsets[i+1]-offsets[i].
		std::vector<uint64_t> _ident_keys;
		std::vector<uint32_t> _ident_offsets; // size = _ident_keys.size() + 1
		std::vector<uint32_t> _trigram_keys;
		std::vector<uint32_t> _trigram_offsets; // size = _trigram_keys.size() + 1
		std::vector<uint16_t> _trigram_counts;  // clamped to 65535 for rarest-first ordering
		// Indices into `files` sorted case-insensitively by path string (4 B/file, zero string duplication).
		std::vector<uint32_t> _sorted_file_order;
	};

	using reverse_index_ptr = std::shared_ptr<const reverse_index>;
}
