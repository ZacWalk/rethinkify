// cpp_index.h — Declaration-level parser and symbol table
//
// Names resolve lexically, with scope heuristics. This is not a compiler front end:
// see docs/cpp.md for what that costs and what it buys.

#pragma once

#include "code_model.h"
#include "cpp_lex.h"
#include "reverse_index.h"

namespace cpp
{
	enum class symbol_kind : uint8_t
	{
		unknown,
		name_space,
		class_type,
		struct_type,
		union_type,
		enum_type,
		enumerator,
		function, // free functions and members alike; the scope tells them apart
		variable,
		type_alias,
		concept_type,
		macro,
		trait_type,     // Rust trait
		interface_type, // C# / TypeScript interface
		module_type,    // Rust mod / TS module
		property,       // C# property
		delegate_type,  // C# delegate
	};

	[[nodiscard]] std::string_view to_string(symbol_kind kind);

	namespace symbol_flag
	{
		constexpr uint8_t none = 0;
		constexpr uint8_t definition = 1 << 0; // has a body, rather than only a declaration

		// Inside an #else or #elif, so a sibling branch declares something else
		constexpr uint8_t alternative_branch = 1 << 1;
	}

	struct symbol
	{
		uint32_t name = 0;       // interned
		uint32_t scope = 0;      // interned, fully qualified, empty at file scope
		uint32_t file = 0;
		uint32_t offset = 0;     // byte offset of the name within the file
		uint32_t line = 0;       // 0-based opening line
		uint32_t end_line = 0;   // 0-based closing brace/indent line (equals line for single-line declarations)
		uint16_t column = 0;     // byte offset of the name within its line (clamped to 65535)
		uint16_t complexity = 0; // SonarSource-style Cognitive Complexity (clamped to 65535)
		symbol_kind kind = symbol_kind::unknown;
		uint8_t flags = 0;
		uint8_t max_nesting = 0; // Max control-flow nesting depth inside the body (clamped to 255)
	};

	static_assert(sizeof(symbol) <= 32, "the index is sized in bytes per symbol");

	struct include_entry
	{
		uint32_t name = 0; // interned header / module / import path
		uint32_t line = 0; // 0-based line
		bool angled = false;
	};

	// Compact contiguous string arena + open-addressed flat hash table (zero per-string heap allocations).
	// ID 0 is always the empty string.
	class name_table
	{
	public:
		name_table();

		uint32_t id(std::string_view text);
		[[nodiscard]] uint32_t find(std::string_view text) const;
		[[nodiscard]] std::string_view text(uint32_t id) const;
		[[nodiscard]] size_t size() const noexcept { return _offsets.empty() ? 0u : _offsets.size() - 1; }
		[[nodiscard]] size_t byte_size() const noexcept;
		void reserve(size_t string_count, size_t total_bytes);
		void shrink_to_fit();

	private:
		void rehash(size_t new_slot_count);

		std::string _blob;
		std::vector<uint32_t> _offsets; // id i spans [_offsets[i] .. _offsets[i+1])
		std::vector<uint32_t> _slots;   // open-addressed table storing non-zero string IDs
	};

	// Everything one file declares, in source order (C/C++, Rust, C#, TypeScript/JS, Python).
	[[nodiscard]] std::vector<symbol> parse_declarations(std::string_view source, uint32_t file, name_table& names,
	                                                     std::vector<include_entry>* includes_out = nullptr,
	                                                     idx::file_token_collector* tokens_out = nullptr,
	                                                     code::source_lang lang = code::source_lang::cpp);

	// What is written before the name starting at start on its line: the qualifier of std::string - "std" - or of
	// a::b::c - "a::b" - with templates' arguments skipped, and whether the name is a member, after . or ->
	[[nodiscard]] std::string qualifier_before(std::string_view line, size_t start, bool& member);

	// Whether a symbol declared in scope is what qualifier names: the scope is the qualifier, or ends with it, as
	// app::detail ends with detail. A leading :: names the global scope's
	[[nodiscard]] bool scope_matches(std::string_view scope, std::string_view qualifier);

	// Immutable CSR flat index snapshot built off-thread: zero hash-map nodes, zero duplicate symbol copies,
	// shared lock-free with quick_open '#' and Explore without copying.
	struct frozen_data
	{
		name_table names;
		name_table files;
		std::vector<code::source_lang> file_langs; // indexed by file_id (1..files.size()-1)
		std::vector<symbol> symbols;               // sorted by (file, line)
		std::vector<uint32_t> file_offsets;        // file_id f owns symbols[file_offsets[f]..file_offsets[f+1]]
		std::vector<uint32_t> name_offsets;        // name_id n owns name_indices[name_offsets[n]..name_offsets[n+1]]
		std::vector<uint32_t> name_indices;        // uint32_t indices into `symbols` (4 B/symbol!)
		std::vector<include_entry> includes;
		std::vector<uint32_t> include_offsets; // file_id f owns includes[include_offsets[f]..include_offsets[f+1]]

		[[nodiscard]] size_t byte_size() const noexcept;
		[[nodiscard]] std::span<const symbol> file_symbols(uint32_t file) const noexcept;
		[[nodiscard]] std::span<const include_entry> file_includes(uint32_t file) const noexcept;
	};

