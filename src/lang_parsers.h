// lang_parsers.h — High-speed single-pass declaration, import and reverse-index token parsers
// for Rust, C#, TypeScript/JavaScript and Python, plus language-aware lexical identifier scanning.
#pragma once

#include "cpp_index.h"

namespace lang
{
	[[nodiscard]] std::vector<cpp::symbol> parse_rust(std::string_view source, uint32_t file, cpp::name_table& names,
	                                                  std::vector<cpp::include_entry>* imports_out = nullptr,
	                                                  idx::file_token_collector* tokens_out = nullptr);

	[[nodiscard]] std::vector<cpp::symbol> parse_csharp(std::string_view source, uint32_t file, cpp::name_table& names,
	                                                    std::vector<cpp::include_entry>* imports_out = nullptr,
	                                                    idx::file_token_collector* tokens_out = nullptr);

	[[nodiscard]] std::vector<cpp::symbol> parse_typescript(std::string_view source, uint32_t file,
	                                                        cpp::name_table& names,
	                                                        std::vector<cpp::include_entry>* imports_out = nullptr,
	                                                        idx::file_token_collector* tokens_out = nullptr);

	[[nodiscard]] std::vector<cpp::symbol> parse_python(std::string_view source, uint32_t file, cpp::name_table& names,
	                                                    std::vector<cpp::include_entry>* imports_out = nullptr,
	                                                    idx::file_token_collector* tokens_out = nullptr);

	// Scans one source buffer in the given language, emitting real identifier tokens (skipping each language's
	// comments and string literals) for exact lexical Find References.
	void scan_identifiers(code::source_lang lang, std::string_view source,
	                      core::function_ref<void(std::string_view text, uint32_t offset, uint32_t line, uint32_t col)>
	                          on_ident);
}