	using frozen_data_ptr = std::shared_ptr<const frozen_data>;

	class index
	{
	public:
		// High bit tags IDs allocated in the small mutable live-edit overlay so _frozen stays strictly immutable.
		static constexpr uint32_t overlay_bit = 0x80000000u;

		// Interned, so re-adding the same path returns the same id
		uint32_t add_file(std::string_view path);
		[[nodiscard]] uint32_t find_file(std::string_view path) const;
		[[nodiscard]] std::string_view file_path(uint32_t file) const;
		[[nodiscard]] code::source_lang file_language(uint32_t file) const;

		// Replaces everything previously parsed from this file (in the small live-edit overlay)
		void update_file(uint32_t file, std::string_view source, code::source_lang lang = code::source_lang::none);
		void remove_file(uint32_t file);

		[[nodiscard]] std::vector<symbol> find(std::string_view name) const;
		[[nodiscard]] std::vector<symbol> in_file(uint32_t file) const;
		[[nodiscard]] std::vector<include_entry> includes_in_file(uint32_t file) const;
		// Outer-to-inner enclosing scopes/functions covering line (0-based) in file.
		[[nodiscard]] std::vector<symbol> enclosing_symbols(uint32_t file, uint32_t line) const;
		// Declarations in file whose [line..end_line] intersects any 0-based changed line (sorted ascending).
		[[nodiscard]] std::vector<symbol> changed_symbols(uint32_t file, std::span<const int> changed_lines) const;
		[[nodiscard]] size_t symbol_count() const noexcept { return _count; }
		[[nodiscard]] size_t file_count() const;
		[[nodiscard]] size_t byte_size() const noexcept;
		[[nodiscard]] const frozen_data_ptr& frozen() const noexcept { return _frozen; }

		// Every file's symbols, zero-copy span per file
		template <typename Fn> void for_each_file(Fn&& fn) const
		{
			if (_frozen)
			{
				const uint32_t n = static_cast<uint32_t>(_frozen->files.size());
				for (uint32_t f = 1; f < n; ++f)
				{
					if (_overridden.contains(f)) continue;
					const auto sp = _frozen->file_symbols(f);
					if (!sp.empty()) fn(f, sp);
				}
			}
			for (const auto& [file, symbols] : _overlay_by_file)
				if (!symbols.empty()) fn(file, std::span<const symbol>(symbols));
		}

		template <typename Fn> void for_each_includes(Fn&& fn) const
		{
			if (_frozen)
			{
				const uint32_t n = static_cast<uint32_t>(_frozen->files.size());
				for (uint32_t f = 1; f < n; ++f)
				{
					if (_overridden.contains(f)) continue;
					const auto sp = _frozen->file_includes(f);
					if (!sp.empty()) fn(f, sp);
				}
			}
			for (const auto& [file, incs] : _overlay_includes)
				if (!incs.empty()) fn(file, std::span<const include_entry>(incs));
		}

		[[nodiscard]] std::string_view name_of(const symbol& s) const { return text_of_name(s.name); }
		[[nodiscard]] std::string_view scope_of(const symbol& s) const { return text_of_name(s.scope); }
		[[nodiscard]] std::string_view include_name(const include_entry& e) const { return text_of_name(e.name); }
		[[nodiscard]] std::string qualified_name(const symbol& s) const;
		// Whether a scope is a class, struct, union, trait or interface the index knows
		[[nodiscard]] bool is_class_scope(std::string_view scope) const;

		// Multi-core parallel sharded parser & compact CSR builder: parses C/C++, Rust, C#, TS/JS and Python
		// declarations + imports + compressed reverse index in one pass at disk read speeds.
		struct parallel_result
		{
			std::shared_ptr<index> cpp;
			idx::reverse_index_ptr reverse;
			uint64_t total_bytes = 0;
			double io_parse_ms = 0.0;
			double merge_ms = 0.0;
			double reverse_ms = 0.0;
		};

		static parallel_result build_parallel(
			std::span<const core::file_path> paths, size_t max_file_bytes,
			std::unordered_map<core::file_path, uint64_t, core::ihash>* mtimes_out = nullptr,
			bool build_reverse_index = true);

	private:
		[[nodiscard]] std::string_view text_of_name(uint32_t id) const;

		// Immutable bulk-built CSR snapshot (null for incrementally constructed test indexes)
		frozen_data_ptr _frozen;

		// Small mutable overlay used only for open/edited files or incremental unit tests
		name_table _overlay_names;
		name_table _overlay_files;
		std::unordered_set<uint32_t> _overridden; // frozen file IDs superseded by overlay or removed
		std::unordered_map<uint32_t, std::vector<symbol>> _overlay_by_file;
		std::unordered_map<uint32_t, std::vector<include_entry>> _overlay_includes;
		std::unordered_map<uint32_t, std::vector<symbol>> _overlay_by_name; // keyed by raw overlay name id
		std::unordered_map<uint32_t, code::source_lang> _overlay_langs;
		size_t _count = 0;
	};
}
